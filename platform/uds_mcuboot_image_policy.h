// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/uds_mcuboot_image_policy.h
 *
 * PURPOSE: The MCUboot image policy, RTOS-independent (EDS#319).
 *
 *          One uds_image_policy_t (uds_image_policy.h) for every platform
 *          whose bootloader is MCUboot. It checks the image header and the
 *          image's own SHA-256 TLV during 0x36/0x37 and, on success, asks
 *          the platform to arm MCUboot's swap. Two platform bindings use it:
 *
 *            platform/zephyr/zephyr_mcuboot_image_policy.c   flash_area API,
 *                                                            boot_request_upgrade()
 *            platform/freertos/freertos_mcuboot.c            STM32H7 flash,
 *                                                            MCUboot's bootutil_public.c
 *
 *          Until EDS#319 the state machine lived in the Zephyr file only.
 *          It moved here unchanged, so both platforms check the same things
 *          in the same order.
 *
 * WHAT IT CHECKS (and what it does not):
 *   begin_cb    the declared size can hold a header and a SHA-256 TLV.
 *   update_cb   the first 32 bytes parse as an MCUboot header
 *               (uds_mcuboot_parse_header()), the image declares no
 *               protected TLV area, header + body fit inside the declared
 *               size; streams SHA-256 over [0, hdr_size + img_size).
 *   finalise_cb reads the TLV trailer back through the binding, finds the
 *               SHA256 TLV and compares it with the streamed digest.
 *   commit_cb   the binding arms MCUboot's swap (test swap: the new image
 *               must confirm itself after it boots, or MCUboot reverts it).
 *
 *   The digest check is an integrity check: an image built by anyone, with
 *   a self-consistent header and TLV, passes it. The signature and the
 *   version (anti-rollback) are checked by MCUboot before it boots the
 *   image, under the key compiled into MCUboot. This policy does not verify
 *   the signature a second time; it refuses a header-less, truncated or
 *   corrupted image at 0x37 instead of leaving MCUboot to discover it on
 *   the next reset.
 *
 * DESIGN CONSTRAINTS: no dynamic allocation; update_cb is O(length) (it runs
 *   inside P2). One transfer at a time (REQ-DL-SEQ at the service layer).
 *   No logging: a binding that wants a log line passes report_cb.
 *
 * SAFETY  : Security-relevant. ASIL-B candidate.
 *           This module has not undergone formal ASIL assessment.
 *           OEM must validate before vehicle deployment.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef UDS_MCUBOOT_IMAGE_POLICY_H
#define UDS_MCUBOOT_IMAGE_POLICY_H

#include "uds_types.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Largest TLV trailer the policy reads into RAM at 0x37.
 *
 * The reference signing step (imgtool, RSA-2048) produces a 4-byte
 * tlv_info, a SHA256 TLV (4 + 32) and an RSA-2048-PSS signature TLV
 * (4 + 256): 300 bytes. A larger trailer is refused as REJECT_FORMAT, never
 * truncated.
 */
#define UDS_MCUBOOT_POLICY_MAX_TLV_AREA_LEN  (512U)

/** @brief Why the policy refused, passed to report_cb. */
typedef enum uds_mcuboot_policy_event {
    UDS_MCUBOOT_POLICY_EV_HEADER_PARSE   = 1, /**< value: uds_mcuboot_parse_status_t */
    UDS_MCUBOOT_POLICY_EV_PROTECTED_TLV  = 2, /**< value: ih_protect_tlv_size        */
    UDS_MCUBOOT_POLICY_EV_SIZE_MISMATCH  = 3, /**< value: hdr_size + img_size         */
    UDS_MCUBOOT_POLICY_EV_NO_DIGEST      = 4, /**< finalise before the body ended    */
    UDS_MCUBOOT_POLICY_EV_TLV_TOO_LARGE  = 5, /**< value: trailer length             */
    UDS_MCUBOOT_POLICY_EV_READ_FAILED    = 6, /**< value: binding status             */
    UDS_MCUBOOT_POLICY_EV_TLV_MALFORMED  = 7, /**< value: uds_mcuboot_parse_status_t */
    UDS_MCUBOOT_POLICY_EV_NO_SHA256_TLV  = 8,
    UDS_MCUBOOT_POLICY_EV_DIGEST_MISMATCH = 9,
    UDS_MCUBOOT_POLICY_EV_ACCEPTED       = 10, /**< value: hdr_size + img_size        */
    UDS_MCUBOOT_POLICY_EV_COMMIT_FAILED  = 11  /**< value: binding status             */
} uds_mcuboot_policy_event_t;

/**
 * @brief What a platform supplies: trailer read-back and the swap request.
 */
typedef struct uds_mcuboot_policy_binding {
    /**
     * @brief Read len bytes of the secondary slot, starting at offset bytes
     *        from the slot's start (the image is written at offset 0).
     * Mandatory.
     */
    uds_status_t (*read_cb)(uint32_t offset, uint8_t *buf, uint32_t len);

    /**
     * @brief Arm MCUboot's test swap of the secondary slot.
     * Mandatory. Called once, after an ACCEPT verdict.
     */
    uds_status_t (*request_upgrade_cb)(void);

    /**
     * @brief Optional log hook (NULL = silent).
     * @param event  What happened.
     * @param value  The number named in uds_mcuboot_policy_event_t, else 0.
     */
    void (*report_cb)(uds_mcuboot_policy_event_t event, uint32_t value);
} uds_mcuboot_policy_binding_t;

/**
 * @brief Register the MCUboot image policy with the download services.
 *
 * @param[in] binding  Statically allocated; kept by pointer.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR      if binding is NULL.
 * @return UDS_STATUS_ERR_INVALID_PARAM if read_cb or request_upgrade_cb is
 *         NULL; no policy is registered then.
 */
uds_status_t uds_mcuboot_image_policy_init(const uds_mcuboot_policy_binding_t *binding);

#ifdef __cplusplus
}
#endif

#endif /* UDS_MCUBOOT_IMAGE_POLICY_H */
