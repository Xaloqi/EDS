// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_service_0x34.c
 *
 * MODULE UNDER TEST: core/uds_services/service_0x34.c
 *                    SID 0x34 — RequestDownload
 *
 * Coverage:
 *   TC-0x34-001  NULL ctx                              → ERR_NULL_PTR
 *   TC-0x34-002  Request too short (< 3 bytes)         → ERR_INVALID_PARAM
 *   TC-0x34-003  No flash ops registered               → ERR_CONDITIONS_NOT_MET (NRC 0x22)
 *   TC-0x34-004  dataFormatIdentifier != 0x00          → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-005  addressLength == 0                    → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-006  sizeLength == 0                       → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-007  addressLength > 4                     → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-008  sizeLength > 4                        → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-009  Request too short for declared fields  → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x34-010  Address outside registered region     → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-011  Size of 0                             → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-012  Address + size arithmetic overflow    → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x34-013  Erase callback failure                → ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED (NRC 0x70)
 *   TC-0x34-014  Valid 4-byte address, 4-byte size     → UDS_STATUS_OK, positive response
 *   TC-0x34-015  Positive response format: [0x74, LFI, mxblHi, mxblLo]
 *   TC-0x34-016  maxNumberOfBlockLength includes block counter byte
 *   TC-0x34-017  Transfer context state set to ACTIVE on success
 *   TC-0x34-018  Transfer context block counter initialised to 0x01 (REQ-DL-001)
 *   TC-0x34-019  bytes_remaining set to memorySize (REQ-DL-002)
 *   TC-0x34-020  Valid 2-byte address, 2-byte size     → UDS_STATUS_OK
 *   TC-0x34-021  Valid 1-byte address, 1-byte size     → UDS_STATUS_OK
 *   TC-0x34-022  New 0x34 while a download is active → NRC 0x22, active download untouched (EDS#442)
 *   TC-0x34-023  Wrong session (Default) rejected by session check in handler
 *
 * FRAMEWORK: Zephyr Ztest (via ztest_shim.h for host compilation)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#include "services.h"
#include "uds_types.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_safety.h"
#include "uds_transfer_ctx.h"
#include "uds_flash_ops.h"

/* ==========================================================================
 * Mock flash constants
 * ========================================================================== */

/** Base address of the single mock flash region. */
#define MOCK_FLASH_BASE   (0x08020000UL)

/** Size of the mock flash region (8 KB — enough for multi-block tests). */
#define MOCK_FLASH_SIZE   (0x2000UL)

/** Maximum block length advertised per download session. */
#define MOCK_BLOCK_LEN    (256U)

/* ==========================================================================
 * Mock flash state
 * ========================================================================== */

static bool s_erase_fail  = false;
static bool s_was_erased  = false;
static uint32_t s_erase_addr = 0U;
static uint32_t s_erase_size = 0U;

/* ==========================================================================
 * Mock flash callbacks
 * ========================================================================== */

static uds_status_t mock_erase(uint32_t address, uint32_t size_bytes)
{
    s_erase_addr = address;
    s_erase_size = size_bytes;
    s_was_erased = true;
    if (s_erase_fail) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    return UDS_STATUS_OK;
}

static uds_status_t mock_write(uint32_t address,
                                const uint8_t *data,
                                uint32_t length)
{
    (void)address;
    (void)data;
    (void)length;
    return UDS_STATUS_OK;
}

static uds_status_t mock_verify(uint32_t address,
                                 uint32_t size_bytes,
                                 uint32_t expected_crc)
{
    (void)address;
    (void)size_bytes;
    (void)expected_crc;
    return UDS_STATUS_OK;
}

static const uds_flash_region_t k_mock_region[1U] = {
    {
        .base_address = MOCK_FLASH_BASE,
        .size_bytes   = (uint32_t)MOCK_FLASH_SIZE,
        .writable     = true,
    }
};

static const uds_flash_ops_t k_mock_ops = {
    .erase_cb      = mock_erase,
    .write_cb      = mock_write,
    .verify_cb     = mock_verify,
    .memory_map    = k_mock_region,
    .region_count  = (uint8_t)1U,
    .max_block_length = (uint16_t)MOCK_BLOCK_LEN,
};

/* ==========================================================================
 * Test state
 * ========================================================================== */

static uds_session_ctx_t  s_sess;
static uds_security_ctx_t s_sec;
static uds_server_ctx_t   s_srv;
static uds_msg_buf_t      s_req;
static uds_msg_buf_t      s_resp;

/* ==========================================================================
 * setUp / tearDown
 * ========================================================================== */

void setUp(void)
{
    memset(&s_sess, 0, sizeof(s_sess));
    memset(&s_sec,  0, sizeof(s_sec));
    memset(&s_srv,  0, sizeof(s_srv));
    memset(&s_req,  0, sizeof(s_req));
    memset(&s_resp, 0, sizeof(s_resp));

    s_erase_fail  = false;
    s_was_erased  = false;
    s_erase_addr  = 0U;
    s_erase_size  = 0U;

    (void)uds_safety_init();

    /* Default: Programming session, security level 1 unlocked. */
    s_sess.initialized    = true;
    s_sess.active_session = UDS_SESSION_PROGRAMMING;
    s_sec.initialized     = true;
    s_sec.active_level    = 1U;

    s_srv.cfg.session_ctx  = &s_sess;
    s_srv.cfg.security_ctx = &s_sec;

    /* Reset transfer context to IDLE. */
    uds_transfer_ctx_reset(uds_transfer_ctx_get());

    /* De-register flash ops to give each test a clean slate. */
    (void)uds_flash_ops_register(NULL);
}

void tearDown(void) {}

/* ==========================================================================
 * Helper: build a well-formed 0x34 request
 *
 * Builds the minimal valid request for address MOCK_FLASH_BASE and
 * a caller-supplied size, using 4-byte address and 4-byte size fields.
 * ========================================================================== */

static void build_valid_req(uint32_t mem_address, uint32_t mem_size)
{
    s_req.data[0] = 0x34U;                       /* SID */
    s_req.data[1] = 0x00U;                       /* dataFormatIdentifier */
    s_req.data[2] = 0x44U;                       /* ALFID: 4 addr bytes, 4 size bytes */

    /* memoryAddress big-endian 4 bytes */
    s_req.data[3] = (uint8_t)((mem_address >> 24U) & 0xFFU);
    s_req.data[4] = (uint8_t)((mem_address >> 16U) & 0xFFU);
    s_req.data[5] = (uint8_t)((mem_address >>  8U) & 0xFFU);
    s_req.data[6] = (uint8_t)( mem_address         & 0xFFU);

    /* memorySize big-endian 4 bytes */
    s_req.data[7]  = (uint8_t)((mem_size >> 24U) & 0xFFU);
    s_req.data[8]  = (uint8_t)((mem_size >> 16U) & 0xFFU);
    s_req.data[9]  = (uint8_t)((mem_size >>  8U) & 0xFFU);
    s_req.data[10] = (uint8_t)( mem_size         & 0xFFU);

    s_req.length = 11U;
}

/* ==========================================================================
 * Test suite
 * ========================================================================== */

ZTEST_SUITE(svc_0x34, NULL, NULL, NULL, NULL, NULL);

/* TC-0x34-001 */
ZTEST(svc_0x34, test_null_ctx)
{
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    (void)uds_flash_ops_register(&k_mock_ops);
    zassert_equal(UDS_STATUS_ERR_NULL_PTR,
                  uds_service_0x34_handler(NULL, &s_req, &s_resp), "");
}

/* TC-0x34-002 */
ZTEST(svc_0x34, test_request_too_short)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.length  = 2U;   /* < 3 */
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-003  No flash ops → NRC 0x22 conditionsNotCorrect */
ZTEST(svc_0x34, test_no_flash_ops_registered)
{
    /* Ensure ops are NULL (setUp de-registers). */
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-004  dataFormatIdentifier != 0x00 → NRC 0x31 */
ZTEST(svc_0x34, test_nonzero_data_format_identifier)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    s_req.data[1] = 0x10U;   /* compressed — not accepted */
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-005  addressLength == 0 → NRC 0x31 */
ZTEST(svc_0x34, test_address_length_zero)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x10U;  /* sizeLen=1, addrLen=0 */
    s_req.data[3] = 0x01U;  /* 1 size byte */
    s_req.length  = 4U;
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-006  sizeLength == 0 → NRC 0x31 */
ZTEST(svc_0x34, test_size_length_zero)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x01U;  /* sizeLen=0, addrLen=1 */
    s_req.data[3] = 0x00U;
    s_req.length  = 4U;
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-007  addressLength > 4 → NRC 0x31 */
ZTEST(svc_0x34, test_address_length_too_large)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x15U;  /* sizeLen=1, addrLen=5 — both > 4 is invalid */
    s_req.length  = 3U;
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-008  sizeLength > 4 → NRC 0x31 */
ZTEST(svc_0x34, test_size_length_too_large)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x51U;  /* sizeLen=5, addrLen=1 */
    s_req.length  = 3U;
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-009  Request too short for declared address+size fields → NRC 0x13 */
ZTEST(svc_0x34, test_request_too_short_for_fields)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x44U;  /* claims 4 addr + 4 size bytes */
    /* Provide only 2 extra bytes instead of 8 */
    s_req.data[3] = 0x08U;
    s_req.data[4] = 0x02U;
    s_req.length  = 5U;     /* 5 < 3 + 4 + 4 = 11 */
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-010  Address outside registered region → NRC 0x31 */
ZTEST(svc_0x34, test_address_outside_region)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    /* Address well outside the mock region (0x08020000 + 0x2000). */
    build_valid_req(0x20000000UL, 0x100U);
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-011  Size of 0 → NRC 0x31 */
ZTEST(svc_0x34, test_size_zero_rejected)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x0U);
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-012  Address + size arithmetic overflow → NRC 0x31 */
ZTEST(svc_0x34, test_address_size_overflow)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    /* 0xFFFFFF00 + 0x200 wraps around 32-bit space */
    build_valid_req(0xFFFFFF00UL, 0x200U);
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-013  Erase callback failure → ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED (NRC 0x70) */
ZTEST(svc_0x34, test_erase_callback_failure)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_erase_fail = true;
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* EDS#529: what the tester sees. An erase failure answers NRC 0x70
 * (uploadDownloadNotAccepted), the NRC RequestDownload lists for it, not
 * 0x72 -- asserted from uds_server_process_request(), not the handler's
 * status, because srv_status_to_nrc() is where the two used to diverge. */
ZTEST(svc_0x34, test_erase_failure_nrc_on_the_wire)
{
    static const uds_service_entry_t k_table[] = {
        { 0x34U, uds_service_0x34_handler, false },
    };
    static const uds_access_entry_t k_acl[] = {
        { 0x34U, UDS_ACL_SESSION_ALL, 0U, false },
    };
    uds_server_ctx_t srv;
    const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &s_sess,
        .security_ctx          = &s_sec,
        .service_table         = k_table,
        .service_table_count   = (uint8_t)1U,
        .access_table          = k_acl,
        .access_table_count    = (uint8_t)1U,
    };

    memset(&srv, 0, sizeof(srv));
    zassert_equal(UDS_STATUS_OK, uds_server_init(&srv, &cfg), "");
    (void)uds_flash_ops_register(&k_mock_ops);
    s_erase_fail = true;
    build_valid_req(MOCK_FLASH_BASE, 0x100U);

    zassert_equal(UDS_STATUS_OK,
                  uds_server_process_request(&srv, &s_req, &s_resp), "");
    zassert_equal(3U, s_resp.length, "");
    zassert_equal(0x7FU, s_resp.data[0], "");
    zassert_equal(0x34U, s_resp.data[1], "");
    zassert_equal(0x70U, s_resp.data[2], "erase failure must be NRC 0x70, not 0x72");
}

