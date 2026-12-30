/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/robot_joint_controller_ecu/src/main.c
 *
 * PURPOSE: Robot joint controller ECU — application entry point.
 *
 *          Single-axis robot joint controller exposing live joint state
 *          (position, velocity, torque, motor temperature) and fault
 *          history over ISO 14229 UDS / ISO-TP on CAN.
 *
 *          This example demonstrates that Xaloqi EDS works identically
 *          in robotics and automotive contexts. The UDS protocol, ASIL-B
 *          safety wrappers, and YAML-driven codegen are unchanged. Only
 *          the DID handler implementations change to read from your motor
 *          controller API instead of an automotive ECU signal bus.
 *
 * INTEGRATION PATTERN:
 *
 *   Your motor controller / robot OS provides:
 *     - Joint position (encoder counts → millidegrees)
 *     - Joint velocity (rad/s or rpm)
 *     - Motor torque (Nm)
 *     - Motor temperature (°C)
 *
 *   The five live DIDs (0xA000-0xA004) are "source: app" in
 *   diagnostics_config.yaml: codegen emits no body for them and the
 *   application defines did_read_<name>(). Here src/joint_sim.c defines them
 *   over a simulated joint; on a real controller you replace that file with
 *   reads of your motor API. Nothing in generated/ is edited by hand. The
 *   UDS session management, security access, DTC persistence and ISO-TP
 *   framing are handled by Xaloqi EDS.
 *
 * SUPPORTED INTERFACES:
 *   Zephyr: motor driver API (CONFIG_MOTOR=y), ADC for temperature,
 *           encoder via QDEC driver, or custom CAN-based servo driver
 *   FreeRTOS: replace the Zephyr APIs in joint_sim.c with your vendor HAL.
 *             See examples/basic_ecu_freertos/ for FreeRTOS platform wiring.
 *
 * THREAD MODEL (same as basic_ecu):
 *   main()        → init + start diag_task → returns
 *   diag_task     → 1 ms poll loop (ISO-TP + UDS dispatch)
 *
 * RESPONSEONEVENT [EDS#828] (CONFIG_EDS_ROE, diagnostics_config.yaml
 *   uds_settings.roe): SID 0x86 onDTCStatusChange. diag_task ticks the event
 *   scheduler each ms and, when ISO-TP neither receives nor sends, sends one
 *   due event as a USDT message on 0x7E8 (send_roe_event()).
 *
 * OPERATION CYCLES [EDS#827] (CONFIG_EDS_DTC_OPERATION_CYCLE, prj.conf):
 *   one dtc_database_operation_cycle_start() after uds_generated_init() (a
 *   power-up cycle: it also settles the cycle that ran before a reset or a
 *   power cut), and routine 0xFF10 StartOperationCycle for the next one (a
 *   robot's cycle is a mission). Both run before or in diag_task, the thread
 *   of the DTC monitor (joint_sim_step()).
 *
 * FAULT RECORD [EDS#870] (CONFIG_EDS_FAULT_RECORD, diagnostics_config.yaml
 *   fault_record): k_sys_fatal_error_handler() below keeps a fatal error in
 *   retained RAM and reboots; the next boot sets DTC 0xD00100 from it, after
 *   the operation cycle has started. Diagnostic information, not a safety
 *   mechanism.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "uds_types.h"
#include "uds_server.h"
#include "uds_periodic.h"
#include "uds_session.h"
#include "isotp.h"
#include "can_transport.h"
#include "zephyr_port.h"
#include "zephyr_mutex.h"
#include "zephyr_timer.h"
#include "zephyr_wdt.h"
#include "nvm_store.h"
#if defined(DIAG_NVM_BACKEND_APPEND)
#include "nvm_store_append.h"
#endif
#include "uds_init.h"
#include "routine_handlers.h"
#include "dtc_database.h"
#include "uds_security_algo.h"
#include "generated_config.h"
#include "joint_sim.h"
#if EDS_ROE_ENABLED
#include "uds_roe.h"
#endif
#if defined(CONFIG_EDS_FAULT_RECORD)
#include "zephyr_fault_record.h"
#endif
#if defined(DIAG_BENCH_PERMANENT_DTC)
#include "bench_permanent_dtc.h"
#endif
#if defined(DIAG_BENCH_FAULT_INJECT)
#include "bench_fault_inject.h"
#endif
#if (defined(DIAG_BENCH_PERMANENT_DTC) && defined(CONFIG_NVS)) || \
    !defined(CONFIG_BOARD_NATIVE_SIM)
/* [EDS#705] Same condition as the NVM store block in main() that uses them. */
#include "eds_partition.h"
#include <zephyr/drivers/flash.h>
#endif

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(robot_ecu, LOG_LEVEL_INF);

/* ---------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------------*/

#define DIAG_CAN_DEV            DEVICE_DT_GET(DT_ALIAS(can0))
#define DIAG_RX_CAN_ID          ((uint32_t)GEN_CAN_RX_ID)   /* 0x7E0, physical */
#define DIAG_TX_CAN_ID          ((uint32_t)GEN_CAN_TX_ID)   /* 0x7E8 */

#ifndef CONFIG_DIAG_TASK_STACK_SIZE
#define CONFIG_DIAG_TASK_STACK_SIZE  (4096U)
#endif

#ifndef CONFIG_DIAG_TASK_PRIORITY
#define CONFIG_DIAG_TASK_PRIORITY    (5)
#endif

/* ---------------------------------------------------------------------------
 * Static allocations
 * ---------------------------------------------------------------------------*/

K_THREAD_STACK_DEFINE(s_diag_stack, CONFIG_DIAG_TASK_STACK_SIZE);
static struct k_thread s_diag_thread;

static uds_msg_buf_t s_req_buf;
static uds_msg_buf_t s_resp_buf;

static diag_mutex_t s_session_lock;
static diag_mutex_t s_security_lock;
static diag_timer_t s_tick_timer;
static diag_wdt_t   s_wdt;

/* ---------------------------------------------------------------------------
 * TRNG / security init
 * ---------------------------------------------------------------------------*/

#if defined(CONFIG_ENTROPY_GENERATOR)
#include <zephyr/drivers/entropy.h>
static const struct device *s_entropy_dev = NULL;

static uds_status_t trng_cb(uint8_t *buf, uint8_t len)
{
    if ((s_entropy_dev == NULL) || !device_is_ready(s_entropy_dev)) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    return (entropy_get_entropy(s_entropy_dev, buf, (size_t)len) == 0)
           ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}
#endif

static void security_init(void)
{
#if defined(CONFIG_ENTROPY_GENERATOR)
    s_entropy_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_entropy));
    if (device_is_ready(s_entropy_dev)) {
        uds_security_algo_set_rng_cb(trng_cb);
        LOG_INF("TRNG registered: %s", s_entropy_dev->name);
    } else {
        LOG_WRN("TRNG not ready.");
    }
#endif
    /*
     * OEM / robot manufacturer key injection placeholder.
     * Replace with keys loaded from secure storage or provisioned at
     * manufacturing time before deploying to production hardware.
     */
    LOG_WRN("Placeholder AES keys active — inject real keys before production.");
}

