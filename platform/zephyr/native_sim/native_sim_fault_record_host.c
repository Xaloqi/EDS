// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/native_sim/native_sim_fault_record_host.c
 *
 * PURPOSE: [EDS#870] The fault record's retained RAM on native_sim. Built into
 *          the native simulator runner, with the host's libc.
 *
 *          RAM does not outlive the process image, so the area is a host file,
 *          ./fault_record.bin, mapped MAP_SHARED at the address of the
 *          devicetree node. The handler's stores are then plain memory writes,
 *          as on a board, and the host keeps them over a reboot (EDS#869) and
 *          over a restart of the process. Delete the file for a "power cycle".
 *          As with ./flash.bin, two ECUs need two working directories.
 *
 *          If the file cannot be mapped there, it says why and exits with 1.
 * =============================================================================
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nsi_tracing.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define FAULT_RECORD_FILE "fault_record.bin"

void eds_native_sim_fault_record_map(uintptr_t addr, size_t size);

void eds_native_sim_fault_record_map(uintptr_t addr, size_t size)
{
    int   fd = open(FAULT_RECORD_FILE, O_RDWR | O_CREAT, (mode_t)0600);
    void *p;

    if (fd < 0) {
        nsi_print_error_and_exit("EDS: cannot open ./%s: %s\n", FAULT_RECORD_FILE, strerror(errno));
    }
    if (ftruncate(fd, (off_t)size) != 0) {
        nsi_print_error_and_exit("EDS: cannot size ./%s: %s\n", FAULT_RECORD_FILE, strerror(errno));
    }
    p = mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    if (p != (void *)addr) {
        nsi_print_error_and_exit("EDS: cannot map ./%s at 0x%lx: %s\n", FAULT_RECORD_FILE,
                                 (unsigned long)addr,
                                 (p == MAP_FAILED) ? strerror(errno) : "address in use");
    }
    (void)close(fd);   /* the mapping stays */
}
