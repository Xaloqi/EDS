// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/uds_mcuboot_image_policy.c
 *
 * PURPOSE: The MCUboot image policy, RTOS-independent. See the header for
 *          what it checks and what it does not (EDS#319, #277, #232).
 *
 * DIGEST COVERAGE:
 *   MCUboot's own SHA256 TLV covers exactly [0, ih_hdr_size + ih_img_size)
 *   of the image: the header, including any padding imgtool adds to reach
 *   the header size, plus the body. The TLV trailer is not hashed. This
 *   module streams the same range so the two digests are comparable.
 *
 *   [PROTECTED TLV] ih_protect_tlv_size != 0 means the image carries a
 *   protected TLV area that MCUboot folds into its hash ahead of the
 *   trailer. The documented signing steps do not produce one. Rather than
 *   mis-hash such an image, it is refused as REJECT_FORMAT.
 *
 * STATE MACHINE (one transfer at a time):
 *   begin_cb    -> reset context, start streaming
 *   update_cb   -> image_offset < 32: buffer the header; at 32 bytes parse it
 *                  and derive body_end_offset; hash up to body_end_offset
 *   finalise_cb -> read the TLV trailer through the binding, compare
 *   commit_cb   -> binding->request_upgrade_cb()
 *   abort_cb    -> reset context
 *
 * STANDARD: MISRA C:2012 alignment intended. No dynamic allocation.
 * =============================================================================
 */

#include "uds_mcuboot_image_policy.h"
#include "uds_image_policy.h"
#include "uds_sha256.h"
#include "uds_mcuboot_image.h"
#include "uds_types.h"

#include <string.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool               active;          /**< A download is in progress.        */
    bool               header_parsed;   /**< hdr_buf has been decoded.         */
    bool               digest_ready;    /**< body_end_offset reached.          */
    bool               hard_fail;       /**< update_cb already refused once.   */

    uds_sha256_ctx_t   sha_ctx;
    uint8_t            hdr_buf[UDS_MCUBOOT_HEADER_SIZE];
    uint16_t           hdr_buf_fill;

    uint32_t           total_size_bytes; /**< Declared image size (0x34).      */
    uint32_t           body_end_offset;  /**< hdr_size + img_size.             */

    uint8_t            digest[UDS_SHA256_DIGEST_LEN];
} mcuboot_policy_state_t;

static mcuboot_policy_state_t              s_st;
static const uds_mcuboot_policy_binding_t *s_binding = NULL;

static void s_reset(void)
{
    (void)memset(&s_st, 0, sizeof(s_st));
}

static void s_report(uds_mcuboot_policy_event_t event, uint32_t value)
{
    if ((s_binding != NULL) && (s_binding->report_cb != NULL)) {
        s_binding->report_cb(event, value);
    }
}

/**
 * @brief Feed [data, data+len) into the digest, up to body_end_offset.
 * @param[in] chunk_offset  Absolute image offset of data[0].
 */
static void s_hash_within_body(uint32_t chunk_offset, const uint8_t *data, uint32_t len)
{
    uint32_t chunk_end = chunk_offset + len;
    uint32_t hash_end  = (chunk_end < s_st.body_end_offset) ? chunk_end : s_st.body_end_offset;

    if (hash_end > chunk_offset) {
        uds_sha256_update(&s_st.sha_ctx, data, (size_t)(hash_end - chunk_offset));
    }

    /* Finalise exactly once: uds_sha256_final() scrubs the context, so a
     * second call would not reproduce the digest. */
    if (!s_st.digest_ready && (chunk_end >= s_st.body_end_offset)) {
        uds_sha256_final(&s_st.sha_ctx, s_st.digest);
        s_st.digest_ready = true;
    }
}

