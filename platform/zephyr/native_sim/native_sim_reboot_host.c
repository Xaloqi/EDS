// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/native_sim/native_sim_reboot_host.c
 *
 * PURPOSE: [EDS#869, IDEA-086] The runner half of the native_sim reboot (see
 *          native_sim_reboot.c). Built into the native simulator runner
 *          (target_sources(native_simulator INTERFACE ...)), with the host's
 *          libc, so it can call execv().
 *
 *          eds_native_sim_reexec():
 *            1. prints one line, which tests look for:
 *               "EDS: sys_arch_reboot called with type <n>: re-executing"
 *               ("sys_arch_reboot called" is also what Zephyr's stub printed);
 *            2. flushes stdout and stderr;
 *            3. clears the calling thread's signal mask (execv() keeps it);
 *            4. closes every descriptor from 3 up (the CAN socket, the flash
 *               file, a DoIP listener), so the new image can open and bind
 *               them again. execv() would keep any without FD_CLOEXEC;
 *            5. execv("/proc/self/exe", argv) with the runner's own argv
 *               (nsi_get_cmd_line_args()).
 *          The runner's exit tasks do not run, as on a board reset: the flash
 *          simulator's --flash-rm does not delete ./flash.bin on a reboot.
 *          If execv() fails, it prints why and exits with 1, as before.
 * =============================================================================
 */

/* syscall() and SYS_close_range: the runner builds with _POSIX_C_SOURCE. */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

#include "nsi_cmdline.h"
#include "nsi_main.h"
#include "nsi_tracing.h"

void eds_native_sim_reexec(int type);

static void close_from_3(void)
{
#if defined(SYS_close_range)
    if (syscall(SYS_close_range, 3U, ~0U, 0U) == 0) {
        return;
    }
#endif
    /* Kernel without close_range (before 5.9): close what a native_sim ECU
     * can have open. */
    for (int fd = 3; fd < 1024; fd++) {
        (void)close(fd);
    }
}

void eds_native_sim_reexec(int type)
{
    int argc = 0;
    char **argv = NULL;
    sigset_t none;

    nsi_get_cmd_line_args(&argc, &argv);

    (void)fprintf(stdout, "EDS: sys_arch_reboot called with type %d: re-executing\n", type);
    (void)fflush(stdout);
    (void)fflush(stderr);

    (void)sigemptyset(&none);
    (void)pthread_sigmask(SIG_SETMASK, &none, NULL);

    close_from_3();

    if ((argc > 0) && (argv != NULL)) {
        (void)execv("/proc/self/exe", argv);
    } else {
        errno = EINVAL;
    }

    nsi_print_warning("EDS: execv(/proc/self/exe) failed: %s. Exiting\n", strerror(errno));
    nsi_exit(1);
}
