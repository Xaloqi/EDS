// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: tests/unit_runnable/test_freertos_mcuboot_policy.c
 *
 * PURPOSE: [EDS#319] The FreeRTOS download path (platform/freertos/
 *          freertos_flash_ops.c) with the MCUboot image policy
 *          (platform/uds_mcuboot_image_policy.c) that the Zephyr path also
 *          registers.
 *
 * FAIL-FIRST: TC-319-01. On main, safeboot_freertos_ecu registers the flash
 *          ops and no image policy, so a header-less, unsigned image passes
 *          0x37 (CRC only) with [0x77]. With the policy it is refused with
 *          NRC 0x72 at the first 0x36 block (no MCUboot header) and no swap
 *          is requested.
 *
 * HOW IT LINKS: freertos_flash_ops.c is not in the host stack archive (no
 *          other host test needs a FreeRTOS file), so this file includes it
 *          directly. UNIT_TEST selects its RAM-stub backend, and
 *          EDS_FREERTOS_MCUBOOT=1 selects the MCUboot download region, as the
 *          nucleo_h743zi build does. MCUboot's own bootutil_public.c is not
 *          here (the host has no MCUboot checkout): the swap request is a
 *          counting fake, and tests/freertos_mcuboot/ checks the trailer
 *          writes against MCUboot's code in CI.
 *
 * TEST CASES:
 *   TC-319-01  header-less, unsigned image  -> 0x36 NRC 0x72, no swap request
 *   TC-319-02  header + body + SHA-256 TLV  -> 0x37 [0x77], one swap request
 *   TC-319-03  body changed after signing   -> 0x37 NRC 0x72, no swap request
 *   TC-319-04  0x34 past swap-move capacity -> NRC 0x31; at capacity accepted
 *   TC-319-05  raw flash access stays inside slot1 and slot0's trailer sector
 *   TC-319-06  binding validation (NULL table, missing callbacks)
 * =============================================================================
 */

#define EDS_FREERTOS_MCUBOOT 1
#include "../../platform/freertos/freertos_flash_ops.c"

#include <zephyr/ztest.h>
#include <string.h>
#include <stdbool.h>

#include "services.h"
#include "uds_types.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_safety.h"
#include "uds_transfer_ctx.h"
#include "uds_flash_ops.h"
#include "uds_image_policy.h"
#include "uds_mcuboot_image.h"
#include "uds_mcuboot_image_policy.h"
#include "uds_sha256.h"

/* ==========================================================================
 * Image builder: an MCUboot image as imgtool lays it out, without a
 * signature TLV (the policy does not read it; MCUboot does).
 * ========================================================================== */

#define IMG_HDR_SIZE   (0x400U)   /* the FreeRTOS image's header size */
#define IMG_BODY_SIZE  (1500U)
#define IMG_TLV_SIZE   (4U + 4U + 32U)
#define IMG_TOTAL      (IMG_HDR_SIZE + IMG_BODY_SIZE + IMG_TLV_SIZE)
#define BLOCK_PAYLOAD  (200U)

static uint8_t s_img[IMG_TOTAL];

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8U);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)(v >> 24U);
}

static void build_signed_layout_image(void)
{
    uds_sha256_ctx_t sha;
    uint32_t         i;
    uint8_t         *tlv = &s_img[IMG_HDR_SIZE + IMG_BODY_SIZE];

    (void)memset(s_img, 0, sizeof(s_img));
    put_le32(&s_img[0], 0x96F3B83DUL);              /* ih_magic            */
    put_le16(&s_img[8], (uint16_t)IMG_HDR_SIZE);    /* ih_hdr_size         */
    put_le32(&s_img[12], (uint32_t)IMG_BODY_SIZE);  /* ih_img_size         */
    s_img[20] = 1U;                                 /* version 1.0.0+0     */
    for (i = 0U; i < IMG_BODY_SIZE; i++) {
        s_img[IMG_HDR_SIZE + i] = (uint8_t)(i * 7U);
    }

    uds_sha256_init(&sha);
    uds_sha256_update(&sha, s_img, (size_t)(IMG_HDR_SIZE + IMG_BODY_SIZE));
    put_le16(&tlv[0], (uint16_t)UDS_MCUBOOT_TLV_INFO_MAGIC);
    put_le16(&tlv[2], (uint16_t)IMG_TLV_SIZE);
    put_le16(&tlv[4], (uint16_t)UDS_MCUBOOT_TLV_SHA256);
    put_le16(&tlv[6], 32U);
    uds_sha256_final(&sha, &tlv[8]);
}

static void build_headerless_image(void)
{
    uint32_t i;

    /* What an unsigned build looks like: the vector table at offset 0. */
    for (i = 0U; i < IMG_TOTAL; i++) {
        s_img[i] = (uint8_t)(0xA5U ^ i);
    }
}

/* ==========================================================================
 * Fake swap request (MCUboot's bootutil is not on the host)
 * ========================================================================== */

static uint32_t s_upgrade_calls;