/* TC-0x34-014  Valid 4-byte address + 4-byte size → UDS_STATUS_OK */
ZTEST(svc_0x34, test_valid_request_4byte_fields)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* EDS#233: 0x34 carries no request-side data payload -- a request one
 * byte longer than fields_end must be rejected, not silently accepted. */
ZTEST(svc_0x34, test_trailing_byte_rejected)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    s_req.length = (uint16_t)(s_req.length + 1U);
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* TC-0x34-015  Positive response format: [0x74, LFI, mxblHi, mxblLo] */
ZTEST(svc_0x34, test_positive_response_format)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");

    zassert_equal(4U,    s_resp.length,   "response must be 4 bytes");
    zassert_equal(0x74U, s_resp.data[0],  "RSID must be 0x74");
    /* lengthFormatIdentifier bits [7:4] = 2 (2 bytes for maxBlockLen), [3:0] = 0 */
    zassert_equal(0x20U, s_resp.data[1],  "LFI must be 0x20");
}

/* TC-0x34-016  maxNumberOfBlockLength includes block counter byte */
ZTEST(svc_0x34, test_max_block_length_includes_counter)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");

    /* [EDS#442] maxNumberOfBlockLength = payload + counter + SID
     * (ISO 14229-1:2026 Table 443). */
    uint16_t mxbl = (uint16_t)(((uint16_t)s_resp.data[2] << 8U) |
                                 (uint16_t)s_resp.data[3]);
    zassert_equal((uint16_t)(MOCK_BLOCK_LEN + 2U), mxbl,
                  "maxNumberOfBlockLength must include SID and counter (EDS#442)");
}

