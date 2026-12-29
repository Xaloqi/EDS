/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/robot_joint_controller_ecu/src/joint_fault_bench_can.c
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. joint_fault_mode() for
 *          -DDIAG_BENCH_CAN_FAULT=ON, on any board: the over-temperature fault
 *          is set and healed by a raw CAN frame from the tester side
 *          (examples/common/bench/bench_can_fault.h: 6F0#FA01 on, 6F0#FA00
 *          off), as -joint_fault_file does on native_sim (EDS#755). It starts
 *          healed (JOINT_FAULT_OFF), not on the ramp, so the DTC fails only
 *          when the bench says so, also after a power cycle. It replaces
 *          joint_fault_fixed.c / joint_fault_native_sim.c in such a build
 *          (CMakeLists.txt); no default build has it.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "joint_sim.h"

#include "bench_can_fault.h"

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(joint_fault, LOG_LEVEL_INF);

static joint_fault_mode_t s_bench_mode = JOINT_FAULT_OFF;

joint_fault_mode_t joint_fault_mode(uint32_t now_ms)
{
    int cmd = bench_can_fault_take();

    (void)now_ms;
    if (cmd != BENCH_CAN_FAULT_NONE) {
        s_bench_mode = (cmd == BENCH_CAN_FAULT_ON) ? JOINT_FAULT_ON : JOINT_FAULT_OFF;
        LOG_INF("BENCH: fault %s", (cmd == BENCH_CAN_FAULT_ON) ? "on" : "off");
    }
    return s_bench_mode;
}
