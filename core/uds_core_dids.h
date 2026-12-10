// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_core_dids.h
 *
 * PURPOSE: Data identifiers the stack serves itself, from its own state.
 *          SID 0x22 asks this table before the generated DID table, so a
 *          core DID answers the same in every example and cannot be
 *          overridden or mis-sourced by a YAML entry (codegen refuses one).
 *
 *          Served today:
 *            0xF186  ActiveDiagnosticSession  1 byte, the active session
 *                    type (the value 0x10 uses as its sub-function), every
 *                    session, no SecurityAccess, read only [EDS#651].
 *
 *          Reserved for later (codegen already refuses a YAML entry for
 *          them, so the example YAMLs never have to change again):
 *            0xF184  ApplicationSoftwareFingerprint
 *            0xFF00  UDSVersionDataIdentifier
 *
 * THREAD SAFETY: a read of the session state; runs in the executor thread
 *          with the other 0x22 reads (EDS#197), so no new concurrency.
 * =============================================================================
 */

#ifndef UDS_CORE_DIDS_H
#define UDS_CORE_DIDS_H

#include "uds_session.h"
#include "uds_types.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** ActiveDiagnosticSession (ISO 14229-1:2026 Annex C). */
#define UDS_CORE_DID_ACTIVE_SESSION    (0xF186U)

/**
 * @brief True when the stack serves @p did_id itself.
 */
bool uds_core_did_serves(uint16_t did_id);

/**
 * @brief Read a core DID.
 *
 * @param[in]  session_ctx  Session state (must not be NULL).
 * @param[in]  did_id       A DID for which uds_core_did_serves() is true.
 * @param[out] buf          Receives the DID data.
 * @param[in]  buf_len      Capacity of @p buf.
 * @param[out] out_len      Bytes written.
 *
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_NULL_PTR, UDS_STATUS_ERR_BUFFER_OVERFLOW
 *         (when @p buf_len is too small) or UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE
 *         (not a core DID).
 */
uds_status_t uds_core_did_read(
    const uds_session_ctx_t *session_ctx,
    uint16_t                 did_id,
    uint8_t                 *buf,
    uint16_t                 buf_len,
    uint16_t                *out_len);

#ifdef __cplusplus
}
#endif

#endif /* UDS_CORE_DIDS_H */
