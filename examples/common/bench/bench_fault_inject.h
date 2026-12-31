/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_fault_inject.h
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. [EDS#870, TestLab#188] A UDS routine that raises a
 *          real Zephyr fatal error, so a tester can see the fault record end to
 *          end. Built only with -DDIAG_BENCH_FAULT_INJECT=ON
 *          (examples/robot_joint_controller_ecu); no default build and no
 *          release image has it (scripts/verify_no_test_hooks.py). The routine is
 *          not in the YAML: it is not part of the ECU's description.
 *
 * THE ROUTINE: startRoutine 31 01 FD F0 <class>, extended session, no security.
 *
 *     class  Zephyr reason          Cortex-M                      native_sim
 *     02     K_ERR_STACK_CHK_FAIL   recursion into the stack      the stack's sentinel word is
 *                                   guard (HW_STACK_PROTECTION)   overwritten (STACK_SENTINEL)
 *     03     K_ERR_KERNEL_OOPS      k_oops()                      k_oops()
 *     04     K_ERR_KERNEL_PANIC     k_panic()                     k_panic()
 *     23     K_ERR_ARM_USAGE_       call through a NULL function  not possible: NRC 0x31
 *            ILLEGAL_EPSR (35)      pointer (PC 0, LR valid)
 *
 *   native_sim: a NULL dereference is a SIGSEGV of the host process. Zephyr does
 *   not see it, the process ends, and there is nothing to record. Threads run on
 *   host stacks, so a real overflow cannot reach the Zephyr stack; the sentinel
 *   is what the overflow would have overwritten, and Zephyr's own check reports it.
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
