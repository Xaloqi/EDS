/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/dual_transport_ecu/src/dtc_fault_bench_can.c
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. dtc_fault_step() for
 *          -DDIAG_BENCH_CAN_FAULT=ON, on any board: DTC 0xC00100 is set and
 *          healed by a raw CAN frame from the tester side
 *          (examples/common/bench/bench_can_fault.h: 6F0#FA01 on, 6F0#FA00
 *          off), with the statuses of dtc_fault_native_sim.c (on 0x09, off
 *          0x08), and the executor's event counters are logged the same way
 *          ("ROE events: sent N dropped M", every 100 ms when they change).
 *          So scripts/bench_roe_dtc.py drives a board as the native_sim
 *          scripts drive the simulator. Nothing is set before the first
 *          command. It replaces dtc_fault_native_sim.c in such a build
 *          (CMakeLists.txt); no default build has it.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "dtc_fault_native_sim.h"

#include "bench_can_fault.h"
#include "dtc_database.h"
#include "zephyr_exec.h"

#include <stdint.h>

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(dtc_fault, LOG_LEVEL_INF);

#define LOG_PERIOD_MS   (100U)
#define FAULT_DTC       (0xC00100UL)
#define STATUS_ON       (0x09U)
#define STATUS_OFF      (0x08U)

static uint32_t s_last_ms;

static void log_event_counters(void)
{
#if EDS_ROE_ENABLED
    static uint32_t  s_sent;
    static uint32_t  s_dropped;
    uds_exec_stats_t st;

    if (uds_exec_get_stats(zephyr_exec_get(), &st) != UDS_STATUS_OK) {
        return;
    }
    if ((st.event_sent != s_sent) || (st.event_dropped != s_dropped)) {
        s_sent    = st.event_sent;
        s_dropped = st.event_dropped;
        LOG_INF("ROE events: sent %u dropped %u", (unsigned)s_sent, (unsigned)s_dropped);
    }
#endif
}

void dtc_fault_step(uint32_t now_ms)
{
    int cmd = bench_can_fault_take();

    if (cmd != BENCH_CAN_FAULT_NONE) {
        uds_status_t rc = dtc_database_set_status(FAULT_DTC,
                              (cmd == BENCH_CAN_FAULT_ON) ? STATUS_ON : STATUS_OFF);

        LOG_INF("BENCH: fault %s (rc %d)", (cmd == BENCH_CAN_FAULT_ON) ? "on" : "off", (int)rc);
    }
    if ((uint32_t)(now_ms - s_last_ms) >= LOG_PERIOD_MS) {
        s_last_ms = now_ms;
        log_event_counters();
    }
}
