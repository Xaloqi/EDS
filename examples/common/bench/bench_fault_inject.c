/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 Xaloqi */
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/common/bench/bench_fault_inject.c
 *
 * PURPOSE: BENCH ONLY, NOT FOR PRODUCTION. [EDS#870, TestLab#188]
 *          See bench_fault_inject.h.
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

#if defined(CONFIG_CPU_CORTEX_M)
/* A call through a NULL function pointer. A read or a write through NULL would
 * not do: address 0 is memory on these parts (the ITCM on the STM32H7, flash on
 * many others), so it raises nothing. The call always faults: bit 0 of the
 * target is clear, which is not Thumb state (UsageFault, INVSTATE). The stacked
 * PC is 0, the LR is here. */
static void call_null(void)
{
    void (*volatile fn)(void) = NULL;

    fn();
}

/* Recurse until the stack guard reports it: the MPU guard region, or PSPLIM on
 * ARMv8-M. volatile, and the use of the buffer after the call, keep every frame. */
static uint32_t overflow_stack(uint32_t depth)
{
    volatile uint8_t frame[64];

    frame[depth % sizeof(frame)] = (uint8_t)depth;
    if (depth == UINT32_MAX) {
        return 0U;                     /* never reached: the stack ends first */
    }
    return overflow_stack(depth + 1U) + frame[depth % sizeof(frame)];
}
#elif defined(CONFIG_ARCH_POSIX) && defined(CONFIG_STACK_SENTINEL)
/* native_sim runs a thread on a host stack, not on its Zephyr stack, so a
 * recursion would end in a host SIGSEGV. This writes what an overflow of the
 * Zephyr stack writes first, its lowest word. Zephyr's own check
 * (CONFIG_STACK_SENTINEL) finds it at the next context switch. */
static void break_stack_sentinel(void)
{
    *(volatile uint32_t *)k_current_get()->stack_info.start = 0U;
    k_yield();
}
#endif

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
#if defined(CONFIG_CPU_CORTEX_M)
    case K_ERR_ARM_USAGE_ILLEGAL_EPSR:
        call_null();
        break;
#endif
#if defined(CONFIG_CPU_CORTEX_M) && defined(CONFIG_HW_STACK_PROTECTION)
    case K_ERR_STACK_CHK_FAIL:
        (void)overflow_stack(0U);
        break;
#elif defined(CONFIG_ARCH_POSIX) && defined(CONFIG_STACK_SENTINEL)
    case K_ERR_STACK_CHK_FAIL:
        break_stack_sentinel();
        break;
#endif
    case K_ERR_KERNEL_OOPS:
        k_oops();
        break;
    case K_ERR_KERNEL_PANIC:
        k_panic();
        break;
    default:                           /* unknown, or not possible on this target */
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