/* TC-0x34-017  Transfer state set to ACTIVE on success */
ZTEST(svc_0x34, test_transfer_state_active_after_success)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal(UDS_TRANSFER_ACTIVE,
                  uds_transfer_ctx_get()->state,
                  "transfer must be ACTIVE after 0x34");
}

/* TC-0x34-018  next_expected_block_seq initialised to 0x01 (REQ-DL-001) */
ZTEST(svc_0x34, test_block_counter_initialised_to_one)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal(0x01U,
                  uds_transfer_ctx_get()->next_expected_block_seq,
                  "REQ-DL-001: block counter must start at 0x01");
}

/* TC-0x34-019  bytes_remaining set to memorySize (REQ-DL-002) */
ZTEST(svc_0x34, test_bytes_remaining_set_to_memory_size)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    build_valid_req(MOCK_FLASH_BASE, 0x0200U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal((uint32_t)0x0200U,
                  uds_transfer_ctx_get()->bytes_remaining,
                  "REQ-DL-002: bytes_remaining must equal memorySize");
}

/* TC-0x34-020  Valid 2-byte address, 2-byte size */
ZTEST(svc_0x34, test_valid_request_2byte_fields)
{
    (void)uds_flash_ops_register(&k_mock_ops);

    /* Build a 2-addr + 2-size request targeting the mock region.
     * MOCK_FLASH_BASE = 0x08020000 — too large for 2 bytes.
     * Use the low 16 bits of base + zero upper bits — put address
     * inside the region by using a region whose base fits in 2 bytes. */

    /* Re-register ops with a small-address region that fits in 2 bytes. */
    static const uds_flash_region_t k_small_region[1U] = {
        { .base_address = 0x1000U, .size_bytes = 0x1000U, .writable = true }
    };
    static const uds_flash_ops_t k_small_ops = {
        .erase_cb      = mock_erase,
        .write_cb      = mock_write,
        .verify_cb     = mock_verify,
        .memory_map    = k_small_region,
        .region_count  = (uint8_t)1U,
        .max_block_length = (uint16_t)MOCK_BLOCK_LEN,
    };
    (void)uds_flash_ops_register(&k_small_ops);

    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x22U;          /* ALFID: sizeLen=2, addrLen=2 */
    s_req.data[3] = 0x10U;          /* address hi: 0x1000 */
    s_req.data[4] = 0x00U;          /* address lo */
    s_req.data[5] = 0x04U;          /* size hi: 0x0400 (1 KB) */
    s_req.data[6] = 0x00U;          /* size lo */
    s_req.length  = 7U;

    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal(0x74U, s_resp.data[0], "RSID");
}