static uds_status_t fake_read_cb(uint32_t offset, uint8_t *buf, uint32_t len)
{
    return freertos_flash_read(FREERTOS_FLASH_OTA_BASE + offset, buf, len);
}

static uds_status_t fake_request_upgrade_cb(void)
{
    s_upgrade_calls++;
    return UDS_STATUS_OK;
}

/* The same shape as platform/freertos/freertos_mcuboot.c's binding. */
static const uds_mcuboot_policy_binding_t k_binding = {
    .read_cb            = fake_read_cb,
    .request_upgrade_cb = fake_request_upgrade_cb,
    .report_cb          = NULL,
};

/* ==========================================================================
 * UDS plumbing
 * ========================================================================== */

static uds_session_ctx_t  s_sess;
static uds_security_ctx_t s_sec;
static uds_server_ctx_t   s_srv;
static uds_msg_buf_t      s_req;
static uds_msg_buf_t      s_resp;

static uds_status_t send_0x34(uint32_t address, uint32_t size)
{
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x44U;
    s_req.data[3] = (uint8_t)(address >> 24U);
    s_req.data[4] = (uint8_t)(address >> 16U);
    s_req.data[5] = (uint8_t)(address >> 8U);
    s_req.data[6] = (uint8_t)address;
    s_req.data[7] = (uint8_t)(size >> 24U);
    s_req.data[8] = (uint8_t)(size >> 16U);
    s_req.data[9] = (uint8_t)(size >> 8U);
    s_req.data[10] = (uint8_t)size;
    s_req.length = 11U;
    return uds_service_0x34_handler(&s_srv, &s_req, &s_resp);
}

/** 0x34 + every 0x36 block; returns the status of 0x37 with the CRC record. */
static uds_status_t download_image(void)
{
    uint32_t sent = 0U;
    uint8_t  seq  = 1U;
    uint32_t crc;

    if (send_0x34(FREERTOS_FLASH_OTA_BASE, IMG_TOTAL) != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_GENERIC;   /* 0x34 itself refused: no test passes */
    }

    while (sent < IMG_TOTAL) {
        uint32_t     n = ((IMG_TOTAL - sent) < BLOCK_PAYLOAD) ? (IMG_TOTAL - sent) : BLOCK_PAYLOAD;
        uds_status_t st;

        s_req.data[0] = 0x36U;
        s_req.data[1] = seq;
        (void)memcpy(&s_req.data[2], &s_img[sent], (size_t)n);
        s_req.length = (uint16_t)(2U + n);
        st = uds_service_0x36_handler(&s_srv, &s_req, &s_resp);
        if (st != UDS_STATUS_OK) {
            return st;  /* the policy refused in update_cb */
        }
        sent += n;
        seq++;
    }

    crc = uds_transfer_crc32_finalise(uds_transfer_ctx_get()->crc_accumulator);
    s_req.data[0] = 0x37U;
    s_req.data[1] = (uint8_t)(crc >> 24U);
    s_req.data[2] = (uint8_t)(crc >> 16U);
    s_req.data[3] = (uint8_t)(crc >> 8U);
    s_req.data[4] = (uint8_t)crc;
    s_req.length  = 5U;
    return uds_service_0x37_handler(&s_srv, &s_req, &s_resp);
}

void setUp(void)
{
    (void)memset(&s_sess, 0, sizeof(s_sess));
    (void)memset(&s_sec,  0, sizeof(s_sec));
    (void)memset(&s_srv,  0, sizeof(s_srv));
    (void)memset(&s_req,  0, sizeof(s_req));
    (void)memset(&s_resp, 0, sizeof(s_resp));
    s_upgrade_calls = 0U;

    (void)uds_safety_init();
    (void)uds_safety_reset_counters();

    s_sess.initialized     = true;
    s_sess.active_session  = UDS_SESSION_PROGRAMMING;
    s_sec.initialized      = true;
    s_sec.active_level     = 1U;
    s_srv.cfg.session_ctx  = &s_sess;
    s_srv.cfg.security_ctx = &s_sec;

    uds_image_policy_clear();
    uds_transfer_ctx_reset(uds_transfer_ctx_get());

    /* The safeboot_freertos_ecu sequence: flash ops (uds_generated_init(),
     * step 5.7), then the MCUboot policy (main.c). */
    zassert_equal(UDS_STATUS_OK, freertos_flash_ops_init(), "flash ops");
    zassert_equal(UDS_STATUS_OK, uds_mcuboot_image_policy_init(&k_binding), "policy");
}

void tearDown(void)
{
    uds_image_policy_clear();
}

ZTEST_SUITE(freertos_mcuboot_policy, NULL, NULL, NULL, NULL, NULL);

/* TC-319-01 (fail-first) */
ZTEST(freertos_mcuboot_policy, test_headerless_unsigned_image_refused)
{
    uds_status_t st;

    build_headerless_image();
    st = download_image();

    /* Refused at the first 0x36 block, where the header fails to parse. */
    zassert_equal(UDS_STATUS_ERR_TRANSFER_ABORTED, st,
                  "a header-less image must be refused with NRC 0x72");
    zassert_equal(0U, s_upgrade_calls, "no swap may be requested");
}

