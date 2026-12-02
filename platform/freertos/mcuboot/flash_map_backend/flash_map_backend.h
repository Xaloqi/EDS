// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * platform/freertos/mcuboot/flash_map_backend/flash_map_backend.h
 *
 * [EDS#319] The flash-area interface bootutil_public.c calls, implemented
 * for FreeRTOS by platform/freertos/freertos_mcuboot.c over the raw access
 * functions in freertos_flash_ops.h. Two areas exist: slot0 and slot1.
 */
#ifndef EDS_FREERTOS_FLASH_MAP_BACKEND_H
#define EDS_FREERTOS_FLASH_MAP_BACKEND_H

#include <stdint.h>
#include <stddef.h>

struct flash_area {
    uint8_t  fa_id;
    uint32_t fa_off;   /* absolute address of the area */
    uint32_t fa_size;
};

int      flash_area_open(uint8_t id, const struct flash_area **area_outp);
void     flash_area_close(const struct flash_area *fa);
int      flash_area_read(const struct flash_area *fa, uint32_t off, void *dst, uint32_t len);
int      flash_area_write(const struct flash_area *fa, uint32_t off, const void *src, uint32_t len);
int      flash_area_erase(const struct flash_area *fa, uint32_t off, uint32_t len);
uint32_t flash_area_align(const struct flash_area *fa);
uint8_t  flash_area_erased_val(const struct flash_area *fa);

static inline uint8_t flash_area_get_id(const struct flash_area *fa)
{
    return fa->fa_id;
}
static inline uint32_t flash_area_get_off(const struct flash_area *fa)
{
    return fa->fa_off;
}
static inline uint32_t flash_area_get_size(const struct flash_area *fa)
{
    return fa->fa_size;
}

#endif /* EDS_FREERTOS_FLASH_MAP_BACKEND_H */