#if defined(CONFIG_EDS_FAULT_RECORD)
/* ---------------------------------------------------------------------------
 * [EDS#870] Fault record
 * ---------------------------------------------------------------------------*/

/* Zephyr calls this for every fatal error, in the context that failed. Nothing
 * else belongs here: no log, no lock, no flash (docs/INTEGRATION_GUIDE.md 4b.3). */
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    eds_fault_record_handler(reason, esf);   /* does not return */
}

static void fault_record_commit(void)
{
    eds_fault_record_result_t result = EDS_FAULT_RECORD_NONE;
    eds_fault_record_t        rec;
    uds_status_t              rc;

    rc = eds_fault_record_commit(uds_generated_fault_record(), &result, &rec);
    if (rc != UDS_STATUS_OK) {
        LOG_ERR("Fault record commit failed: 0x%02X", (unsigned)rc);
    }
    if (result != EDS_FAULT_RECORD_NONE) {
        LOG_ERR("The last run ended in a fatal error: reason %u, PC 0x%08X, %u later%s",
                (unsigned)rec.reason, (unsigned)rec.pc, (unsigned)rec.later_faults,
                (result == EDS_FAULT_RECORD_NO_SNAPSHOT) ? " (no snapshot)" : "");
    }
}
#endif /* CONFIG_EDS_FAULT_RECORD */

