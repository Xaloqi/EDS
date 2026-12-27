/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/robot_joint_controller_ecu/src/joint_sim.c
 *
 * PURPOSE: Simulated joint behind DIDs 0xA000-0xA004. See joint_sim.h.
 *
 * MODEL (all integer, no malloc, no recursion, no floating point):
 *   position    triangle wave, +/-90 deg, 20 s per cycle -> 18 deg/s
 *   velocity    +/-3.00 rpm (the slope of the position), sign follows the
 *               direction of travel
 *   torque      0.40 Nm of friction in the direction of travel,
 *               plus a load proportional to the position (0.01 Nm per 5 deg)
 *   temperature 30 degC at boot, +1 degC/s, saturating at 100 degC
 *   status      ENABLED | HOME_COMPLETE; FAULT_ACTIVE | OVERTEMP once the
 *               temperature exceeds 85 degC
 *   DTC         0xA00101's monitor reports every 100 ms: failed while the
 *               temperature exceeds 85 degC, passed otherwise (it drops back
 *               only with -joint_fault=off on native_sim, EDS#755). A pass
 *               clears testFailed; confirmedDTC and the history bits stay
 *               until the DTC ages (EDS#827: 3 operation cycles in which the
 *               monitor ran and passed, src/main.c) or a 0x14
 *
 * ENCODINGS (diagnostics_config.yaml):
 *   0xA000 int32 BE, 0.001 deg      0xA001 int16 BE, 0.01 rpm
 *   0xA002 int16 BE, 0.01 Nm        0xA003 uint8, raw = degC + 40
 *   0xA004 uint8 bitmask            0xA020 uint8, 0 engaged / 1 released
 *
 * I/O CONTROL (0xA020, SID 0x2F, EDS#654): the brake output is held by this
 * file. Autonomously it is engaged (0x00, the safe state). did_io_control_*()
 * overrides it for a tester; 0x00 (returnControlToECU) takes the override
 * away. The stack calls it with 0x00 itself when the session ends, and the
 * output is back to engaged whatever else happens: the safe state is this
 * file's job, not the stack's.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "joint_sim.h"

#include "did_handlers.h"
#include "dtc_database.h"
#include "uds_types.h"

#include <stdbool.h>
#include <stddef.h>

/* 0xA004 bits (diagnostics_config.yaml). */
#define STATUS_ENABLED          (0x01U)
#define STATUS_FAULT_ACTIVE     (0x04U)
#define STATUS_HOME_COMPLETE    (0x08U)
#define STATUS_OVERTEMP         (0x10U)

/* ISO 14229-1 DTC status byte of a confirmed, currently failing DTC:
 * testFailed | testFailedThisOperationCycle | confirmedDTC |
 * testFailedSinceLastClear. Bit 4 (testNotCompletedSinceLastClear) is clear:
 * the test has run. [EDS#827] With operation cycles on (prj.conf), core
 * derives bits 1, 4, 5 and 6 from each report and ignores what is written
 * there: of this byte only bits 0 and 3 count. */
#define DTC_STATUS_ACTIVE_CONFIRMED  (0x2BU)

/* Report the test result at most this often, failed or passed. [EDS#827] A
 * report in each operation cycle marks the cycle tested, so it can step the
 * aging counter. */
#define DTC_REASSERT_PERIOD_MS  (100U)

#define MDEG_PER_MS             (180000 / 10000)  /* 18 mdeg/ms = 18 deg/s */
#define VELOCITY_CRPM           (300)             /* 3.00 rpm = 18 deg/s */
#define FRICTION_CNM            (40)              /* 0.40 Nm */
#define LOAD_MDEG_PER_CNM       (500)             /* 0.01 Nm per 0.5 deg */

typedef struct {
    int32_t  position_mdeg;
    int16_t  velocity_crpm;
    int16_t  torque_cnm;
    int16_t  temp_c;
    uint8_t  status;
} joint_state_t;

static joint_state_t s_joint;
static bool          s_started   = false;
static uint32_t      s_t0_ms     = 0U;
static uint32_t      s_last_dtc_ms = 0U;
static bool          s_have_state = false;
static joint_fault_mode_t s_mode = JOINT_FAULT_AUTO;

static void put_be16(uint8_t *buf, int16_t v)
{
    const uint16_t u = (uint16_t)v;
    buf[0] = (uint8_t)(u >> 8);
    buf[1] = (uint8_t)(u & 0xFFU);
}

static void put_be32(uint8_t *buf, int32_t v)
{
    const uint32_t u = (uint32_t)v;
    buf[0] = (uint8_t)(u >> 24);
    buf[1] = (uint8_t)((u >> 16) & 0xFFU);
    buf[2] = (uint8_t)((u >> 8) & 0xFFU);
    buf[3] = (uint8_t)(u & 0xFFU);
}

static void compute_state(uint32_t t_ms)
{
    const uint32_t phase   = t_ms % JOINT_SIM_SWEEP_PERIOD_MS;
    const uint32_t half    = JOINT_SIM_SWEEP_PERIOD_MS / 2U;
    const bool     forward = (phase < half);
    const int32_t  leg_ms  = (int32_t)(forward ? phase : (phase - half));
    const uint32_t secs    = t_ms / 1000U;
    int32_t        temp;

    if (forward) {
        s_joint.position_mdeg = -JOINT_SIM_SWEEP_AMPL_MDEG + (leg_ms * MDEG_PER_MS);
        s_joint.velocity_crpm = (int16_t)VELOCITY_CRPM;
    } else {
        s_joint.position_mdeg = JOINT_SIM_SWEEP_AMPL_MDEG - (leg_ms * MDEG_PER_MS);
        s_joint.velocity_crpm = (int16_t)(-VELOCITY_CRPM);
    }

    s_joint.torque_cnm = (int16_t)((forward ? FRICTION_CNM : -FRICTION_CNM) +
                                   (s_joint.position_mdeg / LOAD_MDEG_PER_CNM));

    if (s_mode == JOINT_FAULT_ON) {
        temp = (int32_t)JOINT_SIM_TEMP_MAX_C;
    } else if (s_mode == JOINT_FAULT_OFF) {
        temp = (int32_t)JOINT_SIM_TEMP_START_C;
    } else {
        /* Saturate before converting: secs can be as large as 2^32 / 1000. */
        temp = (secs >= (uint32_t)(JOINT_SIM_TEMP_MAX_C - JOINT_SIM_TEMP_START_C))
               ? (int32_t)JOINT_SIM_TEMP_MAX_C
               : (JOINT_SIM_TEMP_START_C + (int32_t)secs);
    }
    s_joint.temp_c = (int16_t)temp;

    s_joint.status = (uint8_t)(STATUS_ENABLED | STATUS_HOME_COMPLETE);
    if (s_joint.temp_c > (int16_t)JOINT_SIM_TEMP_FAULT_C) {
        s_joint.status |= (uint8_t)(STATUS_FAULT_ACTIVE | STATUS_OVERTEMP);
    }
}

void joint_sim_step(uint32_t now_ms)
{
    uint32_t t_ms;

    if (!s_started) {
        s_started     = true;
        s_t0_ms       = now_ms;
        s_last_dtc_ms = now_ms;
    }
    t_ms = now_ms - s_t0_ms;  /* unsigned: correct across the 2^32 wrap */
    s_mode = joint_fault_mode(now_ms);
    compute_state(t_ms);
    s_have_state = true;

    if ((now_ms - s_last_dtc_ms) < DTC_REASSERT_PERIOD_MS) {
        return;
    }
    if ((s_joint.status & STATUS_OVERTEMP) != 0U) {
        /* Same call sensor_ecu's monitor uses. Refused (and made again at
         * the next period) while ControlDTCSetting is off. A 0->1 edge of
         * testFailed captures the DTC's snapshot and counts an occurrence
         * (EDS#388, EDS#756). */
        s_last_dtc_ms = now_ms;
        (void)dtc_database_set_status(JOINT_SIM_DTC_OVERTEMP,
                                      (uint8_t)DTC_STATUS_ACTIVE_CONFIRMED);
    } else {
        /* [EDS#755] Below the threshold: the test passed. [EDS#827] Report it
         * every period, not only after a failure, so every operation cycle is
         * tested. Only testFailed clears: one read-modify-write under the DTC
         * lock (dtc_database_update_status()), so a cycle start (routine
         * 0xFF10) cannot slip between a read and the write and bring back an
         * aged confirmedDTC. Refused while ControlDTCSetting is off. With
         * the default ramp the temperature only rises, so a pass follows a
         * failure only after -joint_fault=off on native_sim. */
        s_last_dtc_ms = now_ms;
        (void)dtc_database_update_status(JOINT_SIM_DTC_OVERTEMP, 0U,
                                         (uint8_t)DTC_STATUS_TEST_FAILED);
    }
}

/* ---------------------------------------------------------------------------
 * DID readers (declared in generated/did_handlers.h)
 *
 * Before the first joint_sim_step() the joint reads as at t = 0, which keeps
 * a request that races the first loop iteration well defined.
 * ---------------------------------------------------------------------------*/

static void ensure_state(void)
{
    if (!s_have_state) {
        compute_state(0U);
    }
}

uds_status_t did_read_axis0position(uint8_t *buf, uint16_t buf_len,
                                    uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 4U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    ensure_state();
    put_be32(buf, s_joint.position_mdeg);
    *out_len = 4U;
    return UDS_STATUS_OK;
}

uds_status_t did_read_axis0periodicposition(uint8_t *buf, uint16_t buf_len,
                                            uint16_t *out_len)
{
    /* 0xF200: the 0x2A-subscribable alias of 0xA000. */
    return did_read_axis0position(buf, buf_len, out_len);
}

uds_status_t did_read_axis0velocity(uint8_t *buf, uint16_t buf_len,
                                    uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 2U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    ensure_state();
    put_be16(buf, s_joint.velocity_crpm);
    *out_len = 2U;
    return UDS_STATUS_OK;
}

uds_status_t did_read_axis0torque(uint8_t *buf, uint16_t buf_len,
                                  uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 2U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    ensure_state();
    put_be16(buf, s_joint.torque_cnm);
    *out_len = 2U;
    return UDS_STATUS_OK;
}

uds_status_t did_read_axis0motortemperature(uint8_t *buf, uint16_t buf_len,
                                            uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 1U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    ensure_state();
    buf[0] = (uint8_t)(s_joint.temp_c + 40);
    *out_len = 1U;
    return UDS_STATUS_OK;
}

uds_status_t did_read_axis0statusbitmask(uint8_t *buf, uint16_t buf_len,
                                         uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 1U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    ensure_state();
    buf[0] = s_joint.status;
    *out_len = 1U;
    return UDS_STATUS_OK;
}

/* ---------------------------------------------------------------------------
 * 0xA020 Axis0BrakeOutput: a held output (SID 0x2F, EDS#654)
 * ------------------------------------------------------------------------ */

#define BRAKE_ENGAGED   (0x00U)   /* the safe state */
#define BRAKE_RELEASED  (0x01U)

static bool    s_brake_overridden = false;
static uint8_t s_brake_value      = BRAKE_ENGAGED;

static uint8_t brake_output(void)
{
    return s_brake_overridden ? s_brake_value : (uint8_t)BRAKE_ENGAGED;
}

uds_status_t did_read_axis0brakeoutput(uint8_t *buf, uint16_t buf_len,
                                       uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) { return UDS_STATUS_ERR_NULL_PTR; }
    if (buf_len < 1U) { return UDS_STATUS_ERR_BUFFER_OVERFLOW; }
    buf[0] = brake_output();
    *out_len = 1U;
    return UDS_STATUS_OK;
}

uds_status_t did_io_control_axis0brakeoutput(uint8_t control_param,
                                             const uint8_t *control_record,
                                             uint16_t control_len,
                                             uint8_t *status_record,
                                             uint16_t *status_len)
{
    if ((status_record == NULL) || (status_len == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    switch (control_param) {
        case 0x00U:   /* returnControlToECU: also what the stack calls at the end of a session */
            s_brake_overridden = false;
            s_brake_value      = (uint8_t)BRAKE_ENGAGED;
            break;
        case 0x01U:   /* resetToDefault: held at the default, engaged */
            s_brake_overridden = true;
            s_brake_value      = (uint8_t)BRAKE_ENGAGED;
            break;
        case 0x02U:   /* freezeCurrentState */
            s_brake_value      = brake_output();
            s_brake_overridden = true;
            break;
        case 0x03U:   /* shortTermAdjustment: one byte, 0 or 1 */
            if ((control_record == NULL) || (control_len != 1U)) {
                return UDS_STATUS_ERR_INVALID_PARAM;
            }
            if (control_record[0] > (uint8_t)BRAKE_RELEASED) {
                return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
            }
            s_brake_value      = control_record[0];
            s_brake_overridden = true;
            break;
        default:
            return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status_record[0] = brake_output();
    *status_len      = 1U;
    return UDS_STATUS_OK;
}
