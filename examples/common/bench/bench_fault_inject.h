/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_fault_inject.h
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. [EDS#870] A UDS routine that raises a
 *          real Zephyr fatal error, so a tester can see the fault record end to
 *          end. Built only with -DDIAG_BENCH_FAULT_INJECT=ON
 *          (examples/robot_joint_controller_ecu); no default build and no
 *          release image has it (scripts/verify_no_test_hooks.py). The routine is
 *          not in the YAML: it is not part of the ECU's description.
 *
 * THE ROUTINE: startRoutine 31 01 FD F0 <class>, extended session, no security.
 *
 *     class 03   k_oops()    Zephyr reason 3, K_ERR_KERNEL_OOPS
 *     class 04   k_panic()   Zephyr reason 4, K_ERR_KERNEL_PANIC
 *
 *   The class is the value that DID class (0xFD00) reports after the reboot. The
 *   ECU does not answer: it faults inside the request. Another class, or none:
 *   NRC 0x31, and no fault.
 *
 * SAFETY CONTEXT : Example bench code — not safety-assessed.
 * =============================================================================
 */

#ifndef BENCH_FAULT_INJECT_H
#define BENCH_FAULT_INJECT_H

#include "uds_types.h"

#define BENCH_FAULT_INJECT_RID  (0xFDF0U)

/** Register the routine. Call it after uds_generated_init(). */
uds_status_t bench_fault_inject_register(void);

#endif /* BENCH_FAULT_INJECT_H */
