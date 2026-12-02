// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * platform/freertos/mcuboot/sysflash/sysflash.h
 *
 * [EDS#319] Flash area IDs for bootutil_public.c on FreeRTOS. The numbers
 * are this binding's own; platform/freertos/freertos_mcuboot.c maps them to
 * addresses.
 */
#ifndef EDS_FREERTOS_SYSFLASH_H
#define EDS_FREERTOS_SYSFLASH_H

#define FREERTOS_MCUBOOT_AREA_SLOT0     1
#define FREERTOS_MCUBOOT_AREA_SLOT1     2

#define FLASH_AREA_IMAGE_PRIMARY(x)     (((x) == 0) ? FREERTOS_MCUBOOT_AREA_SLOT0 : 255)
#define FLASH_AREA_IMAGE_SECONDARY(x)   (((x) == 0) ? FREERTOS_MCUBOOT_AREA_SLOT1 : 255)
#define FLASH_AREA_IMAGE_SCRATCH        255

#endif /* EDS_FREERTOS_SYSFLASH_H */
