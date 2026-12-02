// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_mcuboot_image_policy.c
 *
 * PURPOSE: Zephyr binding of the MCUboot image policy.
 *          The policy itself (header parse, streamed SHA-256, TLV compare)
 *          is platform/uds_mcuboot_image_policy.c since EDS#319, shared with
 *          FreeRTOS. This file supplies the Zephyr half: the trailer is read
 *          through the flash_area API, the swap is armed with
 *          boot_request_upgrade(BOOT_UPGRADE_TEST), and the policy's events
 *          become log lines. See zephyr_mcuboot_image_policy.h for the
 *          #277/#232 scope decision (digest-only; MCUboot itself remains the
 *          sole signature verifier).
 *
 * DIGEST COVERAGE, PROTECTED TLV, STATE MACHINE: see
 *   platform/uds_mcuboot_image_policy.c. Unchanged by the move.
 *
 * SAFETY  : Security-relevant. ASIL-B candidate.
 *           This module has not undergone formal ASIL assessment.
 *           OEM must validate before vehicle deployment.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "zephyr_mcuboot_image_policy.h"
#include "uds_mcuboot_image_policy.h"
#include "uds_types.h"

#include <zephyr/storage/flash_map.h>
#include "eds_partition.h"   /* EDS_PARTITION_ID: FIXED_PARTITION_ID before Zephyr 4.4 [#516] */
#include <zephyr/logging/log.h>

#include <stdint.h>

#include <zephyr/dfu/mcuboot.h>

LOG_MODULE_REGISTER(zephyr_mcuboot_image_policy, LOG_LEVEL_INF);

/* --------------------------------------------------------------------------
 * Constants
 * -------------------------------------------------------------------------- */

#ifndef EDS_PARTITION_ID
#  error "EDS_PARTITION_ID not available — ensure CONFIG_FLASH_MAP=y in prj.conf"
#endif

/** @brief ID of the MCUboot secondary slot (image_1) — same slot the flash
 *         ops table in zephyr_flash_ops.c writes to. */
#define ZEPHYR_IMGPOL_SECONDARY_SLOT  EDS_PARTITION_ID(image_1)

/* --------------------------------------------------------------------------
 * Binding
 * -------------------------------------------------------------------------- */

static uds_status_t s_read_cb(uint32_t offset, uint8_t *buf, uint32_t len)
{
    const struct flash_area *fa = NULL;
    int                      rc;

    rc = flash_area_open(ZEPHYR_IMGPOL_SECONDARY_SLOT, &fa);
    if (rc != 0) {
        LOG_ERR("[DFU] flash_area_open(image_1) failed: %d", rc);
        return UDS_STATUS_ERR_PLATFORM;
    }

    rc = flash_area_read(fa, (off_t)offset, buf, (size_t)len);
    flash_area_close(fa);

    if (rc != 0) {
        LOG_ERR("[DFU] flash_area_read(TLV trailer) failed: %d", rc);
        return UDS_STATUS_ERR_PLATFORM;
    }
    return UDS_STATUS_OK;
}

static uds_status_t s_request_upgrade_cb(void)
{
    int rc = boot_request_upgrade(BOOT_UPGRADE_TEST);

    if (rc != 0) {
        LOG_ERR("[DFU] boot_request_upgrade() failed: %d", rc);
        return UDS_STATUS_ERR_PLATFORM;
    }

    LOG_INF("[DFU] Swap armed (BOOT_UPGRADE_TEST) — new image runs once on "
            "next reset and must confirm itself, or MCUboot reverts it.");
    return UDS_STATUS_OK;
}

static void s_report_cb(uds_mcuboot_policy_event_t event, uint32_t value)
{
    switch (event) {
    case UDS_MCUBOOT_POLICY_EV_HEADER_PARSE:
        LOG_ERR("[DFU] Image header parse failed: %u", (unsigned)value);
        break;
    case UDS_MCUBOOT_POLICY_EV_PROTECTED_TLV:
        LOG_ERR("[DFU] Image carries a protected TLV area (size %u) — this "
                "policy does not support it.", (unsigned)value);
        break;
    case UDS_MCUBOOT_POLICY_EV_SIZE_MISMATCH:
        LOG_ERR("[DFU] Image header/body size inconsistent with declared "
                "transfer size.");
        break;
    case UDS_MCUBOOT_POLICY_EV_NO_DIGEST:
        LOG_ERR("[DFU] finalise_cb reached without a completed digest.");
        break;
    case UDS_MCUBOOT_POLICY_EV_TLV_TOO_LARGE:
        LOG_ERR("[DFU] TLV trailer (%u bytes) exceeds the %u-byte read buffer.",
                (unsigned)value, (unsigned)UDS_MCUBOOT_POLICY_MAX_TLV_AREA_LEN);
        break;
    case UDS_MCUBOOT_POLICY_EV_TLV_MALFORMED:
        LOG_ERR("[DFU] TLV trailer malformed: %u", (unsigned)value);
        break;
    case UDS_MCUBOOT_POLICY_EV_NO_SHA256_TLV:
        LOG_ERR("[DFU] No SHA256 TLV found in trailer.");
        break;
    case UDS_MCUBOOT_POLICY_EV_DIGEST_MISMATCH:
        LOG_ERR("[DFU] SHA-256 digest mismatch — image's own TLV does not "
                "match the streamed digest.");
        break;
    case UDS_MCUBOOT_POLICY_EV_ACCEPTED:
        LOG_INF("[DFU] Image digest verified OK (%u bytes header+body).",
                (unsigned)value);
        break;
    default:
        /* READ_FAILED and COMMIT_FAILED: the binding already logged. */
        break;
    }
}

static const uds_mcuboot_policy_binding_t s_binding = {
    .read_cb            = s_read_cb,
    .request_upgrade_cb = s_request_upgrade_cb,
    .report_cb          = s_report_cb,
};

uds_status_t zephyr_mcuboot_image_policy_init(void)
{
    return uds_mcuboot_image_policy_init(&s_binding);
}
