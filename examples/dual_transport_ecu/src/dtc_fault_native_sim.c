/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/dual_transport_ecu/src/dtc_fault_native_sim.c
 *
 * PURPOSE: [EDS#828] Set and heal DTC 0xC00100 on native_sim from the host,
 *          for scripts/e2e_roe.py (SID 0x86 ResponseOnEvent over CAN and
 *          DoIP), as robot_joint_controller_ecu's joint_fault_native_sim.c
 *          does (EDS#755). One command-line option:
 *
 *   -dtc_fault_file=<path>   a file holding "on" or "off", read every 100 ms
 *                            by can_task; on: the status is 0x09 (testFailed,
 *                            confirmedDTC), off: 0x08 (healed). A missing or
 *                            unreadable file, or other content, changes
 *                            nothing.
 *
 *          It also logs the executor's event counters when they change
 *          ("ROE events: sent N dropped M"), which the script reads: an event
 *          DoIP drops (no routing active) is counted there, as one no
 *          producer takes within EDS_EXEC_EVENT_TTL_MS.
 *          Bench and test use only; built on native_sim alone (CMakeLists.txt).
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "dtc_fault_native_sim.h"

#include "dtc_database.h"
#include "zephyr_exec.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/logging/log.h>

#include "soc.h"
#include "cmdline.h"                 /* native_add_command_line_opts() */
#include "nsi_host_trampolines.h"    /* nsi_host_open/read/close: host file I/O */

LOG_MODULE_REGISTER(dtc_fault, LOG_LEVEL_INF);

#define POLL_PERIOD_MS  (100U)
#define HOST_O_RDONLY   (0)
#define FAULT_DTC       (0xC00100UL)
#define STATUS_ON       (0x09U)
#define STATUS_OFF      (0x08U)

static char    *s_fault_file = NULL;
static uint32_t s_last_ms;
static int      s_mode = -1;          /* -1 none yet, 0 off, 1 on */

static void read_fault_file(void)
{
    char buf[8];
    long n;
    int  mode = -1;
    int  fd = nsi_host_open(s_fault_file, HOST_O_RDONLY);

    if (fd < 0) {
        return;
    }
    n = nsi_host_read(fd, buf, sizeof(buf));
    (void)nsi_host_close(fd);
    if ((n >= 2) && (memcmp(buf, "on", 2U) == 0)) {
        mode = 1;
    } else if ((n >= 3) && (memcmp(buf, "off", 3U) == 0)) {
        mode = 0;
    } else {
        return;
    }
    if (mode != s_mode) {
        s_mode = mode;
        (void)dtc_database_set_status(FAULT_DTC, (mode == 1) ? STATUS_ON : STATUS_OFF);
    }
}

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
    if ((s_fault_file != NULL) && ((uint32_t)(now_ms - s_last_ms) >= POLL_PERIOD_MS)) {
        s_last_ms = now_ms;
        read_fault_file();
        log_event_counters();
    }
}

static void dtc_fault_add_options(void)
{
    static struct args_struct_t options[] = {
        {
            .option   = "dtc_fault_file",
            .name     = "path",
            .type     = 's',
            .dest     = (void *)&s_fault_file,
            .descript = "[dual_transport_ecu, EDS#828] file holding on or off, read every "
                        "100 ms: DTC 0xC00100 failed (0x09) or healed (0x08)"
        },
        ARG_TABLE_ENDMARKER
    };

    native_add_command_line_opts(options);
}

NATIVE_TASK(dtc_fault_add_options, PRE_BOOT_1, 20);