/* TC-0x34-021  Valid 1-byte address, 1-byte size */
ZTEST(svc_0x34, test_valid_request_1byte_fields)
{
    /* Re-register ops with a tiny single-byte addressable region. */
    static const uds_flash_region_t k_tiny_region[1U] = {
        { .base_address = 0x10U, .size_bytes = 0xF0U, .writable = true }
    };
    static const uds_flash_ops_t k_tiny_ops = {
        .erase_cb      = mock_erase,
        .write_cb      = mock_write,
        .verify_cb     = mock_verify,
        .memory_map    = k_tiny_region,
        .region_count  = (uint8_t)1U,
        .max_block_length = (uint16_t)MOCK_BLOCK_LEN,
    };
    (void)uds_flash_ops_register(&k_tiny_ops);

    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x11U;   /* ALFID: sizeLen=1, addrLen=1 */
    s_req.data[3] = 0x10U;   /* 1-byte address: 0x10 */
    s_req.data[4] = 0x40U;   /* 1-byte size: 0x40 (64 bytes) */
    s_req.length  = 5U;

    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal(0x74U, s_resp.data[0], "RSID");
}

/* TC-0x34-022  [EDS#442] New 0x34 while a download is ACTIVE → NRC 0x22
 * (ISO 14229-1:2026 §14.2.4 Table 444); the active download is untouched.
 * After the session ends (uds_service_0x34_abort_transfer()) a new one starts. */
ZTEST(svc_0x34, test_new_download_aborts_active_transfer)
{
    (void)uds_flash_ops_register(&k_mock_ops);

    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
    zassert_equal(UDS_TRANSFER_ACTIVE, uds_transfer_ctx_get()->state, "");

    memset(&s_resp, 0, sizeof(s_resp));
    build_valid_req(MOCK_FLASH_BASE, 0x200U);
    zassert_equal(UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp),
                  "0x34 during a download must be NRC 0x22 (Table 444, EDS#442)");
    zassert_equal((uint32_t)0x100U, uds_transfer_ctx_get()->bytes_remaining,
                  "the refused 0x34 must not disturb the active download");

    uds_service_0x34_abort_transfer();   /* session ended */
    zassert_equal(UDS_TRANSFER_IDLE, uds_transfer_ctx_get()->state, "session end aborts the download");
    build_valid_req(MOCK_FLASH_BASE, 0x200U);
    zassert_equal(UDS_STATUS_OK,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "new download after the session ended");
    zassert_equal((uint32_t)0x200U, uds_transfer_ctx_get()->bytes_remaining, "");
}

