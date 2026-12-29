/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_can_fault.c
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. See bench_can_fault.h.
 *
 * The frames come in through a Zephyr RX filter of their own into a message
 * queue (the driver's callback context), and are read without blocking by
 * the example's monitor thread. A filter that cannot be installed is logged
 * once and leaves the monitor as it is without the option.
 *
 * SAFETY CONTEXT : Example bench code — not safety-assessed.
 * =============================================================================
 */

#include "bench_can_fault.h"

#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(bench_can_fault, LOG_LEVEL_INF);

K_MSGQ_DEFINE(s_bench_fault_q, sizeof(struct can_frame), 4, 4);

static bool s_tried;
static bool s_installed;

static void install(void)
{
    const struct device *dev = DEVICE_DT_GET(DT_ALIAS(can0));
    struct can_filter    f   = {
        .id    = (uint32_t)BENCH_CAN_FAULT_ID,
        .mask  = (uint32_t)CAN_STD_ID_MASK,
        .flags = 0U,
    };
    int id;

    s_tried = true;
    if (!device_is_ready(dev)) {
        LOG_ERR("BENCH: CAN fault trigger: can0 not ready");
        return;
    }
    id = can_add_rx_filter_msgq(dev, &s_bench_fault_q, &f);
    if (id < 0) {
        LOG_ERR("BENCH: CAN fault trigger: no RX filter (%d)", id);
        return;
    }
    s_installed = true;
    LOG_WRN("BENCH: CAN fault trigger on 0x%03X (bench image, not for production)",
            (unsigned)BENCH_CAN_FAULT_ID);
}

int bench_can_fault_take(void)
{
    struct can_frame fr;
    int              cmd = BENCH_CAN_FAULT_NONE;

    if (!s_tried) {
        install();
    }
    if (!s_installed) {
        return BENCH_CAN_FAULT_NONE;
    }
    while (k_msgq_get(&s_bench_fault_q, &fr, K_NO_WAIT) == 0) {
        if ((fr.dlc >= 2U) && ((fr.flags & (uint8_t)CAN_FRAME_RTR) == 0U) &&
            (fr.data[0] == (uint8_t)BENCH_CAN_FAULT_MARKER)) {
            if (fr.data[1] == 0x01U) {
                cmd = BENCH_CAN_FAULT_ON;
            } else if (fr.data[1] == 0x00U) {
                cmd = BENCH_CAN_FAULT_OFF;
            } else {
                /* ignored */
            }
        }
    }
    return cmd;
}