static uds_status_t s_begin_cb(const uds_image_transfer_info_t *info)
{
    /* Smaller than a header plus a SHA256-only trailer cannot be an MCUboot
     * image. Refused here (NRC 0x70) so the slot is never erased for it. */
    uint32_t min_plausible =
        (uint32_t)UDS_MCUBOOT_HEADER_SIZE +
        (uint32_t)UDS_MCUBOOT_TLV_INFO_SIZE +
        (uint32_t)UDS_MCUBOOT_TLV_HDR_SIZE +
        (uint32_t)UDS_MCUBOOT_HASH_LEN;

    if ((info == NULL) || (info->total_size_bytes < min_plausible)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    s_reset();
    uds_sha256_init(&s_st.sha_ctx);
    s_st.active           = true;
    s_st.total_size_bytes = info->total_size_bytes;

    return UDS_STATUS_OK;
}

static uds_status_t s_update_cb(uint32_t image_offset, const uint8_t *data, uint32_t length)
{
    uint32_t consumed = 0U;

    if (!s_st.active || s_st.hard_fail) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }
    if ((data == NULL) && (length != 0U)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    /* Phase A: still filling the fixed 32-byte header record. */
    if (!s_st.header_parsed) {
        uint32_t need = (uint32_t)UDS_MCUBOOT_HEADER_SIZE - (uint32_t)s_st.hdr_buf_fill;
        uint32_t take = (length < need) ? length : need;

        if (take > 0U) {
            (void)memcpy(&s_st.hdr_buf[s_st.hdr_buf_fill], data, (size_t)take);
            uds_sha256_update(&s_st.sha_ctx, data, (size_t)take);
            s_st.hdr_buf_fill += (uint16_t)take;
            consumed          += take;
        }

        if (s_st.hdr_buf_fill < (uint16_t)UDS_MCUBOOT_HEADER_SIZE) {
            return UDS_STATUS_OK;
        }

        {
            uds_mcuboot_header_t       hdr;
            uds_mcuboot_parse_status_t pstatus =
                uds_mcuboot_parse_header(s_st.hdr_buf, sizeof(s_st.hdr_buf), &hdr);

            if (pstatus != UDS_MCUBOOT_PARSE_OK) {
                s_report(UDS_MCUBOOT_POLICY_EV_HEADER_PARSE, (uint32_t)pstatus);
                s_st.hard_fail = true;
                return UDS_STATUS_ERR_GENERIC;
            }
            if (hdr.protect_tlv_size != 0U) {
                s_report(UDS_MCUBOOT_POLICY_EV_PROTECTED_TLV, (uint32_t)hdr.protect_tlv_size);
                s_st.hard_fail = true;
                return UDS_STATUS_ERR_GENERIC;
            }

            s_st.body_end_offset = hdr.hdr_size + hdr.img_size;
            if ((s_st.body_end_offset < hdr.hdr_size) ||               /* overflow */
                (s_st.body_end_offset >= s_st.total_size_bytes)) {
                /* No room left for any trailer within the declared size. */
                s_report(UDS_MCUBOOT_POLICY_EV_SIZE_MISMATCH, s_st.body_end_offset);
                s_st.hard_fail = true;
                return UDS_STATUS_ERR_GENERIC;
            }

            s_st.header_parsed = true;
        }
    }

    /* Phase B: the rest of this chunk is body or trailer. */
    if (consumed < length) {
        s_hash_within_body(image_offset + consumed, &data[consumed], length - consumed);
    }

    return UDS_STATUS_OK;
}

static uds_status_t s_finalise_cb(const uds_image_evidence_t *evidence,
                                  uds_image_verdict_t        *out_verdict)
{
    uint8_t                    tlv_buf[UDS_MCUBOOT_POLICY_MAX_TLV_AREA_LEN];
    uint32_t                   tlv_area_len;
    uds_status_t               rc;
    uds_mcuboot_tlv_iter_t     it;
    uds_mcuboot_tlv_t          entry;
    uds_mcuboot_parse_status_t pstatus;
    bool                       found_sha256 = false;

    if ((evidence == NULL) || (out_verdict == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    *out_verdict = UDS_IMAGE_REJECT_FORMAT; /* fail-closed default */

    if (!s_st.active || !s_st.header_parsed || !s_st.digest_ready) {
        s_report(UDS_MCUBOOT_POLICY_EV_NO_DIGEST, 0U);
        return UDS_STATUS_OK;
    }

    tlv_area_len = evidence->total_size_bytes - s_st.body_end_offset;
    if (tlv_area_len > (uint32_t)sizeof(tlv_buf)) {
        s_report(UDS_MCUBOOT_POLICY_EV_TLV_TOO_LARGE, tlv_area_len);
        return UDS_STATUS_OK;
    }

    rc = s_binding->read_cb(s_st.body_end_offset, tlv_buf, tlv_area_len);
    if (rc != UDS_STATUS_OK) {
        s_report(UDS_MCUBOOT_POLICY_EV_READ_FAILED, (uint32_t)rc);
        return UDS_STATUS_ERR_PLATFORM;
    }

    pstatus = uds_mcuboot_tlv_iter_begin(&it, tlv_buf, (size_t)tlv_area_len,
                                         UDS_MCUBOOT_TLV_INFO_MAGIC);
    if (pstatus != UDS_MCUBOOT_PARSE_OK) {
        s_report(UDS_MCUBOOT_POLICY_EV_TLV_MALFORMED, (uint32_t)pstatus);
        return UDS_STATUS_OK;
    }

    while (uds_mcuboot_tlv_iter_next(&it, &entry, &pstatus)) {
        if ((entry.type == UDS_MCUBOOT_TLV_SHA256) &&
            (entry.len  == (uint16_t)UDS_MCUBOOT_HASH_LEN)) {
            found_sha256 = true;
            if (memcmp(&tlv_buf[entry.value_offset], s_st.digest,
                       (size_t)UDS_MCUBOOT_HASH_LEN) == 0) {
                *out_verdict = UDS_IMAGE_ACCEPT;
            } else {
                s_report(UDS_MCUBOOT_POLICY_EV_DIGEST_MISMATCH, 0U);
                *out_verdict = UDS_IMAGE_REJECT_DIGEST;
            }
            break;
        }
    }

    if (pstatus != UDS_MCUBOOT_PARSE_OK) {
        s_report(UDS_MCUBOOT_POLICY_EV_TLV_MALFORMED, (uint32_t)pstatus);
        *out_verdict = UDS_IMAGE_REJECT_FORMAT;
    } else if (!found_sha256) {
        s_report(UDS_MCUBOOT_POLICY_EV_NO_SHA256_TLV, 0U);
        *out_verdict = UDS_IMAGE_REJECT_FORMAT;
    } else if (*out_verdict == UDS_IMAGE_ACCEPT) {
        s_report(UDS_MCUBOOT_POLICY_EV_ACCEPTED, s_st.body_end_offset);
    } else {
        /* Digest mismatch, already reported. */
    }

    return UDS_STATUS_OK;
}

static uds_status_t s_commit_cb(void)
{
    uds_status_t rc = s_binding->request_upgrade_cb();

    if (rc != UDS_STATUS_OK) {
        s_report(UDS_MCUBOOT_POLICY_EV_COMMIT_FAILED, (uint32_t)rc);
        return UDS_STATUS_ERR_PLATFORM;
    }

    s_reset();
    return UDS_STATUS_OK;
}

static void s_abort_cb(void)
{
    s_reset();
}

static const uds_image_policy_t s_policy = {
    .begin_cb     = s_begin_cb,
    .update_cb    = s_update_cb,
    .finalise_cb  = s_finalise_cb,
    .commit_cb    = s_commit_cb,
    .abort_cb     = s_abort_cb,
    .policy_flags = 0U,   /* MCUboot checks the signature, not this layer. */
};

uds_status_t uds_mcuboot_image_policy_init(const uds_mcuboot_policy_binding_t *binding)
{
    if (binding == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if ((binding->read_cb == NULL) || (binding->request_upgrade_cb == NULL)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    s_binding = binding;
    s_reset();
    return uds_image_policy_register(&s_policy);
}
