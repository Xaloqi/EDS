/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_fault_inject.c
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. [EDS#870] See bench_fault_inject.h.
 *
 * SAFETY CONTEXT : Example bench code — not safety-assessed.
 * =============================================================================
 */

#include "bench_fault_inject.h"
#include "routine_database.h"

#include <zephyr/kernel.h>
#include <zephyr/fatal.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(bench_fault_inject, LOG_LEVEL_INF);

static uds_status_t start_fault(const uint8_t *opt_buf, uint8_t opt_len,
                                uint8_t *result_buf, uint8_t result_buf_len,
                                uint8_t *result_len)
{
    ARG_UNUSED(result_buf);
    ARG_UNUSED(result_buf_len);

    if (result_len == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    *result_len = 0U;
    if ((opt_buf == NULL) || (opt_len != 1U)) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    switch (opt_buf[0]) {
    case K_ERR_KERNEL_OOPS:
        k_oops();
        break;
    case K_ERR_KERNEL_PANIC:
        k_panic();
        break;
    default:
        break;
    }
    return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
}

uds_status_t bench_fault_inject_register(void)
{
    static const routine_entry_t entry = {
        .rid            = BENCH_FAULT_INJECT_RID,
        .support_flags  = ROUTINE_SUPPORT_START,
        .min_session    = (uint8_t)UDS_SESSION_EXTENDED,
        .security_level = 0U,
        .start_cb       = start_fault,
        .description    = "BENCH fault injection",
    };

    LOG_WRN("BENCH: routine 0x%04X raises a fatal error. Not for production.",
            (unsigned)BENCH_FAULT_INJECT_RID);
    return routine_database_register(&entry);
}
