// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_flash_ops.c
 *
 * PURPOSE: FreeRTOS / STM32H743ZI flash ops for UDS download services.
 *
 *          Implements uds_flash_ops_t (erase / write / verify) backed by the
 *          STM32H743ZI dual-bank internal flash via STM32 HAL.
 *
 *          Flash driver design is derived from the STM32H743ZI flash driver
 *          contributed by chenyurong22 (Siemens) in GitHub issue #28:
 *            - Dual-bank layout: Bank 1 (running app) / Bank 2 (OTA staging)
 *            - Cmp_Flash read-before-write optimisation
 *            - 32-byte aligned FLASHWORD programming (H743 requirement)
 *            - Sector-granular erase (128 KB per sector)
 *          Original driver adapted to the uds_flash_ops_t interface and
 *          MISRA C:2012 constraints.
 *
 * BACKENDS:
 *   STM32H7xx defined  → STM32H743 HAL (production hardware)
 *   Otherwise          → RAM stub (CI / QEMU, no flash hardware)
 *
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "freertos_flash_ops.h"
#include "uds_flash_ops.h"
#include "uds_security_algo.h" /* EDS_BUILD_IS_PRODUCTION, SEC-BUILD-MODE-01 */
#include "uds_transfer_ctx.h"
#include "uds_types.h"
#if defined(EDS_FREERTOS_MCUBOOT) && (EDS_FREERTOS_MCUBOOT == 1)
#include "uds_mcuboot_image.h" /* [EDS#319] swap-move capacity */
#endif

#include <string.h>
#include <stdint.h>
#include <stdbool.h>

/* =============================================================================
 * STM32H743ZI HAL backend
 * ============================================================================= */

#if defined(STM32H7xx) || defined(STM32H743xx)

#include "stm32h7xx_hal.h"

/* --------------------------------------------------------------------------
 * Internal helpers — STM32H743 sector lookup
 *
 * STM32H743ZI: each bank has 8 sectors of 128 KB.
 * FLASH_SECTOR_0 through FLASH_SECTOR_7 are the same enum values for
 * both banks; the bank is selected via EraseInitStruct.Banks.
 * -------------------------------------------------------------------------- */

static uint32_t h7_get_sector(uint32_t addr)
{
    uint32_t bank_offset;
    uint32_t sector;

    /* Normalise to within-bank offset. */
    if (addr >= (uint32_t)0x08100000UL) {
        bank_offset = addr - (uint32_t)0x08100000UL;
    } else {
        bank_offset = addr - (uint32_t)0x08000000UL;
    }

    sector = bank_offset / FREERTOS_FLASH_SECTOR_SIZE;
    if (sector > (uint32_t)7U) {
        sector = (uint32_t)7U;
    }
    return sector;
}

/* --------------------------------------------------------------------------
 * erase_cb: erase all sectors in [address, address + size_bytes)
 * -------------------------------------------------------------------------- */

static uds_status_t h7_flash_erase(uint32_t address, uint32_t size_bytes)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t               sector_err = 0U;
    uint32_t               first_sector;
    uint32_t               num_sectors;
    HAL_StatusTypeDef      hal_rc;

    if ((address < FREERTOS_FLASH_OTA_BASE) ||
        ((address + size_bytes) > (FREERTOS_FLASH_OTA_BASE + FREERTOS_FLASH_OTA_SIZE))) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    first_sector = h7_get_sector(address);
    num_sectors  = (size_bytes + FREERTOS_FLASH_SECTOR_SIZE - (uint32_t)1U)
                   / FREERTOS_FLASH_SECTOR_SIZE;

    (void)memset(&erase, 0, sizeof(erase));
    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.Banks        = FLASH_BANK_2;
    erase.Sector       = first_sector;
    erase.NbSectors    = num_sectors;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    HAL_FLASH_Unlock();

    hal_rc = HAL_FLASHEx_Erase(&erase, &sector_err);

    HAL_FLASH_Lock();

    return (hal_rc == HAL_OK) ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}

