/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/robot_joint_controller_ecu/src/joint_fault_fixed.c
 *
 * PURPOSE: [EDS#755] joint_fault_mode() for every board but native_sim: the
 *          temperature always follows the ramp. See joint_sim.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "joint_sim.h"

joint_fault_mode_t joint_fault_mode(uint32_t now_ms)
{
    (void)now_ms;
    return JOINT_FAULT_AUTO;
}