/* ---------------------------------------------------------------------------
 * RID 0xFF10 StartOperationCycle [EDS#827] (diagnostics_config.yaml, source: app)
 * ---------------------------------------------------------------------------*/

/* startRoutine: settle the cycle that ends and open the next. Refused with
 * NRC 0x22 (conditionsNotCorrect) when core refuses, which is while
 * ControlDTCSetting is off: no status changes then, and the ended cycle's
 * results carry into the next one. No routine status record. */
uds_status_t routine_start_startoperationcycle(
    const uint8_t *opt_buf, uint8_t opt_len,
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)opt_buf; (void)opt_len; (void)result_buf; (void)result_buf_len;

    if (result_len == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    *result_len = 0U;
    if (dtc_database_operation_cycle_start() != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }
    return UDS_STATUS_OK;
}

/* ---------------------------------------------------------------------------
 * ISO-TP RX completion callback
 * ---------------------------------------------------------------------------*/

static void on_isotp_rx_complete(const uint8_t *data, uint32_t length, void *arg)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)arg;
    isotp_ctx_t      *tp  = uds_generated_get_isotp();
    uds_status_t      rc;
    uint16_t          i;

    if ((data == NULL) || (srv == NULL) || (tp == NULL)) { return; }
    if ((length == 0U) || (length > (uint32_t)UDS_MAX_PAYLOAD_LEN)) { return; }

    for (i = 0U; i < (uint16_t)length; i++) { s_req_buf.data[i] = data[i]; }
    s_req_buf.length  = (uint16_t)length;
    s_resp_buf.length = 0U;

    (void)diag_mutex_lock(&s_session_lock);
    (void)diag_mutex_lock(&s_security_lock);
    /* [EDS-toolchain#165] A functional request (ISO 15765-4) must not draw
     * the NRCs ISO 14229-1 Table 4 says to suppress. */
    uds_addressing_t addressing = UDS_ADDRESSING_PHYSICAL;
    (void)isotp_get_rx_addressing(tp, &addressing);
    rc = uds_server_process_request_ex(srv, &s_req_buf, &s_resp_buf, addressing);
    (void)diag_mutex_unlock(&s_security_lock);
    (void)diag_mutex_unlock(&s_session_lock);

    if (s_resp_buf.length > 0U) {
        (void)isotp_transmit(tp, s_resp_buf.data, s_resp_buf.length);
    } else if (rc != UDS_STATUS_OK) {
        LOG_ERR("UDS error 0x%02X, no response.", (unsigned)rc);
    }

    /* [P2-0x11-01] Deferred reset: response is on the wire, now reset. */
    if (srv->pending_reset_type != (uint8_t)0U) {
        uint8_t reset_type = srv->pending_reset_type;
        srv->pending_reset_type = (uint8_t)0U;
        (void)zephyr_port_nvm_flush();
        k_msleep(50);  /* Allow ISO-TP TX to reach the wire before reset (As timer). */
        (void)zephyr_port_ecu_reset(reset_type);
        /* Does not return. */
    }
}

/* ---------------------------------------------------------------------------
 * 1 ms tick
 * ---------------------------------------------------------------------------*/

typedef struct { uds_server_ctx_t *srv; isotp_ctx_t *tp; } tick_ctx_t;

static void on_tick(void *arg)
{
    tick_ctx_t *ctx = (tick_ctx_t *)arg;
    if ((ctx == NULL) || (ctx->tp == NULL) || (ctx->srv == NULL)) { return; }
    (void)isotp_tick_1ms(ctx->tp);
    (void)diag_mutex_lock(&s_session_lock);
    (void)diag_mutex_lock(&s_security_lock);
    (void)uds_server_tick_1ms(ctx->srv);
    (void)uds_periodic_tick_1ms();
#if EDS_ROE_ENABLED
    uds_roe_tick_1ms();   /* [EDS#828] the event scheduler */
#endif
    (void)diag_mutex_unlock(&s_security_lock);
    (void)diag_mutex_unlock(&s_session_lock);
}

#if EDS_ROE_ENABLED
/* ---------------------------------------------------------------------------
 * [EDS#828] ResponseOnEvent: one due event per loop pass
 * ---------------------------------------------------------------------------*/

