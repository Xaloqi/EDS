// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * platform/freertos/mcuboot/mcuboot_config/mcuboot_assert.h
 *
 * [EDS#319] assert() for bootutil_public.c on FreeRTOS: halt, as the board's
 * default fault handlers do, instead of pulling in newlib's __assert_func.
 * bootutil_public.c asserts only on states its own code cannot reach.
 */
#ifndef EDS_FREERTOS_MCUBOOT_ASSERT_H
#define EDS_FREERTOS_MCUBOOT_ASSERT_H

#ifdef assert
#undef assert
#endif
#define assert(x) do { if (!(x)) { for (;;) { } } } while (0)

#endif /* EDS_FREERTOS_MCUBOOT_ASSERT_H */
