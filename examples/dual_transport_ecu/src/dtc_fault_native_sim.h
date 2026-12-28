/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/dual_transport_ecu/src/dtc_fault_native_sim.h
 * PURPOSE: [EDS#828] native_sim only: DTC 0xC00100 set and healed from a host
 *          file (-dtc_fault_file), for scripts/e2e_roe.py. See the .c file.
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */
#ifndef DTC_FAULT_NATIVE_SIM_H
#define DTC_FAULT_NATIVE_SIM_H

#include <stdint.h>

/** can_task, every 1 ms: reads the fault file every 100 ms. */
void dtc_fault_step(uint32_t now_ms);

#endif /* DTC_FAULT_NATIVE_SIM_H */
