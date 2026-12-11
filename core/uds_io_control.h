// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_io_control.h
 *
 * PURPOSE: [EDS#654] Which data identifiers are under I/O control (SID 0x2F),
 *          and the hand-back when that control must end.
 *
 *          SID 0x2F records a DID here after a positive request with
 *          inputOutputControlParameter 0x01, 0x02 or 0x03, and removes it
 *          after a positive 0x00. When control must end without a request,
 *          the stack calls the DID's io_control_cb(0x00, NULL, 0, buf, &len)
 *          itself, once per controlled DID, and forgets the DID whatever the
 *          callback returns (ISO 14229-1:2026 clause 9.2.1: the server hands
 *          control back; clause 12.2 has no end events of its own):
 *
 *            - every return to the default session (an S3 timeout, 10 01, a
 *              transport's disconnect), and ECUReset: all controlled DIDs;
 *            - a change between two non-default sessions: only the DIDs whose
 *              0x2F access needs a security level (write_access_level > 0),
 *              because that change re-locks security and control that
 *              depended on the unlock ends with it; other control continues.
 *
 *          A refusal cannot be answered (there is no request): it is counted
 *          and reported to an optional notify callback. The application's
 *          output must be back in its safe state whatever it returned (HARA
 *          assumption 5): EDS ends its own record, not the actuator's.
 *
 *          Bounded: at most EDS_IO_CONTROL_MAX_DIDS DIDs under control at
 *          once. A 0x2F request that would exceed it is refused with NRC 0x22
 *          before the callback runs, so no control exists that EDS cannot end.
 *          Codegen refuses a YAML with more io_control DIDs than the default
 *          bound of 16, so a generated ECU never reaches it.
 *
 * THREAD SAFETY: Not thread-safe. Called only where the server is owned: the
 *          executor thread (EDS#197), or under the transport lock on the
 *          lock path, the same place a 0x2F request runs. No lock of this
 *          module's own is held while a callback runs, and the callback may
 *          call back into the application freely; it must not call into the
 *          UDS server.
 *
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef UDS_IO_CONTROL_H
#define UDS_IO_CONTROL_H

#include "uds_types.h"
#include "did_database.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Most DIDs under I/O control at once (override with -DEDS_IO_CONTROL_MAX_DIDS=n). */
#ifndef EDS_IO_CONTROL_MAX_DIDS
#define EDS_IO_CONTROL_MAX_DIDS    (16U)
#endif

/**
 * @brief Called after the stack ended control of @p did_id itself.
 * @param did_id     The DID.
 * @param cb_status  What its io_control_cb(0x00) returned (UDS_STATUS_OK, or
 *                   the refusal). Runs after the DID was forgotten.
 */
typedef void (*uds_io_control_end_notify_fn)(uint16_t did_id, uds_status_t cb_status);

/** @brief Forget every controlled DID (uds_server_init() calls this). */
void uds_io_control_init(void);

/** @brief True while @p did_id is under tester I/O control. */
bool uds_io_control_is_controlled(uint16_t did_id);

/** @brief True if @p did_id can be recorded (already is, or a slot is free). */
bool uds_io_control_has_room(uint16_t did_id);

/** @brief Record @p did_id as controlled. Returns false when full (nothing recorded). */
bool uds_io_control_set(uint16_t did_id);

/** @brief Forget @p did_id (after a positive returnControlToECU). */
void uds_io_control_clear(uint16_t did_id);

/** @brief Number of DIDs under control. */
uint8_t uds_io_control_count(void);

/**
 * @brief End control without a request: hand it back through each DID's
 *        io_control_cb(0x00) and forget the DID whatever it returns.
 *
 * @param secured_only  false: every controlled DID (return to default, reset).
 *                      true: only DIDs whose write_access_level (the level
 *                      0x2F needs) is above 0 (a non-default to non-default
 *                      session change); the others stay under control.
 */
void uds_io_control_end(bool secured_only);

/** @brief True if control of @p entry may continue. */
struct uds_io_control_check;   /* what the caller's rule reads; opaque here */
typedef bool (*uds_io_control_keep_fn)(const did_entry_t                 *entry,
                                       const struct uds_io_control_check *check);

/**
 * @brief [EDS#731] End control of every DID for which @p keep returns false,
 *        and of any DID no longer in the database. Same hand-back as
 *        uds_io_control_end().
 */
void uds_io_control_end_unless(uds_io_control_keep_fn           keep,
                               const struct uds_io_control_check *check);

/** @brief Callbacks that refused (or a DID that vanished from the database) since init. */
uint32_t uds_io_control_end_refusals(void);

/** @brief Register an optional notification of each hand-back (NULL = none). */
void uds_io_control_set_end_notify(uds_io_control_end_notify_fn cb);

#ifdef __cplusplus
}
#endif

#endif /* UDS_IO_CONTROL_H */
