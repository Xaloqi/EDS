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
 *            0xF184  ApplicationSoftwareFingerprint, when configured
 *                    (uds_fingerprint_configure(), YAML
 *                    programming.fingerprint) [EDS#651]: the fingerprint
 *                    of the last COMPLETED download, from NVM, or the
 *                    configured length of 0x00 before any.
 *            0xFF00  UDSVersionDataIdentifier  4 bytes, 03 00 00 00: the ISO
 *                    14229-1 edition the stack implements (2026), every
 *                    session, no SecurityAccess, read only. It names the
 *                    edition; it is not a conformance claim [EDS#651].
 *
 *          The programming fingerprint [EDS#651, identification-DIDs note
 *          §4.2]: the tester writes it with 0x2E to the configured write
 *          DID in the programming session, at the configured security
 *          level. EDS keeps it in RAM (the latch) until the download it
 *          belongs to ends: 0x37 accepting a download (per-block verify,
 *          image policy) commits it to NVM_KEY_SW_FINGERPRINT; a failed
 *          0x37, an aborted transfer or the end of the session drops it.
 *          A failed or interrupted download leaves the previous record.
 *
 * THREAD SAFETY: a read of the session state; runs in the executor thread
 *          with the other 0x22 reads (EDS#197), so no new concurrency.
 * =============================================================================
 */

#ifndef UDS_CORE_DIDS_H
#define UDS_CORE_DIDS_H

#include "uds_session.h"
#include "uds_security.h"
#include "uds_types.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** ActiveDiagnosticSession (ISO 14229-1:2026 Annex C). */
#define UDS_CORE_DID_ACTIVE_SESSION    (0xF186U)

/** ApplicationSoftwareFingerprint (ISO 14229-1:2026 Annex C; content and
 *  format are the vehicle manufacturer's: EDS stores the bytes as written). */
#define UDS_CORE_DID_SW_FINGERPRINT    (0xF184U)

/** UDSVersionDataIdentifier (ISO 14229-1:2026 Annex C). */
#define UDS_CORE_DID_UDS_VERSION       (0xFF00U)

#if !defined(EDS_FINGERPRINT_MAX_BYTES) && defined(CONFIG_EDS_FINGERPRINT_MAX_BYTES)
#define EDS_FINGERPRINT_MAX_BYTES  (CONFIG_EDS_FINGERPRINT_MAX_BYTES)
#endif
/** Largest configurable fingerprint (RAM: two buffers of this size). */
#ifndef EDS_FINGERPRINT_MAX_BYTES
#define EDS_FINGERPRINT_MAX_BYTES  (32U)
#endif

/** Wire format of NVM_KEY_SW_FINGERPRINT: 'F' 'P', version, length, data,
 *  CRC-32 (big-endian) over everything before it. */
#define UDS_FINGERPRINT_FORMAT_VERSION  ((uint8_t)1U)
#define UDS_FINGERPRINT_NVM_OVERHEAD    (8U)

/** The programming fingerprint, from YAML programming.fingerprint. */
typedef struct {
    uint16_t write_did;       /**< DID the tester writes with 0x2E (not F184, F186, FF00). */
    uint8_t  length;          /**< Fingerprint bytes, 1..EDS_FINGERPRINT_MAX_BYTES. */
    uint8_t  security_level;  /**< SecurityAccess level the write needs (0 = none). */
} uds_fingerprint_cfg_t;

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

/**
 * @brief Configure the programming fingerprint and load the committed record.
 * Call once at init, after nvm_store_init(). Without it F184 is not served
 * and the write DID is an ordinary (unknown) DID.
 * @param[in] cfg  The configuration, or NULL to turn the feature off.
 * @return UDS_STATUS_OK (also when NVM holds no record, or one for another
 *         length: F184 then reads as zeros), UDS_STATUS_ERR_INVALID_PARAM
 *         (bad cfg: nothing configured), or UDS_STATUS_ERR_NVM_DATA_CORRUPT
 *         (the record failed its checks: configured, F184 reads zeros).
 */
uds_status_t uds_fingerprint_configure(const uds_fingerprint_cfg_t *cfg);

/** @brief True when @p did_id is the configured fingerprint write DID. */
bool uds_fingerprint_is_write_did(uint16_t did_id);

/**
 * @brief SID 0x2E on the write DID: latch the fingerprint (RAM only).
 * Checks, in the order of ISO 14229-1:2026 Figure 27: the programming
 * session (else NRC 0x31), the exact length (0x13), the security level (0x33).
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
 *         UDS_STATUS_ERR_INVALID_PARAM, UDS_STATUS_ERR_SEC_NOT_UNLOCKED or
 *         UDS_STATUS_ERR_NULL_PTR.
 */
uds_status_t uds_fingerprint_write(
    const uds_session_ctx_t  *session_ctx,
    const uds_security_ctx_t *security_ctx,
    const uint8_t            *buf,
    uint16_t                  len);

/** @brief Forget a latched fingerprint (aborted transfer, session end,
 *         failed 0x37). Safe to call at any time. */
void uds_fingerprint_drop(void);

/**
 * @brief 0x37 accepted a download: store the latched fingerprint.
 * Nothing latched: nothing written, the previous record stays. The latch is
 * dropped either way.
 * @return UDS_STATUS_OK, or the nvm_store_write() error (F184 then keeps the
 *         previous value; counted by uds_fingerprint_commit_failures()).
 */
uds_status_t uds_fingerprint_commit(void);

/** @brief Number of commits whose NVM write failed since boot. */
uint32_t uds_fingerprint_commit_failures(void);

#if defined(UNIT_TEST)
/** @brief True while a fingerprint is latched. Test use only. */
bool uds_fingerprint_latched(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* UDS_CORE_DIDS_H */
