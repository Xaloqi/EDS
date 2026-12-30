// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_fault_record.h
 *
 * PURPOSE: [EDS#870] A fatal error leaves a record in a RAM area that keeps its
 *          content over a warm reset; the next boot turns it into one DTC with
 *          a snapshot. This file is the RTOS-independent part: the record, the
 *          rules for storing it, and the commit at boot. The Zephyr part (the
 *          fatal-error handler, the area, the reset cause) is
 *          platform/zephyr/zephyr_fault_record.{c,h}.
 *
 *          Built only with CONFIG_EDS_FAULT_RECORD (default n,
 *          cmake/eds_fault_record.cmake).
 *
 * AREA: 64 bytes, 4-byte aligned, in the layout of Zephyr's retention
 *       subsystem (zephyr,retention with prefix = [45 46], checksum = <2>),
 *       so retention_is_valid() accepts it (on a little-endian CPU). All fields
 *       little-endian:
 *
 *         0  prefix 0x45 0x46 ("EF")
 *         2  version (1)
 *         3  state (EDS_FAULT_RECORD_STATE_*)
 *         4  PC           8  LR            (0: not available)
 *        12  uptime in ms                  (0xFFFFFFFF: not available)
 *        16  later faults (saturates at 0xFFFF)
 *        18  reason (Zephyr's, 0xFE for a larger one)
 *        19  reserved (0)
 *        20  thread name, 12 characters, zero-padded, truncated
 *        32  reserved (0)
 *        62  CRC-16/XMODEM over bytes 2..61 (Zephyr's crc16_itu_t(), seed 0)
 *
 * RULES:
 *   - The first fault is kept: it is usually the cause. A fault while a record
 *     is waiting only steps "later faults".
 *   - The commit marks the record "committing" before it does anything else.
 *     A boot that finds that mark does not try again: it clears the area and
 *     sets the DTC without a snapshot.
 *   - A record that fails its prefix, version or CRC is ignored.
 *
 * WHAT IT IS NOT: diagnostic information, not a safety mechanism. It does not
 *   cover a power loss, or a fault on every boot before the commit.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef EDS_FAULT_RECORD_H
#define EDS_FAULT_RECORD_H

#include "uds_types.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Size of the retained area, in bytes and in 32-bit words. */
#define EDS_FAULT_RECORD_AREA_BYTES       (64U)
#define EDS_FAULT_RECORD_AREA_WORDS       (16U)

/** The retention prefix; the devicetree node's `prefix` must be the same. */
#define EDS_FAULT_RECORD_PREFIX_0         (0x45U)
#define EDS_FAULT_RECORD_PREFIX_1         (0x46U)

#define EDS_FAULT_RECORD_VERSION          (1U)

/** Commit state. */
#define EDS_FAULT_RECORD_STATE_NEW        (1U)  /**< Written by the handler, not committed. */
#define EDS_FAULT_RECORD_STATE_COMMITTING (2U)  /**< A boot has started to commit it. */

#define EDS_FAULT_RECORD_THREAD_LEN       (12U)
#define EDS_FAULT_RECORD_UPTIME_UNKNOWN   (0xFFFFFFFFU)
/** The class DID's value when there is no fault to report. */
#define EDS_FAULT_RECORD_CLASS_NONE       (0xFFU)

/** Data lengths of the five DIDs (multi-byte values are big-endian). */
#define EDS_FAULT_RECORD_DID_CLASS_LEN    (1U)   /**< Zephyr's reason; 0xFF none. */
#define EDS_FAULT_RECORD_DID_PC_LEN       (8U)   /**< PC, then LR; 0 not available. */
#define EDS_FAULT_RECORD_DID_THREAD_LEN   (12U)  /**< Thread name, zero-padded. */
#define EDS_FAULT_RECORD_DID_COUNT_LEN    (2U)   /**< Faults since the last commit, this one included. */
#define EDS_FAULT_RECORD_DID_CAUSE_LEN    (4U)   /**< Zephyr hwinfo reset-cause flags; 0 unknown. */

/** One fault, as decoded from the area. */
typedef struct {
    uint8_t  reason;
    uint8_t  state;
    uint16_t later_faults;
    uint32_t pc;
    uint32_t lr;
    uint32_t uptime_ms;
    char     thread[EDS_FAULT_RECORD_THREAD_LEN];   /**< Not terminated when 12 long. */
} eds_fault_record_t;

/** What the commit needs to know. The DTC and the DIDs are registered by the
 *  application (or its generated code) like any other; the DIDs use the read
 *  callbacks below. */
typedef struct {
    uint32_t dtc_code;         /**< The fault DTC. */
    uint8_t  snapshot_record;  /**< Its snapshot record that holds the DIDs; 0 = none. */
    uint16_t did_class;
    uint16_t did_pc;
    uint16_t did_thread;
    uint16_t did_count;
    uint16_t did_cause;
} eds_fault_record_cfg_t;

typedef enum {
    EDS_FAULT_RECORD_NONE        = 0,  /**< No fault since the last commit. */
    EDS_FAULT_RECORD_COMMITTED   = 1,  /**< The DTC is set, with its snapshot. */
    EDS_FAULT_RECORD_NO_SNAPSHOT = 2   /**< An earlier commit did not finish: the DTC is set without a snapshot. */
} eds_fault_record_result_t;

/* --------------------------------------------------------------------------
 * Store: for the fatal-error handler
 * -------------------------------------------------------------------------- */

/**
 * @brief Store @p rec, or step "later faults" if a record is waiting.
 *
 * Plain word stores to the area, then eds_fault_record_port_sync(). No flash,
 * no lock, no wait. The uptime is stored as not available: add it afterwards
 * with eds_fault_record_store_uptime(). rec->state, rec->later_faults and
 * rec->uptime_ms are ignored.
 * @return true if @p rec was stored, false if an earlier fault was kept or
 *         there is no area.
 */
bool eds_fault_record_store(const eds_fault_record_t *rec);

/** @brief Add the uptime to the record eds_fault_record_store() just stored. */
void eds_fault_record_store_uptime(uint32_t uptime_ms);

/* --------------------------------------------------------------------------
 * Commit: once per boot, in the application's thread
 * -------------------------------------------------------------------------- */

/**
 * @brief Turn a waiting record into the fault DTC.
 *
 * Call once per boot, after uds_generated_init() (the DTC, the DIDs and the
 * snapshot layout are registered and the DTC mirror is loaded) and before the
 * UDS loop. With operation cycles (EDS#827), call it after
 * dtc_database_operation_cycle_start().
 *
 *   - A new record: marks it "committing", raises the DTC (status bits 0, 1, 2,
 *     3 and 5) so that EDS#388 captures the DIDs, writes the DTC mirror and
 *     clears the area.
 *   - A "committing" record: clears the area first, then raises the DTC with
 *     the DIDs unreadable, so no snapshot is taken (one that an earlier fault
 *     left is unchanged).
 *   - None: reports the DTC's test as passed (testFailed and the two
 *     notCompleted bits clear; confirmedDTC stays), and takes the DIDs' values
 *     from the stored snapshot, so 0x22 keeps answering the last fault.
 *
 * @param[in]  cfg     Must not be NULL.
 * @param[out] result  What was found. May be NULL.
 * @param[out] rec     The record, for a log line; written unless the result is
 *                     EDS_FAULT_RECORD_NONE. May be NULL.
 * @return UDS_STATUS_OK. An error from the DTC database before anything was
 *         changed (e.g. the DTC is not registered: the area is left as it is),
 *         or from the DTC or NVM write: the area is cleared, and the mirror
 *         retries a failed NVM write (dtc_mirror.h).
 */
uds_status_t eds_fault_record_commit(const eds_fault_record_cfg_t *cfg,
                                     eds_fault_record_result_t    *result,
                                     eds_fault_record_t           *rec);

/* --------------------------------------------------------------------------
 * DID read callbacks (did_read_cb_fn)
 * -------------------------------------------------------------------------- */

uds_status_t eds_fault_record_read_class(uint8_t *buf, uint16_t buf_len, uint16_t *out_len);
uds_status_t eds_fault_record_read_pc(uint8_t *buf, uint16_t buf_len, uint16_t *out_len);
uds_status_t eds_fault_record_read_thread(uint8_t *buf, uint16_t buf_len, uint16_t *out_len);
uds_status_t eds_fault_record_read_count(uint8_t *buf, uint16_t buf_len, uint16_t *out_len);
uds_status_t eds_fault_record_read_cause(uint8_t *buf, uint16_t buf_len, uint16_t *out_len);

/* --------------------------------------------------------------------------
 * Port: supplied by the platform (platform/zephyr/zephyr_fault_record.c)
 * -------------------------------------------------------------------------- */

/** @brief The area's EDS_FAULT_RECORD_AREA_WORDS words, or NULL if there is none (yet). */
volatile uint32_t *eds_fault_record_port_area(void);

/** @brief Make the stores to the area reach the RAM (clean a write-back cache).
 *         Called in the fatal-error handler: no lock, no wait. */
void eds_fault_record_port_sync(void);

/** @brief Why this boot started: Zephyr's hwinfo flags, or 0 if unknown. */
uint32_t eds_fault_record_port_reset_cause(void);

#ifdef __cplusplus
}
#endif

#endif /* EDS_FAULT_RECORD_H */
