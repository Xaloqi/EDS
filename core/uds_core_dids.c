// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_core_dids.c
 *
 * PURPOSE: Data identifiers the stack serves from its own state.
 *          See uds_core_dids.h.
 *
 * SAFETY  : ASIL-B candidate. Read-only; no state of its own.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "uds_core_dids.h"
#include "uds_transfer_ctx.h"   /* uds_transfer_crc32_update / _finalise */
#include "nvm_store.h"

#include <stddef.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * [EDS#651] Programming fingerprint state
 * -------------------------------------------------------------------------- */

#define FP_MAGIC_0       ((uint8_t)0x46U)   /* 'F' */
#define FP_MAGIC_1       ((uint8_t)0x50U)   /* 'P' */
#define FP_HEADER_BYTES  (4U)               /* magic 2, version 1, length 1 */
#define FP_CRC_BYTES     (4U)
#define FP_RECORD_MAX    ((uint32_t)EDS_FINGERPRINT_MAX_BYTES + (uint32_t)UDS_FINGERPRINT_NVM_OVERHEAD)

#if (EDS_FINGERPRINT_MAX_BYTES < 1) || (EDS_FINGERPRINT_MAX_BYTES > 255)
#error "EDS_FINGERPRINT_MAX_BYTES must be 1..255"
#endif

static bool     s_fp_configured = false;
static uds_fingerprint_cfg_t s_fp_cfg;
static bool     s_fp_latched = false;
static uint8_t  s_fp_latch[EDS_FINGERPRINT_MAX_BYTES];
static uint8_t  s_fp_committed[EDS_FINGERPRINT_MAX_BYTES];   /* zeros until a commit */
static uint32_t s_fp_commit_failures = 0U;

static uint32_t fp_crc(const uint8_t *buf, uint32_t len)
{
    return uds_transfer_crc32_finalise(
        uds_transfer_crc32_update(0xFFFFFFFFUL, buf, len));
}

/* Restore s_fp_committed from NVM. Zeros when there is no usable record. */
static uds_status_t fp_load(void)
{
    uint8_t      rec[FP_RECORD_MAX];
    size_t       got = 0U;
    uint32_t     body;
    uint32_t     stored_crc;
    uds_status_t status;

    (void)memset(s_fp_committed, 0, sizeof(s_fp_committed));
    status = nvm_store_read(NVM_KEY_SW_FINGERPRINT, rec, sizeof(rec), &got);
    if (status != UDS_STATUS_OK) {
        return UDS_STATUS_OK;              /* no record (or no NVM): zeros */
    }
    if ((got < ((size_t)FP_HEADER_BYTES + (size_t)FP_CRC_BYTES))
            || (rec[0] != FP_MAGIC_0) || (rec[1] != FP_MAGIC_1)
            || (rec[2] != UDS_FINGERPRINT_FORMAT_VERSION)
            || (got != ((size_t)FP_HEADER_BYTES + (size_t)rec[3] + (size_t)FP_CRC_BYTES))) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    body = (uint32_t)FP_HEADER_BYTES + (uint32_t)rec[3];
    stored_crc = ((uint32_t)rec[body] << 24U) | ((uint32_t)rec[body + 1U] << 16U)
               | ((uint32_t)rec[body + 2U] << 8U) | (uint32_t)rec[body + 3U];
    if (stored_crc != fp_crc(rec, body)) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    if (rec[3] == s_fp_cfg.length) {
        (void)memcpy(s_fp_committed, &rec[FP_HEADER_BYTES], (size_t)s_fp_cfg.length);
    }
    /* A record of another length (the YAML changed): not applied, zeros. */
    return UDS_STATUS_OK;
}

