// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/native_sim/native_sim_reboot.c
 *
 * PURPOSE: [EDS#869, IDEA-086] On native_sim, a reboot starts the ECU again
 *          in place of ending the process.
 *
 *          Zephyr's weak sys_arch_reboot() for the POSIX arch
 *          (arch/posix/core/cpuhalt.c at the pin f59f0907) prints a warning
 *          and calls posix_exit(1). So an ECUReset (11 01), the watchdog and
 *          any sys_reboot() end the native_sim process, and a tester sees an
 *          ECU that never comes back. This strong definition replaces it,
 *          and asks the native simulator runner to execv() the same
 *          executable with the same command line
 *          (native_sim_reboot_host.c, built into the runner).
 *
 *          What is kept, as on a board after a warm reset:
 *            - the PID, stdout/stderr and the working directory;
 *            - ./flash.bin of the flash simulator (MAP_SHARED: its pages are
 *              in the file already), so NVS keeps the DTC mirror.
 *          What starts again: RAM, every thread, the CAN socket and any
 *          other descriptor (closed before execv(), opened again at boot).
 *
 *          Built only with CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC (default y on
 *          native_sim, see Kconfig). Off: Zephyr's stub, as before.
 * =============================================================================
 */

#include <zephyr/kernel.h>

#ifndef CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC
#error "native_sim_reboot.c is built only with CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC (cmake/eds_native_sim_reboot.cmake)."
#endif

/* In the runner (native_sim_reboot_host.c). Does not return. */
extern void eds_native_sim_reexec(int type);

void sys_arch_reboot(int type)
{
    /* sys_reboot() has locked interrupts. Nothing else to settle: the
     * process image is replaced. */
    eds_native_sim_reexec(type);
}
