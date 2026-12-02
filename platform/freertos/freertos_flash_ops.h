// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_flash_ops.h
 *
 * PURPOSE: STM32H743ZI dual-bank flash ops for UDS download services.
 *
 *          FreeRTOS counterpart of platform/zephyr/zephyr_flash_ops.h.
 *          Provides freertos_flash_ops_init() which registers the
 *          uds_flash_ops_t table so that services 0x34 / 0x36 / 0x37
 *          can accept firmware download requests.
 *
 * TARGET HARDWARE:
 *   STM32H743ZI — 2 MB dual-bank internal flash.
 *
 *   Flash layout (examples/safeboot_freertos_ecu/boards/nucleo_h743zi/
 *   mcuboot.overlay is the source; linker.ld repeats it):
 *     MCUboot 0x08000000 – 0x0801FFFF  128 KB  bootloader
 *     slot0   0x08020000 – 0x080FFFFF  896 KB  running application (image-0)
 *     slot1   0x08100000 – 0x081DFFFF  896 KB  OTA staging area (image-1)
 *     NVM     0x081E0000 – 0x081FFFFF  128 KB  last sector (reserved)
 *
 *   The OTA staging area (slot1) is the writable region accepted by the UDS
 *   download services. The running application in slot0 is never written
 *   by the download services; in an MCUboot build (EDS_FREERTOS_MCUBOOT)
 *   the binding writes slot0's MCUboot trailer to confirm the running image,
 *   and nothing else in slot0 (EDS#319).
 *
 * BACKEND SELECTION (compile-time):
 *   Defined STM32H7xx  → HAL_FLASH_* (real hardware, CubeIDE / Makefile)
 *   Otherwise          → RAM stub     (CI / QEMU — no flash hardware)
 *
 *   To enable the HAL backend in your project:
 *     #define STM32H7xx                 (or STM32H743xx)
 *     #include "stm32h7xx_hal.h"
 *   and add stm32h7xx_hal_flash.c + stm32h7xx_hal_flash_ex.c to your build.
 *
 * USAGE:
 *   Call freertos_flash_ops_init() from main() before uds_generated_init().
 *   The generated uds_init.c calls this automatically at Step 5.7 when
 *   safeboot.platform: freertos is set in diagnostics_config.yaml.
 *
 * SAFETY:
 *   REQ-FLASH-001: Register before any 0x34 request is accepted.
 *   REQ-FLASH-002: Address range validated to OTA staging area only.
 *   REQ-FLASH-003: CRC-32 verified by verify_cb after transfer exit.
 *
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef FREERTOS_FLASH_OPS_H
#define FREERTOS_FLASH_OPS_H

#include "uds_types.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * STM32H743ZI flash layout constants
 *
 * These match the linker script (boards/nucleo_h743zi/linker.ld).
 * Adjust if your board uses a different partition scheme.
 * -------------------------------------------------------------------------- */

/** Base address of Bank 2 (OTA staging area start). */
#define FREERTOS_FLASH_OTA_BASE    ((uint32_t)0x08100000UL)

/** Size of OTA staging area: Bank 2 minus the NVM sector (896 KB). */
#define FREERTOS_FLASH_OTA_SIZE    ((uint32_t)(896U * 1024U))

/** Sector size on STM32H743ZI: 128 KB per sector. */
#define FREERTOS_FLASH_SECTOR_SIZE ((uint32_t)(128U * 1024U))

/** [EDS#319] MCUboot primary slot (image-0): the running image. */
#define FREERTOS_FLASH_SLOT0_BASE  ((uint32_t)0x08020000UL)

/** [EDS#319] Both MCUboot slots are the size of the OTA staging area. */
#define FREERTOS_FLASH_SLOT_SIZE   FREERTOS_FLASH_OTA_SIZE

/** [EDS#319] STM32H7 programs one 256-bit flash word at a time. */
#define FREERTOS_FLASH_WRITE_SIZE  ((uint32_t)32U)

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

/**
 * @brief Initialise FreeRTOS/STM32H743 flash ops and register with UDS.
 *
 * Populates the uds_flash_ops_t table for the OTA staging region (Bank 2)
 * and calls uds_flash_ops_register().
 *
 * Must be called once at startup before uds_generated_init().
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_PLATFORM if flash driver self-check fails.
 */
uds_status_t freertos_flash_ops_init(void);

/* --------------------------------------------------------------------------
 * [EDS#319] Raw access for the MCUboot binding (platform/freertos/
 * freertos_mcuboot.c). Not used by the download services, which go through
 * the uds_flash_ops_t table above.
 *
 * Allowed ranges:
 *   read     slot0 or slot1
 *   program  slot1, or the last sector of slot0 (MCUboot's trailer)
 *   erase    slot1 only
 * Anything else returns UDS_STATUS_ERR_INVALID_PARAM and touches nothing.
 * program needs address and length to be multiples of
 * FREERTOS_FLASH_WRITE_SIZE.
 *
 * RAM stub backend (no STM32H7xx): slot1 is a static buffer, and so is the
 * last sector of slot0 in an MCUboot build (EDS_FREERTOS_MCUBOOT=1); any
 * other address returns UDS_STATUS_ERR_INVALID_PARAM.
 * -------------------------------------------------------------------------- */
uds_status_t freertos_flash_read(uint32_t address, uint8_t *buf, uint32_t length);
uds_status_t freertos_flash_program(uint32_t address, const uint8_t *data, uint32_t length);
uds_status_t freertos_flash_erase(uint32_t address, uint32_t size_bytes);

#ifdef __cplusplus
}
#endif

#endif /* FREERTOS_FLASH_OPS_H */