/* TC-319-02 */
ZTEST(freertos_mcuboot_policy, test_well_formed_image_accepted_and_swap_requested)
{
    build_signed_layout_image();

    zassert_equal(UDS_STATUS_OK, download_image(), "0x37 must answer [0x77]");
    zassert_equal(1U, s_upgrade_calls, "exactly one swap request after ACCEPT");
}

/* TC-319-03 */
ZTEST(freertos_mcuboot_policy, test_body_changed_after_signing_refused)
{
    build_signed_layout_image();
    s_img[IMG_HDR_SIZE + 10U] ^= 0x01U;

    zassert_equal(UDS_STATUS_ERR_TRANSFER_ABORTED, download_image(),
                  "a digest mismatch must be NRC 0x72 at 0x37");
    zassert_equal(0U, s_upgrade_calls, "no swap may be requested");
}

/* TC-319-04 */
ZTEST(freertos_mcuboot_policy, test_download_region_is_swap_move_capacity)
{
    /* 896 KB slots of 128 KB sectors: one sector to move through, one for
     * the trailer, five for the image. */
    const uint32_t capacity = 5U * FREERTOS_FLASH_SECTOR_SIZE;

    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  send_0x34(FREERTOS_FLASH_OTA_BASE, capacity + 1U),
                  "past the swap-move capacity: NRC 0x31");
    uds_transfer_ctx_reset(uds_transfer_ctx_get());
    uds_image_policy_notify_abort();
    zassert_equal(UDS_STATUS_OK, send_0x34(FREERTOS_FLASH_OTA_BASE, capacity),
                  "exactly the capacity is accepted");
}

/* TC-319-05 */
ZTEST(freertos_mcuboot_policy, test_raw_access_limited_to_slot1_and_slot0_trailer)
{
    uint8_t        buf[32];
    const uint32_t slot0_tail = FREERTOS_FLASH_SLOT0_BASE + FREERTOS_FLASH_SLOT_SIZE
                                - FREERTOS_FLASH_SECTOR_SIZE;

    (void)memset(buf, 0x00, sizeof(buf));

    zassert_equal(UDS_STATUS_OK, freertos_flash_program(slot0_tail, buf, 32U),
                  "slot0's trailer sector is writable");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_program(FREERTOS_FLASH_SLOT0_BASE, buf, 32U),
                  "the running image is not");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_program(slot0_tail - 32U, buf, 64U),
                  "a write that starts below the trailer sector is refused whole");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_program(FREERTOS_FLASH_OTA_BASE + 1U, buf, 32U),
                  "unaligned program refused");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_erase(slot0_tail, FREERTOS_FLASH_SECTOR_SIZE),
                  "slot0 is never erased");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_read(0x08000000UL, buf, 32U),
                  "MCUboot's own partition is not an area");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  freertos_flash_read(FREERTOS_FLASH_OTA_BASE + FREERTOS_FLASH_OTA_SIZE - 16U,
                                      buf, 32U),
                  "a read past slot1's end is refused");
    zassert_equal(UDS_STATUS_OK,
                  freertos_flash_read(FREERTOS_FLASH_OTA_BASE, buf, 32U), "slot1 reads");
}

/* TC-319-06 */
ZTEST(freertos_mcuboot_policy, test_binding_validation)
{
    static const uds_mcuboot_policy_binding_t k_no_read = {
        .read_cb = NULL, .request_upgrade_cb = fake_request_upgrade_cb, .report_cb = NULL,
    };
    static const uds_mcuboot_policy_binding_t k_no_upgrade = {
        .read_cb = fake_read_cb, .request_upgrade_cb = NULL, .report_cb = NULL,
    };

    uds_image_policy_clear();
    zassert_equal(UDS_STATUS_ERR_NULL_PTR, uds_mcuboot_image_policy_init(NULL), "NULL");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_mcuboot_image_policy_init(&k_no_read),
                  "read_cb is mandatory");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_mcuboot_image_policy_init(&k_no_upgrade),
                  "request_upgrade_cb is mandatory");
    zassert_is_null(uds_image_policy_get(), "nothing registered after a refusal");
}

/* ==========================================================================
 * run_all_tests — required by tests/runner/test_main.c
 * ========================================================================== */

void run_all_tests(void)
{
    RUN_TEST(freertos_mcuboot_policy__test_headerless_unsigned_image_refused);
    RUN_TEST(freertos_mcuboot_policy__test_well_formed_image_accepted_and_swap_requested);
    RUN_TEST(freertos_mcuboot_policy__test_body_changed_after_signing_refused);
    RUN_TEST(freertos_mcuboot_policy__test_download_region_is_swap_move_capacity);
    RUN_TEST(freertos_mcuboot_policy__test_raw_access_limited_to_slot1_and_slot0_trailer);
    RUN_TEST(freertos_mcuboot_policy__test_binding_validation);
}
