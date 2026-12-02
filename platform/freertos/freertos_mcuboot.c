// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_mcuboot.c
 *
 * PURPOSE: FreeRTOS binding of the MCUboot image policy, and the flash-area
 *          backend MCUboot's bootutil_public.c needs. See the header.
 *
 * FLASH AREAS (sysflash/sysflash.h, freertos_flash_ops.h):
 *   FREERTOS_MCUBOOT_AREA_SLOT0  FREERTOS_FLASH_SLOT0_BASE, FREERTOS_FLASH_SLOT_SIZE
 *   FREERTOS_MCUBOOT_AREA_SLOT1  FREERTOS_FLASH_OTA_BASE,   FREERTOS_FLASH_SLOT_SIZE
 *
 *   Writes are limited by freertos_flash_ops.c: slot1 anywhere, slot0 only
 *   in its last sector, where MCUboot keeps the trailer. Erase: slot1 only.
 *
 * STANDARD: MISRA C:2012 alignment intended. No dynamic allocation.
 * =============================================================================
 */

#include "freertos_mcuboot.h"
#include "freertos_flash_ops.h"
#include "uds_mcuboot_image_policy.h"
#include "uds_types.h"

#include <stdint.h>
#include <stdbool.h>

/* MCUboot (Apache-2.0), from the MCUboot checkout. */
#include "sysflash/sysflash.h"
#include "flash_map_backend/flash_map_backend.h"
#include "bootutil/bootutil_public.h"

/* =============================================================================
 * Flash-area backend for bootutil_public.c
 * ============================================================================= */

static const struct flash_area s_areas[2] = {
    { .fa_id = (uint8_t)FREERTOS_MCUBOOT_AREA_SLOT0,
      .fa_off = FREERTOS_FLASH_SLOT0_BASE, .fa_size = FREERTOS_FLASH_SLOT_SIZE },
    { .fa_id = (uint8_t)FREERTOS_MCUBOOT_AREA_SLOT1,
      .fa_off = FREERTOS_FLASH_OTA_BASE,   .fa_size = FREERTOS_FLASH_SLOT_SIZE },
};

static bool s_in_area(const struct flash_area *fa, uint32_t off, uint32_t len)
{
    return (fa != NULL) && (len <= fa->fa_size) && (off <= (fa->fa_size - len));
}

int flash_area_open(uint8_t id, const struct flash_area **area_outp)
{
    uint32_t i;

    if (area_outp == NULL) {
        return -1;
    }
    for (i = 0U; i < (uint32_t)(sizeof(s_areas) / sizeof(s_areas[0])); i++) {
        if (s_areas[i].fa_id == id) {
            *area_outp = &s_areas[i];
            return 0;
        }
    }
    return -1;
}

void flash_area_close(const struct flash_area *fa)
{
    (void)fa;
}

int flash_area_read(const struct flash_area *fa, uint32_t off, void *dst, uint32_t len)
{
    if (!s_in_area(fa, off, len)) {
        return -1;
    }
    return (freertos_flash_read(fa->fa_off + off, (uint8_t *)dst, len) == UDS_STATUS_OK) ? 0 : -1;
}

int flash_area_write(const struct flash_area *fa, uint32_t off, const void *src, uint32_t len)
{
    if (!s_in_area(fa, off, len)) {
        return -1;
    }
    return (freertos_flash_program(fa->fa_off + off, (const uint8_t *)src, len) == UDS_STATUS_OK)
           ? 0 : -1;
}

int flash_area_erase(const struct flash_area *fa, uint32_t off, uint32_t len)
{
    if (!s_in_area(fa, off, len)) {
        return -1;
    }
    return (freertos_flash_erase(fa->fa_off + off, len) == UDS_STATUS_OK) ? 0 : -1;
}

uint32_t flash_area_align(const struct flash_area *fa)
{
    (void)fa;
    return FREERTOS_FLASH_WRITE_SIZE;
}

uint8_t flash_area_erased_val(const struct flash_area *fa)
{
    (void)fa;
    return 0xFFU;
}

/* =============================================================================
 * Image policy binding
 * ============================================================================= */

static uds_status_t s_read_cb(uint32_t offset, uint8_t *buf, uint32_t len)
{
    if ((len > FREERTOS_FLASH_SLOT_SIZE) || (offset > (FREERTOS_FLASH_SLOT_SIZE - len))) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return freertos_flash_read(FREERTOS_FLASH_OTA_BASE + offset, buf, len);
}

static uds_status_t s_request_upgrade_cb(void)
{
    /* permanent = 0: a test swap. The new image runs once and must call
     * freertos_mcuboot_confirm(), or MCUboot reverts it on the next reset. */
    return (boot_set_pending(0) == 0) ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}

static const uds_mcuboot_policy_binding_t s_binding = {
    .read_cb            = s_read_cb,
    .request_upgrade_cb = s_request_upgrade_cb,
    .report_cb          = NULL,   /* the board has no log backend */
};

uds_status_t freertos_mcuboot_policy_init(void)
{
    return uds_mcuboot_image_policy_init(&s_binding);
}

uds_status_t freertos_mcuboot_confirm(void)
{
    return (boot_set_confirmed() == 0) ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}

uds_status_t freertos_mcuboot_is_confirmed(bool *out_confirmed)
{
    const struct flash_area *fa = NULL;
    uint8_t                  image_ok = 0U;
    int                      rc;

    if (out_confirmed == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (flash_area_open((uint8_t)FREERTOS_MCUBOOT_AREA_SLOT0, &fa) != 0) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    rc = boot_read_image_ok(fa, &image_ok);
    flash_area_close(fa);
    if (rc != 0) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    *out_confirmed = (image_ok == (uint8_t)BOOT_FLAG_SET);
    return UDS_STATUS_OK;
}