/* --------------------------------------------------------------------------
 * write_cb: write data to flash at address (32-byte aligned writes)
 * -------------------------------------------------------------------------- */

static uds_status_t h7_flash_write(uint32_t       address,
                                    const uint8_t *data,
                                    uint32_t       length)
{
    uint32_t          offset;
    uint32_t          remaining;
    uint32_t          chunk;
    uint64_t          word[4];      /* 256-bit FLASHWORD = 32 bytes */
    HAL_StatusTypeDef hal_rc;

    if (data == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if ((address < FREERTOS_FLASH_OTA_BASE) ||
        ((address + length) > (FREERTOS_FLASH_OTA_BASE + FREERTOS_FLASH_OTA_SIZE))) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    HAL_FLASH_Unlock();

    offset    = (uint32_t)0U;
    remaining = length;

    while (remaining > (uint32_t)0U) {
        chunk = (remaining >= (uint32_t)32U) ? (uint32_t)32U : remaining;

        (void)memset(word, 0xFF, sizeof(word));
        (void)memcpy(word, &data[offset], (size_t)chunk);

        hal_rc = HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD,
                                   (uint32_t)(address + offset),
                                   (uint64_t)((uint32_t)word));
        if (hal_rc != HAL_OK) {
            HAL_FLASH_Lock();
            return UDS_STATUS_ERR_PLATFORM;
        }

        offset    += (uint32_t)32U;
        remaining  = (remaining >= (uint32_t)32U) ? (remaining - (uint32_t)32U) : (uint32_t)0U;
    }

    HAL_FLASH_Lock();
    return UDS_STATUS_OK;
}

/* --------------------------------------------------------------------------
 * verify_cb: read back and CRC-check the written image
 * -------------------------------------------------------------------------- */

static uds_status_t h7_flash_verify(uint32_t address,
                                     uint32_t size_bytes,
                                     uint32_t expected_crc)
{
    uint8_t  buf[128U];
    uint32_t crc       = (uint32_t)0xFFFFFFFFUL;
    uint32_t remaining = size_bytes;
    uint32_t offset    = (uint32_t)0U;
    uint32_t chunk;

    while (remaining > (uint32_t)0U) {
        chunk = (remaining < (uint32_t)sizeof(buf)) ? remaining
                                                     : (uint32_t)sizeof(buf);

        (void)memcpy(buf, (const void *)(address + offset), (size_t)chunk);

        crc = uds_transfer_crc32_update(crc, buf, chunk);

        offset    += chunk;
        remaining -= chunk;
    }

    crc = uds_transfer_crc32_finalise(crc);

    return (crc == expected_crc) ? UDS_STATUS_OK : UDS_STATUS_ERR_GENERIC;
}

/* --------------------------------------------------------------------------
 * [EDS#319] Raw primitives for the MCUboot binding. Range checks are the
 * caller's (freertos_flash_read/_program/_erase below).
 * -------------------------------------------------------------------------- */

static uds_status_t s_hw_read(uint32_t address, uint8_t *buf, uint32_t length)
{
    (void)memcpy(buf, (const void *)address, (size_t)length);
    return UDS_STATUS_OK;
}

static uds_status_t s_hw_program(uint32_t address, const uint8_t *data, uint32_t length)
{
    uint32_t          offset;
    uint64_t          word[4];      /* 256-bit FLASHWORD = 32 bytes */
    HAL_StatusTypeDef hal_rc = HAL_OK;

    HAL_FLASH_Unlock();
    for (offset = 0U; (offset < length) && (hal_rc == HAL_OK);
         offset += FREERTOS_FLASH_WRITE_SIZE) {
        (void)memcpy(word, &data[offset], (size_t)FREERTOS_FLASH_WRITE_SIZE);
        hal_rc = HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD,
                                   (uint32_t)(address + offset),
                                   (uint64_t)((uint32_t)word));
    }
    HAL_FLASH_Lock();
    return (hal_rc == HAL_OK) ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}

