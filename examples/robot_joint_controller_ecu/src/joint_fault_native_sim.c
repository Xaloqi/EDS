/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/robot_joint_controller_ecu/src/joint_fault_native_sim.c
 *
 * PURPOSE: [EDS#755] Inject and heal the over-temperature fault on native_sim,
 *          from the host, without a UDS service (the firmware's diagnostic
 *          surface stays the same). Two command-line options:
 *
 *   -joint_fault=<auto|on|off>   the mode at boot (default auto: the ramp,
 *                                DTC 0xA00101 56 s after boot)
 *   -joint_fault_file=<path>     a file holding "auto", "on" or "off", read
 *                                every 100 ms; a missing or unreadable file,
 *                                or any other content, keeps the last mode
 *
 *   on   the motor temperature is held at 100 degC: the DTC is set within
 *        100 ms (status 0x2B)
 *   off  held at 30 degC: the monitor reports a passing test, so testFailed
 *        clears and confirmedDTC stays (a heal, not a 0x14 clear)
 *
 *   echo on  > /tmp/fault; ./zephyr.exe -joint_fault_file=/tmp/fault &
 *   echo off > /tmp/fault          # heal, ~100 ms later
 *
 *   Bench and test use only. Built on native_sim alone (CMakeLists.txt);
 *   every other board links src/joint_fault_fixed.c.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "joint_sim.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "soc.h"
#include "cmdline.h"                 /* native_add_command_line_opts() */
#include "nsi_host_trampolines.h"    /* nsi_host_open/read/close: host file I/O */

#define POLL_PERIOD_MS  (100U)
#define HOST_O_RDONLY   (0)          /* O_RDONLY on the Linux host */

static char *s_boot_mode = NULL;     /* -joint_fault=  */
static char *s_mode_file = NULL;     /* -joint_fault_file= */

static joint_fault_mode_t s_mode     = JOINT_FAULT_AUTO;
static bool               s_parsed   = false;
static uint32_t           s_last_ms  = 0U;

static bool parse_mode(const char *text, size_t len, joint_fault_mode_t *out)
{
    /* Trailing whitespace (the newline of `echo on > file`) is ignored. */
    while ((len > 0U) && ((text[len - 1U] == '\n') || (text[len - 1U] == '\r') ||
                          (text[len - 1U] == ' ')  || (text[len - 1U] == '\t'))) {
        len--;
    }
    if ((len == 4U) && (memcmp(text, "auto", 4U) == 0)) { *out = JOINT_FAULT_AUTO; return true; }
    if ((len == 2U) && (memcmp(text, "on", 2U) == 0))   { *out = JOINT_FAULT_ON;   return true; }
    if ((len == 3U) && (memcmp(text, "off", 3U) == 0))  { *out = JOINT_FAULT_OFF;  return true; }
    return false;
}

static void read_mode_file(void)
{
    char buf[8];
    long n;
    int  fd = nsi_host_open(s_mode_file, HOST_O_RDONLY);

    if (fd < 0) {
        return;
    }
    n = nsi_host_read(fd, buf, sizeof(buf));
    (void)nsi_host_close(fd);
    if (n > 0) {
        (void)parse_mode(buf, (size_t)n, &s_mode);
    }
}

joint_fault_mode_t joint_fault_mode(uint32_t now_ms)
{
    if (!s_parsed) {
        s_parsed  = true;
        s_last_ms = now_ms;
        if (s_boot_mode != NULL) {
            (void)parse_mode(s_boot_mode, strlen(s_boot_mode), &s_mode);
        }
        if (s_mode_file != NULL) {
            read_mode_file();
        }
    } else if ((s_mode_file != NULL) && ((now_ms - s_last_ms) >= POLL_PERIOD_MS)) {
        s_last_ms = now_ms;
        read_mode_file();
    } else {
        /* keep the mode */
    }
    return s_mode;
}

static void joint_fault_add_options(void)
{
    static struct args_struct_t options[] = {
        {
            .option   = "joint_fault",
            .name     = "auto|on|off",
            .type     = 's',
            .dest     = (void *)&s_boot_mode,
            .descript = "[robot_joint_controller_ecu, EDS#755] over-temperature fault at boot: "
                        "auto (the ramp, default), on (held at 100 degC), off (held at 30 degC)"
        },
        {
            .option   = "joint_fault_file",
            .name     = "path",
            .type     = 's',
            .dest     = (void *)&s_mode_file,
            .descript = "[robot_joint_controller_ecu, EDS#755] file holding auto, on or off, "
                        "read every 100 ms to change the fault mode while running"
        },
        ARG_TABLE_ENDMARKER
    };

    native_add_command_line_opts(options);
}

NATIVE_TASK(joint_fault_add_options, PRE_BOOT_1, 20);