/* The event being sent. ISO-TP keeps a pointer to it while a multi-frame
 * event (the 11 B overflow response with a 22 STRT) is on the wire. */
static uint8_t  s_roe_event[UDS_ROE_EVENT_MAX_LEN];
/* Events dropped because ISO-TP refused them (fire-and-forget, no retry). */
static uint32_t s_roe_events_dropped;

/* Waits while ISO-TP receives a request or sends (ISO 14229-1:2026 §9.9.1
 * rule b): a response in flight goes out first. Core builds nothing while a
 * response-pending job runs. Same locks as a request: an STRT runs 0x19 or
 * 0x22 on the server. */
static void send_roe_event(isotp_ctx_t *tp)
{
    isotp_state_t rx  = ISOTP_STATE_IDLE;
    isotp_state_t tx  = ISOTP_STATE_IDLE;
    uint16_t      len = 0U;
    uds_status_t  rc;

    (void)isotp_get_rx_state(tp, &rx);
    (void)isotp_get_tx_state(tp, &tx);
    if ((rx != ISOTP_STATE_IDLE) ||
        ((tx != ISOTP_STATE_IDLE) && (tx != ISOTP_STATE_ERROR))) {
        return;
    }
    (void)diag_mutex_lock(&s_session_lock);
    (void)diag_mutex_lock(&s_security_lock);
    rc = uds_roe_pop_due_copy(s_roe_event, (uint16_t)sizeof(s_roe_event), &len);
    (void)diag_mutex_unlock(&s_security_lock);
    (void)diag_mutex_unlock(&s_session_lock);
    if (rc == UDS_STATUS_OK) {
        if (isotp_transmit(tp, s_roe_event, (uint32_t)len) != UDS_STATUS_OK) {
            s_roe_events_dropped++;   /* BUSY or a CAN error: dropped */
        }
    } else if (rc != UDS_STATUS_ERR_NOT_FOUND) {
        s_roe_events_dropped++;
    } else {
        /* nothing due */
    }
}
#endif /* EDS_ROE_ENABLED */

/* ---------------------------------------------------------------------------
 * Diagnostics task
 * ---------------------------------------------------------------------------*/

static void diag_task_entry(void *p1, void *p2, void *p3)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)p1;
    can_transport_t  *can = (can_transport_t  *)p2;
    isotp_ctx_t      *tp  = (isotp_ctx_t      *)p3;

    uds_status_t    rc;
    uds_can_frame_t rx_frame;
    bool            frame_ready;
    tick_ctx_t      tick_ctx = { .srv = srv, .tp = tp };

    if (diag_timer_start(&s_tick_timer) != UDS_STATUS_OK) {
        LOG_ERR("Timer start failed."); return;
    }

    LOG_INF("Diagnostics task running.");

    while (true) {
        (void)diag_timer_wait_tick(&s_tick_timer, 2U);

        /* [EDS#558] Drain every queued frame, at most the queue depth. The Flow
         * Control BlockSize keeps a burst within the RX queue only if each
         * iteration empties it; one frame per tick loses CFs of long requests. */
        frame_ready = true;
        for (uint32_t rx_n = 0U;
             frame_ready && (rx_n < (uint32_t)EDS_CAN_RX_QUEUE_DEPTH); rx_n++) {
            frame_ready = false;
            rc = can_transport_receive(can, &rx_frame, &frame_ready);

            if (rc == UDS_STATUS_ERR_CAN_BUS_OFF) {
                LOG_ERR("CAN bus-off.");
            } else if ((rc == UDS_STATUS_OK) && frame_ready) {
                (void)isotp_process_rx_frame(tp, &rx_frame,
                                              on_isotp_rx_complete, (void *)srv);
            }
        }

        on_tick(&tick_ctx);

        /* Same thread as the UDS dispatch above, so joint_sim needs no lock. */
        joint_sim_step(k_uptime_get_32());
#if defined(DIAG_BENCH_PERMANENT_DTC)
        /* [EDS#580] Bench only: re-marks 0xA00101 permanent every boot. */
        bench_permanent_dtc_step(JOINT_SIM_DTC_OVERTEMP);
#endif

        {
            static uds_msg_buf_t s_periodic_frame;
            while (uds_periodic_pop_due(&s_periodic_frame) == UDS_STATUS_OK) {
                /* [EDS#546] A periodic message is a UUDT frame on its own CAN ID
                 * (ISO 14229-3 §8.5): it bypasses the ISO-TP channel, so it can
                 * go out while a multi-frame response is being sent.
                 * [EDS#194] Re-queue if the CAN driver refuses it instead of
                 * silently dropping this period; retry on the next 1ms tick and
                 * stop draining this tick. */
                if (isotp_transmit_uudt(tp, s_periodic_frame.data,
                                   (uint32_t)s_periodic_frame.length) != UDS_STATUS_OK) {
                    (void)uds_periodic_requeue_last();
                    break;
                }
            }
        }
#if EDS_ROE_ENABLED
        send_roe_event(tp);
#endif

        (void)diag_wdt_feed(&s_wdt);
    }
}

