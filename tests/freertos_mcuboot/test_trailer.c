// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * tests/freertos_mcuboot/test_trailer.c
 *
 * [EDS#319] The MCUboot trailer the FreeRTOS image writes, read back by
 * MCUboot's own bootutil_public.c (the code the bootloader uses to decide
 * the swap type). Host build against the RAM-stub flash backend; run by
 * run.sh with the MCUboot checkout of the west workspace.
 *
 *   1. A fresh board: swap type NONE.
 *   2. After the image policy commits (an accepted download): slot1's magic
 *      sits in the last 16 bytes of slot1 and the swap type is TEST.
 *   3. A second commit before the reset changes nothing.
 *   4. After MCUboot's swap (slot0 magic and copy_done written, image_ok
 *      unset): not confirmed, MCUboot would revert; freertos_mcuboot_confirm()
 *      sets image_ok and the swap type becomes NONE.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "freertos_flash_ops.h"
#include "freertos_mcuboot.h"
#include "uds_image_policy.h"

#include "sysflash/sysflash.h"
#include "flash_map_backend/flash_map_backend.h"
#include "bootutil/bootutil_public.h"
#include "bootutil_priv.h"   /* boot_write_magic(): MCUboot writes slot0 magic after a swap */

static int s_fail;

#define CHECK(cond, msg) do { \
        if (cond) { printf("  PASS  %s\n", msg); } \
        else { printf("  FAIL  %s  (%s:%d)\n", msg, __FILE__, __LINE__); s_fail = 1; } \
    } while (0)

int main(void)
{
    const uds_image_policy_t *pol;
    const struct flash_area  *fa = NULL;
    uint8_t                   buf[32];
    bool                      confirmed = true;

    printf("EDS#319 FreeRTOS MCUboot trailer, read by MCUboot's bootutil_public.c\n");

    CHECK(freertos_flash_ops_init() == UDS_STATUS_OK, "flash ops registered");
    CHECK(freertos_flash_erase(FREERTOS_FLASH_OTA_BASE, FREERTOS_FLASH_OTA_SIZE) == UDS_STATUS_OK,
          "slot1 erased");
    CHECK(boot_swap_type() == BOOT_SWAP_TYPE_NONE, "fresh board: swap type NONE");

    CHECK(freertos_mcuboot_policy_init() == UDS_STATUS_OK, "policy registered");
    pol = uds_image_policy_get();
    CHECK((pol != NULL) && (pol->commit_cb != NULL), "policy has a commit hook");
    CHECK(pol->commit_cb() == UDS_STATUS_OK, "commit (accepted download) succeeds");

    CHECK(freertos_flash_read(FREERTOS_FLASH_OTA_BASE + FREERTOS_FLASH_SLOT_SIZE - 16U, buf, 16U)
          == UDS_STATUS_OK, "slot1 trailer readable");
    /* MCUboot's own magic for this alignment (BOOT_MAX_ALIGN 32 selects the
     * variant that encodes the alignment), compared byte for byte. */
    CHECK(memcmp(buf, BOOT_IMG_MAGIC, 16U) == 0, "slot1 magic in the last 16 bytes of slot1");
    CHECK(boot_swap_type() == BOOT_SWAP_TYPE_TEST, "after commit: swap type TEST");

    CHECK(pol->commit_cb() == UDS_STATUS_OK, "a second commit before the reset succeeds");
    CHECK(boot_swap_type() == BOOT_SWAP_TYPE_TEST, "and the swap type is still TEST");

    /* What MCUboot leaves after swapping a test image into slot0. */
    CHECK(flash_area_open(FLASH_AREA_IMAGE_PRIMARY(0), &fa) == 0, "slot0 area opens");
    CHECK(boot_write_magic(fa) == 0, "slot0 trailer magic written (as MCUboot after a swap)");
    CHECK(boot_write_copy_done(fa) == 0, "slot0 copy_done set (as MCUboot after a swap)");
    CHECK(freertos_flash_erase(FREERTOS_FLASH_OTA_BASE, FREERTOS_FLASH_OTA_SIZE) == UDS_STATUS_OK,
          "slot1 erased (as MCUboot after a swap-move)");
    CHECK(freertos_mcuboot_is_confirmed(&confirmed) == UDS_STATUS_OK && !confirmed,
          "swapped image: not confirmed yet");
    CHECK(boot_swap_type() == BOOT_SWAP_TYPE_REVERT, "unconfirmed: MCUboot would revert");
    CHECK(freertos_mcuboot_confirm() == UDS_STATUS_OK, "freertos_mcuboot_confirm()");
    CHECK(freertos_mcuboot_is_confirmed(&confirmed) == UDS_STATUS_OK && confirmed,
          "image_ok set");
    CHECK(boot_swap_type() == BOOT_SWAP_TYPE_NONE, "confirmed: swap type NONE");
    CHECK(freertos_mcuboot_confirm() == UDS_STATUS_OK, "confirming twice is a no-op");

    printf("%s\n", s_fail ? "FAIL" : "PASS: FreeRTOS MCUboot trailer");
    return s_fail;
}