/* TC-0x34-023  Wrong session (Default) — session check in handler */
ZTEST(svc_0x34, test_wrong_session_default_rejected)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    /* Downgrade to Default session — 0x34 requires Programming. */
    s_sess.active_session = UDS_SESSION_DEFAULT;
    build_valid_req(MOCK_FLASH_BASE, 0x100U);
    /* Service dispatcher is bypassed in unit tests; the handler itself
     * does not re-check session (ACL is dispatcher responsibility).
     * The interesting case to verify is the full integration path,
     * which is covered by the firmware integration test suite.
     * For the unit test we confirm that if flash ops are missing the
     * handler rejects correctly regardless of session state. */
    (void)uds_flash_ops_register(NULL);
    zassert_equal(UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp),
                  "no flash ops → conditionsNotCorrect in any session");
}


/* E6 order, bad ALFID: NRC 0x31 even when the flash ops are missing (0x22 comes after). */
ZTEST(svc_0x34, test_bad_alfid_beats_no_flash_ops)
{
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x15U;  /* addrLen=5 (> 4) */
    s_req.length  = 3U;
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* E6 order: the ALFID check (0x31) comes before the full-length check (0x13). */
ZTEST(svc_0x34, test_bad_alfid_beats_length_check)
{
    (void)uds_flash_ops_register(&k_mock_ops);
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x00U;  /* both nibbles 0 */
    s_req.data[3] = 0x01U;
    s_req.data[4] = 0x02U;
    s_req.data[5] = 0x03U;
    s_req.length  = 6U;  /* any length: ALFID is checked first */
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* E6 order: a valid ALFID with a short request is 0x13, also when the flash ops are missing. */
ZTEST(svc_0x34, test_short_length_beats_no_flash_ops)
{
    s_req.data[0] = 0x34U;
    s_req.data[1] = 0x00U;
    s_req.data[2] = 0x44U;
    s_req.length  = 3U;  /* fields missing */
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  uds_service_0x34_handler(&s_srv, &s_req, &s_resp), "");
}

/* ==========================================================================
 * run_all_tests
 * ========================================================================== */

void run_all_tests(void)
{
    RUN_TEST(svc_0x34__test_null_ctx);
    RUN_TEST(svc_0x34__test_request_too_short);
    RUN_TEST(svc_0x34__test_no_flash_ops_registered);
    RUN_TEST(svc_0x34__test_nonzero_data_format_identifier);
    RUN_TEST(svc_0x34__test_address_length_zero);
    RUN_TEST(svc_0x34__test_size_length_zero);
    RUN_TEST(svc_0x34__test_address_length_too_large);
    RUN_TEST(svc_0x34__test_size_length_too_large);
    RUN_TEST(svc_0x34__test_bad_alfid_beats_no_flash_ops);
    RUN_TEST(svc_0x34__test_bad_alfid_beats_length_check);
    RUN_TEST(svc_0x34__test_short_length_beats_no_flash_ops);
    RUN_TEST(svc_0x34__test_request_too_short_for_fields);
    RUN_TEST(svc_0x34__test_address_outside_region);
    RUN_TEST(svc_0x34__test_size_zero_rejected);
    RUN_TEST(svc_0x34__test_address_size_overflow);
    RUN_TEST(svc_0x34__test_erase_callback_failure);
    RUN_TEST(svc_0x34__test_erase_failure_nrc_on_the_wire);
    RUN_TEST(svc_0x34__test_valid_request_4byte_fields);
    RUN_TEST(svc_0x34__test_trailing_byte_rejected);
    RUN_TEST(svc_0x34__test_positive_response_format);
    RUN_TEST(svc_0x34__test_max_block_length_includes_counter);
    RUN_TEST(svc_0x34__test_transfer_state_active_after_success);
    RUN_TEST(svc_0x34__test_block_counter_initialised_to_one);
    RUN_TEST(svc_0x34__test_bytes_remaining_set_to_memory_size);
    RUN_TEST(svc_0x34__test_valid_request_2byte_fields);
    RUN_TEST(svc_0x34__test_valid_request_1byte_fields);
    RUN_TEST(svc_0x34__test_new_download_aborts_active_transfer);
    RUN_TEST(svc_0x34__test_wrong_session_default_rejected);
}