static uds_status_t s_hw_erase(uint32_t address, uint32_t size_bytes)
{
    return h7_flash_erase(address, size_bytes);
}

/* =============================================================================
 * RAM stub backend — CI / QEMU (no STM32H7xx defined)
 * ============================================================================= */

#else /* !STM32H7xx */

/*
 * RAM-backed stub for CI compile/link testing.
 * Matches the flash layout constants but uses a static buffer.
 * Not suitable for production — flash writes are not persistent.
 */

/* =============================================================================
 * [EDS#215] Compile-time production guard for the RAM stub backend
 *
 * This RAM stub is a legitimate CI/QEMU fallback (no persistent flash
 * hardware to target), but nothing previously stopped it from being
 * silently linked into a real production build for a FreeRTOS MCU other
 * than STM32H7xx (or an STM32H7xx build that forgot to define the guard
 * macro) — no compile or link error, no warning, just a flash driver that
 * discards every write on reset.
 *
 * Mirrors the existing SEC-KEY-GATE-01 pattern (core/uds_security_algo.c):
 * when EDS_BUILD_IS_PRODUCTION (core/uds_security_algo.h,
 * SEC-BUILD-MODE-01) is true, this stub becomes a hard compile failure
 * instead of silently linking, forcing the integrator to either wire a
 * real flash backend for their MCU or explicitly keep the build
 * non-production (EDS_BUILD_IS_PRODUCTION=0 / the FreeRTOS
 * CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=1 dev default) while still on the
 * stub. `!defined(UNIT_TEST)` carries the same host-test exemption as
 * SEC-KEY-GATE-01 — the host unit-test build has no flash hardware target
 * at all and legitimately always uses this stub, including runs that
 * force EDS_BUILD_IS_PRODUCTION=1 to exercise some other gate's
 * production behaviour.
 *
 * TRACEABILITY: EDS#215, mirrors SEC-KEY-GATE-01 / CRIT-4.
 * ============================================================================= */
#if EDS_BUILD_IS_PRODUCTION && !defined(UNIT_TEST)
#error "[EDS#215] Production build declared (EDS_BUILD_IS_PRODUCTION=1) but " \
       "freertos_flash_ops.c is compiling its RAM-backed stub flash backend " \
       "(neither STM32H7xx nor STM32H743xx is defined). This stub discards " \
       "every flash write on reset and must never ship in production. Wire a " \
       "real flash backend for your MCU (see the STM32H743 HAL backend above " \
       "for the expected uds_flash_ops_t shape), or keep this build " \
       "explicitly non-production if it is CI/QEMU-only."
#endif

#define STUB_FLASH_SIZE  (FREERTOS_FLASH_OTA_SIZE)

static uint8_t s_stub_flash[STUB_FLASH_SIZE];
static bool    s_stub_erased = false;

