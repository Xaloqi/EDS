// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * platform/freertos/mcuboot/mcuboot_config/mcuboot_config.h
 *
 * [EDS#319] Configuration for MCUboot's bootutil_public.c when it is
 * compiled into the FreeRTOS application (platform/freertos/
 * freertos_mcuboot.c). That file writes the same image trailer MCUboot reads,
 * so these values must match the bootloader the board runs:
 *
 *   MCUBOOT_SWAP_USING_MOVE  the bootloader's CONFIG_BOOT_SWAP_USING_MOVE=y
 *                            (its default without a scratch partition)
 *   MCUBOOT_BOOT_MAX_ALIGN   the flash write-block size MCUboot derives from
 *                            the devicetree: 32 bytes on the STM32H7
 *   MCUBOOT_IMAGE_NUMBER     one image pair
 *
 * The CI job freertos-safeboot-mcuboot checks the first two against the
 * MCUboot build's .config and devicetree.
 */
#ifndef EDS_FREERTOS_MCUBOOT_CONFIG_H
#define EDS_FREERTOS_MCUBOOT_CONFIG_H

#define MCUBOOT_SWAP_USING_MOVE   1
#define MCUBOOT_BOOT_MAX_ALIGN    32
#define MCUBOOT_IMAGE_NUMBER      1
#define MCUBOOT_MAX_IMG_SECTORS   128
#define MCUBOOT_HAVE_ASSERT_H     1

#endif /* EDS_FREERTOS_MCUBOOT_CONFIG_H */