static void s_on_session_change(uds_session_type_t old_sess,
                                uds_session_type_t new_sess)
{
    (void)old_sess;
    if (new_sess == UDS_SESSION_DEFAULT) {
        (void)uds_periodic_cancel_all();
    }
}

/* ---------------------------------------------------------------------------
 * main()
 * ---------------------------------------------------------------------------*/

static int example_start(void)
{
    uds_status_t      rc;
    can_transport_t  *can = NULL;
    uds_server_ctx_t *srv = NULL;
    isotp_ctx_t      *tp  = NULL;

    LOG_INF("=============================================================");
    LOG_INF("Xaloqi EDS  v" GEN_ECU_VERSION "  —  RobotJointController");
    LOG_INF("  DIDs: %u   DTCs: %u",
            (unsigned)GEN_DID_COUNT, (unsigned)GEN_DTC_COUNT);
    LOG_INF("  Axis 0 (simulated): position 0xA000 · velocity 0xA001 · torque 0xA002");
    LOG_INF("  Motor temperature 0xA003 exceeds 85 degC %u s after boot -> DTC 0xA00101",
            (unsigned)(JOINT_SIM_TEMP_FAULT_AT_MS / 1000U));
    LOG_INF("  Faults: 0x19 subfunction 0x02 to read active DTCs");
    LOG_INF("=============================================================");

    /* Mutex init */
    if ((diag_mutex_init(&s_session_lock)  != UDS_STATUS_OK) ||
        (diag_mutex_init(&s_security_lock) != UDS_STATUS_OK)) {
        LOG_ERR("Mutex init failed."); return -1;
    }

    /* Watchdog */
    (void)diag_wdt_init(&s_wdt);

    /* 1 ms timer */
    rc = diag_timer_init(&s_tick_timer, on_tick, NULL);
    if (rc != UDS_STATUS_OK) {
        LOG_ERR("Timer init failed: 0x%02X", (unsigned)rc); return -1;
    }

    /* CAN transport */
    const zephyr_port_cfg_t port_cfg = {
        .can_dev        = DIAG_CAN_DEV,
        .physical_rx_id = DIAG_RX_CAN_ID,   /* alongside the 0x7DF functional filter */
    };
    rc = zephyr_port_init(&port_cfg, &can);
    if (rc != UDS_STATUS_OK) {
        LOG_ERR("Platform init failed: 0x%02X", (unsigned)rc); return -1;
    }

    /* NVM store */
    /*
     * [EDS#200] Must run before uds_generated_init() (dtc_mirror_init() at
     * Step 3.5 sits on top of nvm_store and silently no-ops until this
     * succeeds). On native_sim without the bench option,
     * platform/zephyr/nvm_store_mock.c (RAM-backed) is linked instead of
     * a real backend — its nvm_store_init() ignores cfg entirely, so
     * NULL is correct there (see nvm_store.h: "may be NULL on host").
     * Every other build passes a flash partition, below.
     */
#if defined(DIAG_NVM_BACKEND_APPEND)
    /* [EDS#504] The append backend feeds the watchdog across its bank erase.
     * Must run before nvm_store_init() below. */
    nvm_store_append_set_wdt(&s_wdt);
#endif
#if (defined(DIAG_BENCH_PERMANENT_DTC) && defined(CONFIG_NVS)) || \
    !defined(CONFIG_BOARD_NATIVE_SIM)
    /* [EDS#580] Bench: the DTC mirror in flash, so it survives a reboot. On
     * native_sim that is the flash simulator's storage_partition (NVS) or, with
     * DIAG_NVM_BACKEND_APPEND, the same partition with the append backend. On
     * hardware it is the board overlay's diag_nvs: storage_partition there can
     * be another flash (the FRDM-MCXN947's is its external QSPI NOR, 8 MB of
     * 4 KB sectors, which the first bench run opened by mistake, EDS#640). */
#if defined(CONFIG_BOARD_NATIVE_SIM)
#define ROBOT_NVM_PARTITION storage_partition
#else
#define ROBOT_NVM_PARTITION eds_nvs_slot
#endif
    {
        const struct device    *nvs_dev = EDS_PARTITION_DEVICE(ROBOT_NVM_PARTITION);
        const off_t              nvs_off = EDS_PARTITION_OFFSET(ROBOT_NVM_PARTITION);
        const size_t              nvs_sz = EDS_PARTITION_SIZE(ROBOT_NVM_PARTITION);
        struct flash_pages_info  page_info;

        if (flash_get_page_info_by_offs(nvs_dev, nvs_off, &page_info) != 0) {
            rc = UDS_STATUS_ERR_PLATFORM;
        } else {
            const nvm_store_cfg_t nvm_cfg = {
                .flash_dev    = (const void *)nvs_dev,
                .flash_offset = (uint32_t)nvs_off,
#if defined(DIAG_NVM_BACKEND_APPEND)
                /* Two banks, each half of the partition (EDS#640). */
                .sector_size  = (uint32_t)(nvs_sz / 2U),
                .sector_count = (uint8_t)2U,
#else
                .sector_size  = (uint32_t)page_info.size,
                .sector_count = (uint8_t)(nvs_sz / page_info.size),
#endif
            };

            rc = nvm_store_init(&nvm_cfg);
        }
    }
#else
    rc = nvm_store_init(NULL);
#endif
    if (rc != UDS_STATUS_OK) {
        LOG_ERR("NVM store init failed: 0x%02X — DTC mirror will not "
                "survive reset this run.", (unsigned)rc);
    }

    /* Security */
    security_init();

    /* UDS stack */
    rc = uds_generated_init(can, DIAG_RX_CAN_ID, DIAG_TX_CAN_ID);
    if (rc != UDS_STATUS_OK) {
        LOG_ERR("UDS init failed: 0x%02X", (unsigned)rc); return -1;
    }

    /* [EDS#827] The power-up operation cycle: after the mirror load in
     * uds_generated_init() (an earlier call is refused), before the monitor
     * runs. It settles the cycle that was running at the last reset. */
    rc = dtc_database_operation_cycle_start();
    if (rc != UDS_STATUS_OK) {
        LOG_WRN("Operation cycle start refused: 0x%02X", (unsigned)rc);
    }

#if defined(CONFIG_EDS_FAULT_RECORD)
    fault_record_commit();   /* after the cycle start, before the UDS loop */
#endif
#if defined(DIAG_BENCH_FAULT_INJECT)
    if (bench_fault_inject_register() != UDS_STATUS_OK) {
        LOG_ERR("BENCH: fault routine not registered.");
    }
#endif

    srv = uds_generated_get_server();
    tp  = uds_generated_get_isotp();
    if ((srv == NULL) || (tp == NULL)) {
        LOG_ERR("NULL context after init."); return -1;
    }

    (void)uds_periodic_init();
    (void)uds_session_register_change_cb(srv->cfg.session_ctx,
                                          s_on_session_change);

    LOG_INF("UDS stack ready — awaiting diagnostic requests on CAN 0x7E0 (physical) / 0x7DF (functional)");

    /* Start diagnostics thread */
    (void)k_thread_create(
        &s_diag_thread, s_diag_stack,
        K_THREAD_STACK_SIZEOF(s_diag_stack),
        diag_task_entry,
        (void *)srv, (void *)can, (void *)tp,
        CONFIG_DIAG_TASK_PRIORITY, 0U, K_NO_WAIT
    );
    k_thread_name_set(&s_diag_thread, "diag_task");

    return 0;
}

int main(void)
{
    int rc = example_start();

    if (rc != 0) {
        /* [EDS#707] A failed start-up leaves the watchdog armed: let the log
         * say why before it resets the board. */
        diag_wdt_flush_log_before_reset(&s_wdt);
    }
    return rc;
}
