// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_fault_record.h
 *
 * PURPOSE: [EDS#870] The fatal-error handler of the fault record. The record,
 *          the commit and the DID callbacks are in core/eds_fault_record.h.
 *
 * USE: the application defines Zephyr's handler and calls this one:
 *
 *          void k_sys_fatal_error_handler(unsigned int reason,
 *                                         const struct arch_esf *esf)
 *          {
 *              eds_fault_record_handler(reason, esf);
 *          }
 * =============================================================================
 */

#ifndef ZEPHYR_FAULT_RECORD_H
#define ZEPHYR_FAULT_RECORD_H

#include <zephyr/kernel.h>
#include <zephyr/fatal.h>

#include "eds_fault_record.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Store the fault in the retained area, then reboot or halt
 *        (CONFIG_EDS_FAULT_RECORD_ON_FATAL_REBOOT / _HALT). Does not return.
 *
 * It writes no flash, waits for nothing, does not log or flush the log, and
 * does not feed the watchdog: if it hangs, the watchdog still resets the
 * board. With deferred logging, Zephyr's own fault dump is therefore lost at
 * the reboot; the record is what is left.
 */
FUNC_NORETURN void eds_fault_record_handler(unsigned int reason, const struct arch_esf *esf);

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_FAULT_RECORD_H */
