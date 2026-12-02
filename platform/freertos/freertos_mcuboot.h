// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_mcuboot.h
 *
 * PURPOSE: FreeRTOS binding of the MCUboot image policy (EDS#319).
 *
 *          safeboot_freertos_ecu on nucleo_h743zi is booted by MCUboot,
 *          built from the pinned Zephyr workspace. This binding gives the
 *          FreeRTOS image the two things the Zephyr image gets from
 *          Zephyr's MCUboot support:
 *
 *            - the image policy (platform/uds_mcuboot_image_policy.c, the
 *              same code the Zephyr path registers): 0x37 refuses an image
 *              without a valid MCUboot header and SHA-256 TLV;
 *            - the image trailer: after an accepted download the secondary
 *              slot is marked for a test swap, and at boot the running image
 *              confirms itself. Both writes go through MCUboot's own
 *              boot/bootutil/src/bootutil_public.c, compiled into this image
 *              from the MCUboot checkout, so the trailer layout is MCUboot's
 *              and not a copy of it.
 *
 *          MCUboot checks the RSA-2048 signature and, with
 *          CONFIG_MCUBOOT_DOWNGRADE_PREVENTION, refuses a lower version
 *          before it boots a new image. Neither check runs in this image.
 *
 * BUILD: only with -DEDS_FREERTOS_MCUBOOT=1 and MCUboot's bootutil include
 *        directories (examples/safeboot_freertos_ecu/CMakeLists.txt does
 *        both for nucleo_h743zi).
 *
 * SAFETY  : Security-relevant. ASIL-B candidate.
 *           This module has not undergone formal ASIL assessment.
 *           OEM must validate before vehicle deployment.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef FREERTOS_MCUBOOT_H
#define FREERTOS_MCUBOOT_H

#include "uds_types.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the MCUboot image policy for the download services.
 *
 * Call after uds_generated_init() (which registers the flash ops) and
 * before the UDS poll task starts.
 *
 * @return UDS_STATUS_OK, or the status uds_mcuboot_image_policy_init()
 *         returned.
 */
uds_status_t freertos_mcuboot_policy_init(void);

/**
 * @brief Confirm the running image (MCUboot's boot_set_confirmed()).
 *
 * After a test swap MCUboot boots the new image once; unless the image
 * confirms itself, the next reset reverts to the previous one. Call once
 * the application has initialised far enough to be worth keeping, as
 * safeboot_ecu's main() does with boot_write_img_confirmed().
 * A no-op when the running image is already confirmed.
 *
 * @return UDS_STATUS_OK on success, UDS_STATUS_ERR_PLATFORM if the trailer
 *         could not be read or written.
 */
uds_status_t freertos_mcuboot_confirm(void);

/**
 * @brief Whether the running image is confirmed (slot0 trailer image_ok).
 *
 * @param[out] out_confirmed  true if image_ok is set.
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_NULL_PTR or UDS_STATUS_ERR_PLATFORM.
 */
uds_status_t freertos_mcuboot_is_confirmed(bool *out_confirmed);

#ifdef __cplusplus
}
#endif

#endif /* FREERTOS_MCUBOOT_H */