uds_status_t uds_fingerprint_configure(const uds_fingerprint_cfg_t *cfg)
{
    s_fp_configured = false;
    s_fp_latched = false;
    if (cfg == NULL) {
        return UDS_STATUS_OK;
    }
    if ((cfg->length == 0U) || (cfg->length > (uint8_t)EDS_FINGERPRINT_MAX_BYTES)
            || (cfg->write_did == (uint16_t)UDS_CORE_DID_SW_FINGERPRINT)
            || (cfg->write_did == (uint16_t)UDS_CORE_DID_ACTIVE_SESSION)
            || (cfg->write_did == (uint16_t)UDS_CORE_DID_UDS_VERSION)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    s_fp_cfg = *cfg;
    s_fp_configured = true;
    return fp_load();
}

bool uds_fingerprint_is_write_did(uint16_t did_id)
{
    return s_fp_configured && (did_id == s_fp_cfg.write_did);
}

uds_status_t uds_fingerprint_write(
    const uds_session_ctx_t  *session_ctx,
    const uds_security_ctx_t *security_ctx,
    const uint8_t            *buf,
    uint16_t                  len)
{
    uds_session_type_t session = UDS_SESSION_DEFAULT;
    bool               unlocked = false;
    uds_status_t       status;

    if ((session_ctx == NULL) || (security_ctx == NULL) || (buf == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (!s_fp_configured) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    /* Figure 27: the DID supports 0x2E in the active session -> else 0x31. */
    status = uds_session_get_active(session_ctx, &session);
    if ((status != UDS_STATUS_OK) || (session != UDS_SESSION_PROGRAMMING)) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    /* Total length -> 0x13. */
    if (len != (uint16_t)s_fp_cfg.length) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    /* Security -> 0x33. */
    if (s_fp_cfg.security_level > 0U) {
        status = uds_security_is_unlocked(security_ctx, s_fp_cfg.security_level, &unlocked);
        if ((status != UDS_STATUS_OK) || !unlocked) {
            return UDS_STATUS_ERR_SEC_NOT_UNLOCKED;
        }
    }
    (void)memcpy(s_fp_latch, buf, (size_t)len);
    s_fp_latched = true;
    return UDS_STATUS_OK;
}

void uds_fingerprint_drop(void)
{
    s_fp_latched = false;
    (void)memset(s_fp_latch, 0, sizeof(s_fp_latch));
}

uds_status_t uds_fingerprint_commit(void)
{
    uint8_t      rec[FP_RECORD_MAX];
    uint32_t     body;
    uint32_t     crc;
    uds_status_t status;

    if (!s_fp_configured || !s_fp_latched) {
        uds_fingerprint_drop();
        return UDS_STATUS_OK;              /* nothing to commit: previous stays */
    }
    rec[0] = FP_MAGIC_0;
    rec[1] = FP_MAGIC_1;
    rec[2] = UDS_FINGERPRINT_FORMAT_VERSION;
    rec[3] = s_fp_cfg.length;
    (void)memcpy(&rec[FP_HEADER_BYTES], s_fp_latch, (size_t)s_fp_cfg.length);
    body = (uint32_t)FP_HEADER_BYTES + (uint32_t)s_fp_cfg.length;
    crc = fp_crc(rec, body);
    rec[body]      = (uint8_t)((crc >> 24U) & 0xFFU);
    rec[body + 1U] = (uint8_t)((crc >> 16U) & 0xFFU);
    rec[body + 2U] = (uint8_t)((crc >> 8U) & 0xFFU);
    rec[body + 3U] = (uint8_t)(crc & 0xFFU);

    status = nvm_store_write(NVM_KEY_SW_FINGERPRINT, rec, (size_t)body + (size_t)FP_CRC_BYTES);
    if (status == UDS_STATUS_OK) {
        (void)memcpy(s_fp_committed, s_fp_latch, (size_t)s_fp_cfg.length);
    } else {
        s_fp_commit_failures++;
    }
    uds_fingerprint_drop();
    return status;
}

uint32_t uds_fingerprint_commit_failures(void)
{
    return s_fp_commit_failures;
}

#if defined(UNIT_TEST)
bool uds_fingerprint_latched(void)
{
    return s_fp_latched;
}
#endif

bool uds_core_did_serves(uint16_t did_id)
{
    return (did_id == (uint16_t)UDS_CORE_DID_ACTIVE_SESSION)
        || (did_id == (uint16_t)UDS_CORE_DID_UDS_VERSION)
        || (s_fp_configured && (did_id == (uint16_t)UDS_CORE_DID_SW_FINGERPRINT));
}

uds_status_t uds_core_did_read(
    const uds_session_ctx_t *session_ctx,
    uint16_t                 did_id,
    uint8_t                 *buf,
    uint16_t                 buf_len,
    uint16_t                *out_len)
{
    uds_session_type_t session = UDS_SESSION_DEFAULT;
    uds_status_t       status;

    if ((session_ctx == NULL) || (buf == NULL) || (out_len == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (!uds_core_did_serves(did_id)) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    if (did_id == (uint16_t)UDS_CORE_DID_SW_FINGERPRINT) {
        /* [EDS#651] The last committed fingerprint; zeros before any. Every
         * session, no SecurityAccess, as F186. */
        if (buf_len < (uint16_t)s_fp_cfg.length) {
            return UDS_STATUS_ERR_BUFFER_OVERFLOW;
        }
        (void)memcpy(buf, s_fp_committed, (size_t)s_fp_cfg.length);
        *out_len = (uint16_t)s_fp_cfg.length;
        return UDS_STATUS_OK;
    }
    if (did_id == (uint16_t)UDS_CORE_DID_UDS_VERSION) {
        /* [EDS#651] major, minor, revision, 0 of the ISO 14229-1 edition the
         * stack implements (2026). It names the edition; it is not a
         * conformance claim. */
        static const uint8_t s_uds_version[4] = { 0x03U, 0x00U, 0x00U, 0x00U };

        if (buf_len < (uint16_t)sizeof(s_uds_version)) {
            return UDS_STATUS_ERR_BUFFER_OVERFLOW;
        }
        (void)memcpy(buf, s_uds_version, sizeof(s_uds_version));
        *out_len = (uint16_t)sizeof(s_uds_version);
        return UDS_STATUS_OK;
    }
    if (buf_len < (uint16_t)1U) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }

    /* 0xF186: the session type, as 0x10 numbers it (0x01 default, 0x02
     * programming, 0x03 extended, 0x04 safety system). */
    status = uds_session_get_active(session_ctx, &session);
    if (status != UDS_STATUS_OK) {
        return status;
    }
    buf[0]   = (uint8_t)session;
    *out_len = (uint16_t)1U;

    return UDS_STATUS_OK;
}
