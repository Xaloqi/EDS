/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_can_fault.h
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. A fault command for the examples'
 *          DTC monitors, sent from the tester side as one raw CAN frame, so a
 *          board can be driven the way native_sim is with -dtc_fault_file /
 *          -joint_fault_file. Built only with -DDIAG_BENCH_CAN_FAULT=ON
 *          (examples/dual_transport_ecu, examples/robot_joint_controller_ecu);
 *          no default build and no release image has it, and
 *          scripts/verify_no_test_hooks.py refuses an image that links it.
 *
 * THE FRAME: classic CAN, standard ID BENCH_CAN_FAULT_ID (0x6F0), DLC >= 2,
 *   data[0] = BENCH_CAN_FAULT_MARKER (0xFA), data[1] = 0x01 fault on,
 *   0x00 fault off. Any other frame on the ID is ignored. 0x6F0 is not one of
 *   the examples' diagnostic IDs (0x7E0, 0x7DF, 0x7E8, 0x5E8).
 *
 *     cansend can0 6F0#FA01     fault on
 *     cansend can0 6F0#FA00     fault off
 *
 * SAFETY CONTEXT : Example bench code — not safety-assessed.
 * =============================================================================
 */

#ifndef BENCH_CAN_FAULT_H
#define BENCH_CAN_FAULT_H

#define BENCH_CAN_FAULT_ID      (0x6F0U)
#define BENCH_CAN_FAULT_MARKER  (0xFAU)

#define BENCH_CAN_FAULT_NONE    (-1)   /* no new command */
#define BENCH_CAN_FAULT_OFF     (0)
#define BENCH_CAN_FAULT_ON      (1)

/**
 * The newest fault command received since the last call, or
 * BENCH_CAN_FAULT_NONE. The first call installs the RX filter on the
 * devicetree's can0 alias and logs a "BENCH:" line once, so a console shows
 * which image is running. Call it from one thread only (it does not block).
 */
int bench_can_fault_take(void);

#endif /* BENCH_CAN_FAULT_H */