static uds_status_t h7_flash_erase(uint32_t address, uint32_t size_bytes)
{
    uint32_t off;
    uint32_t end;

    if (address < FREERTOS_FLASH_OTA_BASE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    off = address - FREERTOS_FLASH_OTA_BASE;
    end = off + size_bytes;
    if (end > STUB_FLASH_SIZE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    (void)memset(&s_stub_flash[off], 0xFF, (size_t)size_bytes);
    s_stub_erased = true;
    return UDS_STATUS_OK;
}

static uds_status_t h7_flash_write(uint32_t       address,
                                    const uint8_t *data,
                                    uint32_t       length)
{
    uint32_t off;
    uint32_t end;

    if (data == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (address < FREERTOS_FLASH_OTA_BASE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    off = address - FREERTOS_FLASH_OTA_BASE;
    end = off + length;
    if (end > STUB_FLASH_SIZE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    (void)memcpy(&s_stub_flash[off], data, (size_t)length);
    return UDS_STATUS_OK;
}

static uds_status_t h7_flash_verify(uint32_t address,
                                     uint32_t size_bytes,
                                     uint32_t expected_crc)
{
    uint8_t  buf[128U];
    uint32_t crc       = (uint32_t)0xFFFFFFFFUL;
    uint32_t off;
    uint32_t remaining = size_bytes;
    uint32_t offset    = (uint32_t)0U;
    uint32_t chunk;

    if (address < FREERTOS_FLASH_OTA_BASE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    off = address - FREERTOS_FLASH_OTA_BASE;
    if ((off + size_bytes) > STUB_FLASH_SIZE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    while (remaining > (uint32_t)0U) {
        chunk = (remaining < (uint32_t)sizeof(buf)) ? remaining
                                                     : (uint32_t)sizeof(buf);
        (void)memcpy(buf, &s_stub_flash[off + offset], (size_t)chunk);
        crc       = uds_transfer_crc32_update(crc, buf, chunk);
        offset   += chunk;
        remaining -= chunk;
    }

    crc = uds_transfer_crc32_finalise(crc);

    return (crc == expected_crc) ? UDS_STATUS_OK : UDS_STATUS_ERR_GENERIC;
}

/* [EDS#319] The last sector of slot0 holds MCUboot's trailer, which the
 * MCUboot binding writes to confirm the running image. */
#define STUB_SLOT0_TAIL_BASE  (FREERTOS_FLASH_SLOT0_BASE + FREERTOS_FLASH_SLOT_SIZE \
                               - FREERTOS_FLASH_SECTOR_SIZE)

#if defined(EDS_FREERTOS_MCUBOOT) && (EDS_FREERTOS_MCUBOOT == 1)
static uint8_t s_stub_slot0_tail[FREERTOS_FLASH_SECTOR_SIZE];
static bool    s_stub_slot0_tail_init = false;
#endif

static uint8_t *s_stub_ptr(uint32_t address, uint32_t length)
{
    uint8_t *p = NULL;

    if ((address >= FREERTOS_FLASH_OTA_BASE) &&
        (length <= STUB_FLASH_SIZE) &&
        ((address - FREERTOS_FLASH_OTA_BASE) <= (STUB_FLASH_SIZE - length))) {
        p = &s_stub_flash[address - FREERTOS_FLASH_OTA_BASE];
    }
#if defined(EDS_FREERTOS_MCUBOOT) && (EDS_FREERTOS_MCUBOOT == 1)
    else if ((address >= STUB_SLOT0_TAIL_BASE) &&
             (length <= FREERTOS_FLASH_SECTOR_SIZE) &&
             ((address - STUB_SLOT0_TAIL_BASE) <= (FREERTOS_FLASH_SECTOR_SIZE - length))) {
        if (!s_stub_slot0_tail_init) {
            /* Erased flash reads 0xFF: an unset trailer, as on a fresh board. */
            (void)memset(s_stub_slot0_tail, 0xFF, sizeof(s_stub_slot0_tail));
            s_stub_slot0_tail_init = true;
        }
        p = &s_stub_slot0_tail[address - STUB_SLOT0_TAIL_BASE];
    }
#endif
    else {
        /* Not backed by the stub. */
    }
    return p;
}

static uds_status_t s_hw_read(uint32_t address, uint8_t *buf, uint32_t length)
{
    const uint8_t *p = s_stub_ptr(address, length);

    if (p == NULL) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    (void)memcpy(buf, p, (size_t)length);
    return UDS_STATUS_OK;
}

static uds_status_t s_hw_program(uint32_t address, const uint8_t *data, uint32_t length)
{
    uint8_t *p = s_stub_ptr(address, length);
    uint32_t i;

    if (p == NULL) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    /* Like NOR flash: programming only clears bits. */
    for (i = 0U; i < length; i++) {
        p[i] &= data[i];
    }
    return UDS_STATUS_OK;
}

static uds_status_t s_hw_erase(uint32_t address, uint32_t size_bytes)
{
    return h7_flash_erase(address, size_bytes);
}

#endif /* STM32H7xx */

/* =============================================================================
 * [EDS#319] Raw access for the MCUboot binding — range checks
 * ============================================================================= */

static bool s_within(uint32_t address, uint32_t length, uint32_t base, uint32_t size)
{
    return (address >= base) && (length <= size) && ((address - base) <= (size - length));
}

uds_status_t freertos_flash_read(uint32_t address, uint8_t *buf, uint32_t length)
{
    if (buf == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (!s_within(address, length, FREERTOS_FLASH_SLOT0_BASE, FREERTOS_FLASH_SLOT_SIZE) &&
        !s_within(address, length, FREERTOS_FLASH_OTA_BASE, FREERTOS_FLASH_OTA_SIZE)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return s_hw_read(address, buf, length);
}

uds_status_t freertos_flash_program(uint32_t address, const uint8_t *data, uint32_t length)
{
    const uint32_t slot0_tail = FREERTOS_FLASH_SLOT0_BASE + FREERTOS_FLASH_SLOT_SIZE
                                - FREERTOS_FLASH_SECTOR_SIZE;

    if (data == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (((address % FREERTOS_FLASH_WRITE_SIZE) != 0U) ||
        ((length % FREERTOS_FLASH_WRITE_SIZE) != 0U)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if (!s_within(address, length, slot0_tail, FREERTOS_FLASH_SECTOR_SIZE) &&
        !s_within(address, length, FREERTOS_FLASH_OTA_BASE, FREERTOS_FLASH_OTA_SIZE)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return s_hw_program(address, data, length);
}

uds_status_t freertos_flash_erase(uint32_t address, uint32_t size_bytes)
{
    if (!s_within(address, size_bytes, FREERTOS_FLASH_OTA_BASE, FREERTOS_FLASH_OTA_SIZE)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return s_hw_erase(address, size_bytes);
}

/* =============================================================================
 * Flash ops table + public init
 * ============================================================================= */

static uds_flash_region_t s_ota_region = {
    .base_address = FREERTOS_FLASH_OTA_BASE,
    .size_bytes   = FREERTOS_FLASH_OTA_SIZE,
    .writable     = true,
    .readable     = true,
};

static uds_flash_ops_t s_freertos_flash_ops = {
    .erase_cb         = h7_flash_erase,
    .write_cb         = h7_flash_write,
    .verify_cb        = h7_flash_verify,
    .memory_map       = &s_ota_region,
    .region_count     = (uint8_t)1U,
    .max_block_length = (uint16_t)256U,
};

uds_status_t freertos_flash_ops_init(void)
{
#if defined(EDS_FREERTOS_MCUBOOT) && (EDS_FREERTOS_MCUBOOT == 1)
    /* [EDS#319, as #436 on Zephyr] MCUboot's swap-using-move needs one free
     * sector to move through plus its trailer, so the largest image it can
     * install is smaller than the slot. 0x34 refuses (NRC 0x31) anything
     * larger, instead of accepting an image MCUboot will not swap in. */
    s_ota_region.size_bytes = uds_mcuboot_swap_move_capacity(
        FREERTOS_FLASH_SLOT_SIZE, FREERTOS_FLASH_OTA_SIZE, FREERTOS_FLASH_SECTOR_SIZE,
        uds_mcuboot_swap_move_trailer_size(FREERTOS_FLASH_WRITE_SIZE,
                                           UDS_MCUBOOT_DEFAULT_MAX_IMG_SECTORS));
    if (s_ota_region.size_bytes == 0U) {
        return UDS_STATUS_ERR_PLATFORM;
    }
#endif
    return uds_flash_ops_register(&s_freertos_flash_ops);
}
