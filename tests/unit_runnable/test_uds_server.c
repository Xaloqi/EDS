// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
// ================================
// File: tests/unit/test_uds_server.c
// ================================
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit/test_uds_server.c
 *
 * MODULE UNDER TEST: core/uds_server.c
 *
 * PURPOSE:
 *   Verify the UDS server dispatcher. Tests cover:
 *     - uds_server_init: NULL guards, invalid-param guards,
 *       happy path, double-init
 *     - uds_server_process_request: NULL guards, not-initialised,
 *       service dispatch, unknown SID → NRC 0x11, handler error → NRC 0x22,
 *       request counter and negative-response counter
 *     - uds_server_build_negative_response: NULL guard, NRC encoding,
 *       all standard NRC values
 *     - uds_server_get_counters: NULL guard, correct counter values
 *     - uds_server_tick_1ms: NULL guard, delegation to session/security tick
 *
 * Each test uses a minimal real session + security context (no mocks
 * needed — those modules are already unit-tested separately).
 *
 * FRAMEWORK: Zephyr Ztest
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_types.h"
#include "uds_access_table.h"
#include "services.h"   /* uds_service_0x10_handler [EDS#197] */
#include "uds_io_control.h"

/* =========================================================================
 * Shared stubs for session / security / service table
 * ========================================================================= */

static uds_status_t stub_seed_gen(uint8_t lvl, uint8_t *buf, uint8_t len, uint8_t *out)
{
    (void)lvl;
    for (uint8_t i = 0; i < len && i < 4U; i++) { buf[i] = (uint8_t)(0x10U + i); }
    *out = (len < 4U) ? len : 4U;
    return UDS_STATUS_OK;
}

static bool stub_key_validate(uint8_t lvl, const uint8_t *seed, uint8_t sl,
                               const uint8_t *key, uint8_t kl)
{
    (void)lvl;
    if (sl != kl) return false;
    for (uint8_t i = 0; i < sl; i++) {
        if (key[i] != (uint8_t)(seed[i] ^ 0xAAU)) return false;
    }
    return true;
}

/** Minimal stub handler — returns OK with a 2-byte response. */
static uds_status_t stub_handler_ok(uds_server_ctx_t *ctx,
                                     const uds_msg_buf_t *req,
                                     uds_msg_buf_t *resp)
{
    (void)ctx; (void)req;
    resp->data[0] = 0x7EU;
    resp->data[1] = 0x00U;
    resp->length  = 2U;
    return UDS_STATUS_OK;
}

/** Stub handler that returns an error (triggers NRC). */
static uds_status_t stub_handler_err(uds_server_ctx_t *ctx,
                                      const uds_msg_buf_t *req,
                                      uds_msg_buf_t *resp)
{
    (void)ctx; (void)req; (void)resp;
    return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
}

/** [EDS#444] Handler whose outcome each test sets: a status to return, or
 *  (g_stub_raw_nrc != 0) a negative response built by the handler itself. */
static uds_status_t g_stub_status;
static uint8_t      g_stub_raw_nrc;
static uds_status_t stub_handler_cfg(uds_server_ctx_t *ctx,
                                      const uds_msg_buf_t *req,
                                      uds_msg_buf_t *resp)
{
    (void)ctx;
    if (g_stub_raw_nrc != 0U) {
        resp->data[0] = 0x7FU;
        resp->data[1] = req->data[0];
        resp->data[2] = g_stub_raw_nrc;
        resp->length  = 3U;
        return UDS_STATUS_OK;
    }
    if (g_stub_status == UDS_STATUS_OK) {
        resp->data[0] = (uint8_t)(req->data[0] + 0x40U);
        resp->length  = 1U;
    }
    return g_stub_status;
}

/** Service table for tests. */
static const uds_service_entry_t g_test_service_table[] = {
    { 0x3EU, stub_handler_ok,  true  },   /* TesterPresent (stub) */
    { 0xFFU, stub_handler_err, false },   /* Artificial SID 0xFF — errors */
    { 0xFDU, stub_handler_cfg, true  },   /* Artificial SID 0xFD — configurable */
};
#define TEST_SVC_TABLE_COUNT  (3U)

/*
 * [#113] ACL rows for this file's test services.
 *
 * Prior to #113, srv_check_access_rights() fell back to the built-in
 * production default table (cfg.access_table left NULL) and silently
 * PERMITTED SID 0xFF — an artificial test-only SID with no row of its own
 * in that table — because a missing ACL row meant "no restriction". Under
 * the #113 fail-closed default, a service_id absent from the active table
 * is now DENIED, so this test suite must supply its own explicit table
 * covering both test SIDs rather than relying on the production default
 * table's (unrelated) coverage. All-sessions / no-security matches this
 * suite's pre-#113 effective behaviour exactly — these tests exist to
 * exercise dispatch and handler-error-to-NRC translation, not ACL policy.
 */
static const uds_access_entry_t g_test_access_table[] = {
    { 0x3EU, UDS_ACL_SESSION_ALL, 0U, false },
    { 0xFFU, UDS_ACL_SESSION_ALL, 0U, false },
    { 0xFDU, UDS_ACL_SESSION_ALL, 0U, false },
};
#define TEST_ACL_TABLE_COUNT  (3U)

/* =========================================================================
 * Helpers
 * ========================================================================= */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;

static void ctx_init_all(void)
{
    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec,  0, sizeof(g_sec));
    memset(&g_srv,  0, sizeof(g_srv));

    uds_session_init(&g_sess, 5000U);

    static const uds_security_cfg_t sec_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = stub_key_validate,
        .seed_generate_cb = stub_seed_gen,
    };
    uds_security_init(&g_sec, &sec_cfg);
}

static uds_status_t srv_init_with_table(void)
{
    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
        /* [#113] explicit ACL rows for both test SIDs — see g_test_access_table. */
        .access_table          = g_test_access_table,
        .access_table_count    = (uint8_t)TEST_ACL_TABLE_COUNT,
    };
    return uds_server_init(&g_srv, &cfg);
}

/** Build a minimal request buffer. */
static uds_msg_buf_t make_req(uint8_t sid, uint8_t sub)
{
    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = sid;
    req.data[1] = sub;
    req.length  = 2U;
    return req;
}

/* =========================================================================
 * Test suite: uds_server_init
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_init, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-INIT-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_init, test_null_ctx)
{
    ctx_init_all();
    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms    = 25U,
        .session_ctx         = &g_sess,
        .security_ctx        = &g_sec,
        .service_table       = g_test_service_table,
        .service_table_count = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(NULL, &cfg), UDS_STATUS_ERR_NULL_PTR,
                  "NULL ctx must fail");
}

/**
 * TC-SRV-INIT-002: NULL cfg → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_init, test_null_cfg)
{
    ctx_init_all();
    zassert_equal(uds_server_init(&g_srv, NULL), UDS_STATUS_ERR_NULL_PTR,
                  "NULL cfg must fail");
}

/**
 * TC-SRV-INIT-003: NULL session_ctx → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_server_init, test_null_session_ctx)
{
    ctx_init_all();
    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms    = 25U,
        .session_ctx         = NULL,
        .security_ctx        = &g_sec,
        .service_table       = g_test_service_table,
        .service_table_count = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_ERR_INVALID_PARAM,
                  "NULL session_ctx must fail");
}

/**
 * TC-SRV-INIT-004: NULL security_ctx → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_server_init, test_null_security_ctx)
{
    ctx_init_all();
    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms    = 25U,
        .session_ctx         = &g_sess,
        .security_ctx        = NULL,
        .service_table       = g_test_service_table,
        .service_table_count = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_ERR_INVALID_PARAM,
                  "NULL security_ctx must fail");
}

/**
 * TC-SRV-INIT-005: service_table_count > UDS_SERVER_MAX_HANDLERS
 *                  → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_server_init, test_too_many_handlers)
{
    ctx_init_all();
    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms    = 25U,
        .session_ctx         = &g_sess,
        .security_ctx        = &g_sec,
        .service_table       = g_test_service_table,
        .service_table_count = (uint8_t)(UDS_SERVER_MAX_HANDLERS + 1U),
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_ERR_INVALID_PARAM,
                  "Too many handlers must be rejected");
}

/**
 * TC-SRV-INIT-006: Happy path → OK, initialized = true.
 */
ZTEST(test_uds_server_init, test_happy_path)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "Init must succeed");
    zassert_true(g_srv.initialized, "initialized must be set");
    zassert_equal(g_srv.request_count, 0U, "request_count must start at 0");
    zassert_equal(g_srv.negative_response_count, 0U,
                  "negative_response_count must start at 0");
}

/**
 * TC-SRV-INIT-007: Double init → UDS_STATUS_ERR_ALREADY_INITIALIZED.
 */
ZTEST(test_uds_server_init, test_double_init)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "First init must succeed");
    zassert_equal(srv_init_with_table(), UDS_STATUS_ERR_ALREADY_INITIALIZED,
                  "Double init must fail");
}

/* =========================================================================
 * Test suite: uds_server_process_request
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_process, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-PROC-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_process, test_null_ctx)
{
    uds_msg_buf_t req = make_req(0x3EU, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_server_process_request(NULL, &req, &resp),
                  UDS_STATUS_ERR_NULL_PTR, "NULL ctx must fail");
}

/**
 * TC-SRV-PROC-002: NULL request → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_process, test_null_req)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_server_process_request(&g_srv, NULL, &resp),
                  UDS_STATUS_ERR_NULL_PTR, "NULL req must fail");
}

/**
 * TC-SRV-PROC-003: NULL response → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_process, test_null_resp)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t req = make_req(0x3EU, 0x00U);
    zassert_equal(uds_server_process_request(&g_srv, &req, NULL),
                  UDS_STATUS_ERR_NULL_PTR, "NULL resp must fail");
}

/**
 * TC-SRV-PROC-004: Not initialised → UDS_STATUS_ERR_NOT_INITIALIZED.
 */
ZTEST(test_uds_server_process, test_not_initialised)
{
    uds_server_ctx_t srv;
    memset(&srv, 0, sizeof(srv));  /* initialized = false */
    uds_msg_buf_t req = make_req(0x3EU, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_server_process_request(&srv, &req, &resp),
                  UDS_STATUS_ERR_NOT_INITIALIZED, "Not-init must fail");
}

/**
 * TC-SRV-PROC-005: Zero-length request → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_server_process, test_zero_length_request)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.length = 0U;
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_server_process_request(&g_srv, &req, &resp),
                  UDS_STATUS_ERR_INVALID_PARAM, "Zero-length request must fail");
}

/**
 * TC-SRV-PROC-006: Unknown SID → negative response with NRC 0x11 (ServiceNotSupported).
 */
ZTEST(test_uds_server_process, test_unknown_sid_returns_nrc)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t req = make_req(0xAAU, 0x00U);  /* SID 0xAA — not registered */
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_server_process_request(&g_srv, &req, &resp);
    zassert_equal(rc, UDS_STATUS_OK, "process_request must return OK even for NRC");

    /* Negative response: [0x7F, SID, NRC] */
    zassert_equal(resp.length, 3U, "NR response must be 3 bytes");
    zassert_equal(resp.data[0], (uint8_t)UDS_SID_NEGATIVE_RESPONSE,
                  "Byte 0 must be 0x7F");
    zassert_equal(resp.data[1], 0xAAU, "Byte 1 must be echo of SID");
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_SERVICE_NOT_SUPPORTED,
                  "NRC must be 0x11 (ServiceNotSupported)");
}

/**
 * TC-SRV-PROC-007: Handler returning error → NRC 0x22 (ConditionsNotCorrect).
 */
ZTEST(test_uds_server_process, test_handler_error_returns_nrc_22)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t req = make_req(0xFFU, 0x00U);  /* SID 0xFF — error stub */
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_server_process_request(&g_srv, &req, &resp);
    zassert_equal(rc, UDS_STATUS_OK, "process_request must return OK");
    zassert_equal(resp.data[0], (uint8_t)UDS_SID_NEGATIVE_RESPONSE,
                  "Must be NR PDU");
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_CONDITIONS_NOT_CORRECT,
                  "NRC must be 0x22");
}

/**
 * TC-SRV-PROC-008: Successful dispatch → positive response bytes from handler.
 */
ZTEST(test_uds_server_process, test_successful_dispatch)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uds_msg_buf_t req = make_req(0x3EU, 0x00U);  /* TesterPresent stub */
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_server_process_request(&g_srv, &req, &resp);
    zassert_equal(rc, UDS_STATUS_OK, "Dispatch must succeed");
    /* stub_handler_ok writes 0x7E, 0x00 */
    zassert_equal(resp.data[0], 0x7EU, "Positive SID mismatch");
    zassert_equal(resp.length, 2U, "Response length mismatch");
}

/**
 * TC-SRV-PROC-009: request_count increments on each processed request.
 */
ZTEST(test_uds_server_process, test_request_counter)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");

    uds_msg_buf_t req = make_req(0x3EU, 0x00U);
    uds_msg_buf_t resp = {0};

    for (int i = 1; i <= 5; i++) {
        uds_server_process_request(&g_srv, &req, &resp);
        uint32_t count, neg;
        uds_server_get_counters(&g_srv, &count, &neg);
        zassert_equal(count, (uint32_t)i, "request_count must be %d", i);
    }
}

/**
 * TC-SRV-PROC-010: negative_response_count increments for each NRC.
 */
ZTEST(test_uds_server_process, test_negative_response_counter)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");

    uds_msg_buf_t req_bad = make_req(0xBBU, 0x00U);  /* Unknown SID */
    uds_msg_buf_t resp = {0};

    for (int i = 1; i <= 3; i++) {
        uds_server_process_request(&g_srv, &req_bad, &resp);
        uint32_t total, neg;
        uds_server_get_counters(&g_srv, &total, &neg);
        zassert_equal(neg, (uint32_t)i, "negative_response_count must be %d", i);
    }
}

/* =========================================================================
 * Test suite: uds_server_build_negative_response
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_build_nrc, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-NRC-001: NULL resp → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_build_nrc, test_null_resp)
{
    zassert_equal(uds_server_build_negative_response(0x22U, UDS_NRC_GENERAL_REJECT, NULL),
                  UDS_STATUS_ERR_NULL_PTR, "NULL resp must fail");
}

/**
 * TC-SRV-NRC-002: Verify complete NRC PDU encoding for NRC 0x10 (GeneralReject).
 *
 * Expected: [0x7F, SID, NRC], length = 3.
 */
ZTEST(test_uds_server_build_nrc, test_nrc_general_reject)
{
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_server_build_negative_response(0x10U, UDS_NRC_GENERAL_REJECT, &resp),
                  UDS_STATUS_OK, "build_negative_response must succeed");
    zassert_equal(resp.length, 3U, "NR length must be 3");
    zassert_equal(resp.data[0], 0x7FU, "Byte 0 must be 0x7F");
    zassert_equal(resp.data[1], 0x10U, "Byte 1 must be SID 0x10");
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_GENERAL_REJECT,
                  "Byte 2 must be NRC 0x10");
}

/**
 * TC-SRV-NRC-003: Verify NRC 0x35 (InvalidKey) for SID 0x27.
 */
ZTEST(test_uds_server_build_nrc, test_nrc_invalid_key)
{
    uds_msg_buf_t resp = {0};
    uds_server_build_negative_response(0x27U, UDS_NRC_INVALID_KEY, &resp);
    zassert_equal(resp.data[1], 0x27U, "SID must be 0x27");
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_INVALID_KEY, "NRC must be 0x35");
}

/**
 * TC-SRV-NRC-004: Verify NRC 0x36 (ExceededNumberOfAttempts) for SID 0x27.
 */
ZTEST(test_uds_server_build_nrc, test_nrc_exceeded_attempts)
{
    uds_msg_buf_t resp = {0};
    uds_server_build_negative_response(0x27U, UDS_NRC_EXCEEDED_NUM_OF_ATTEMPTS, &resp);
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_EXCEEDED_NUM_OF_ATTEMPTS,
                  "NRC must be 0x36");
}

/**
 * TC-SRV-NRC-005: Verify NRC 0x13 (IncorrectMsgLenOrFormat) for SID 0x22.
 */
ZTEST(test_uds_server_build_nrc, test_nrc_incorrect_msg_len)
{
    uds_msg_buf_t resp = {0};
    uds_server_build_negative_response(0x22U, UDS_NRC_INCORRECT_MSG_LEN_OR_FORMAT, &resp);
    zassert_equal(resp.data[2], (uint8_t)UDS_NRC_INCORRECT_MSG_LEN_OR_FORMAT,
                  "NRC must be 0x13");
}

/* =========================================================================
 * Test suite: uds_server_get_counters
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_get_counters, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-CTR-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_get_counters, test_null_ctx)
{
    uint32_t a, b;
    zassert_equal(uds_server_get_counters(NULL, &a, &b),
                  UDS_STATUS_ERR_NULL_PTR, "NULL ctx must fail");
}

/**
 * TC-SRV-CTR-002: NULL out_request_count → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_get_counters, test_null_count)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uint32_t neg;
    zassert_equal(uds_server_get_counters(&g_srv, NULL, &neg),
                  UDS_STATUS_ERR_NULL_PTR, "NULL count must fail");
}

/**
 * TC-SRV-CTR-003: Fresh server has both counters at 0.
 */
ZTEST(test_uds_server_get_counters, test_fresh_counters_zero)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init failed");
    uint32_t req_count, neg_count;
    zassert_equal(uds_server_get_counters(&g_srv, &req_count, &neg_count),
                  UDS_STATUS_OK, "get_counters must succeed");
    zassert_equal(req_count, 0U, "request_count must start at 0");
    zassert_equal(neg_count, 0U, "negative_response_count must start at 0");
}

/* =========================================================================
 * Test suite: uds_server_tick_1ms
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_tick, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-TICK-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_server_tick, test_null_ctx)
{
    zassert_equal(uds_server_tick_1ms(NULL), UDS_STATUS_ERR_NULL_PTR,
                  "NULL ctx must fail");
}

/**
 * TC-SRV-TICK-002: Not initialized → UDS_STATUS_ERR_NOT_INITIALIZED.
 */
ZTEST(test_uds_server_tick, test_not_initialized)
{
    uds_server_ctx_t srv;
    memset(&srv, 0, sizeof(srv));
    zassert_equal(uds_server_tick_1ms(&srv), UDS_STATUS_ERR_NOT_INITIALIZED,
                  "Tick before init must fail");
}

/**
 * TC-SRV-TICK-003: S3 timeout propagated through server tick.
 *
 * Uses 5-ms S3 timeout so the test runs quickly.
 */
ZTEST(test_uds_server_tick, test_s3_timeout_propagated)
{
    uds_session_ctx_t sess;
    uds_security_ctx_t sec;
    uds_server_ctx_t srv;
    memset(&sess, 0, sizeof(sess));
    memset(&sec,  0, sizeof(sec));
    memset(&srv,  0, sizeof(srv));

    /* 5-ms S3 timeout */
    uds_session_init(&sess, 5U);
    static const uds_security_cfg_t sec_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = stub_key_validate,
        .seed_generate_cb = stub_seed_gen,
    };
    uds_security_init(&sec, &sec_cfg);

    uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &sess,
        .security_ctx          = &sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&srv, &cfg), UDS_STATUS_OK, "init failed");

    /* Transition to EXTENDED to arm S3 timer */
    uds_session_transition(&sess, UDS_SESSION_EXTENDED);

    /* Tick until S3 fires */
    uds_status_t tick_rc = UDS_STATUS_OK;
    for (int i = 0; i <= 7; i++) {
        tick_rc = uds_server_tick_1ms(&srv);
        if (tick_rc != UDS_STATUS_OK) break;
    }
    zassert_equal(tick_rc, UDS_STATUS_ERR_SESSION_TIMEOUT,
                  "S3 timeout must propagate through server tick");
}

/**
 * TC-SRV-TICK-004: [SEC-S3-RESET-01] S3 timeout must reset SecurityAccess.
 *
 * Regression test for the 2026-08-31 validation campaign finding #2:
 * an S3 timeout forces the session back to DEFAULT exactly like an explicit
 * 0x10 DiagnosticSessionControl(default) request does — and that explicit
 * path always resets SecurityAccess (service_0x10.c). Before this fix,
 * uds_server_tick_1ms()'s S3-timeout branch did not, so a security level
 * unlocked before S3 expiry stayed unlocked after the forced return to
 * DEFAULT — recoverable by ANY tester (not necessarily the one that
 * unlocked it) simply re-entering a non-default session, no seed/key
 * exchange required.
 *
 * Uses 5-ms S3 timeout so the test runs quickly.
 */
ZTEST(test_uds_server_tick, test_s3_timeout_resets_security_unlock)
{
    uds_session_ctx_t sess;
    uds_security_ctx_t sec;
    uds_server_ctx_t srv;
    memset(&sess, 0, sizeof(sess));
    memset(&sec,  0, sizeof(sec));
    memset(&srv,  0, sizeof(srv));

    /* 5-ms S3 timeout */
    uds_session_init(&sess, 5U);
    static const uds_security_cfg_t sec_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = stub_key_validate,
        .seed_generate_cb = stub_seed_gen,
    };
    uds_security_init(&sec, &sec_cfg);

    uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &sess,
        .security_ctx          = &sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&srv, &cfg), UDS_STATUS_OK, "init failed");

    /* A real tester: enter EXTENDED, then complete a full seed/key exchange
     * at security level 1 (mirrors what service_0x27 does on the wire). */
    uds_session_transition(&sess, UDS_SESSION_EXTENDED);

    uint8_t seed[8] = {0};
    uint8_t seed_len = 0U;
    zassert_equal(uds_security_request_seed(&sec, 1U, seed, (uint8_t)sizeof(seed), &seed_len),
                  UDS_STATUS_OK, "request_seed failed");

    uint8_t key[4];
    for (uint8_t i = 0U; i < seed_len; i++) { key[i] = (uint8_t)(seed[i] ^ 0xAAU); }
    zassert_equal(uds_security_send_key(&sec, 2U, key, seed_len),
                  UDS_STATUS_OK, "send_key failed");

    bool unlocked = false;
    uds_security_is_unlocked(&sec, 1U, &unlocked);
    zassert_true(unlocked, "precondition: level 1 must be unlocked before S3 expiry");

    /* Tester goes silent. Tick the real server loop until S3 fires. */
    uds_status_t tick_rc = UDS_STATUS_OK;
    for (int i = 0; i <= 7; i++) {
        tick_rc = uds_server_tick_1ms(&srv);
        if (tick_rc != UDS_STATUS_OK) break;
    }
    zassert_equal(tick_rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "S3 must have expired");
    zassert_true(uds_session_is_default(&sess), "session must be back to DEFAULT");

    uds_security_is_unlocked(&sec, 1U, &unlocked);
    zassert_false(unlocked,
                  "[SEC-S3-RESET-01] SecurityAccess must be relocked when S3 "
                  "forces the session back to DEFAULT");

    /* A second, unauthenticated tester re-enters EXTENDED with no seed/key
     * exchange at all — must not inherit the first tester's unlock. */
    uds_session_transition(&sess, UDS_SESSION_EXTENDED);
    uds_security_is_unlocked(&sec, 1U, &unlocked);
    zassert_false(unlocked,
                  "a new tester re-entering a non-default session must not "
                  "inherit a security unlock that predates an S3 timeout");
}

/* =========================================================================
 * [EDS#197] Request source and session owner (decision ⬥A)
 *
 * Source 0 is CAN (the _ex() call), source 1 another transport. SID 0xFD is
 * the stub, allowed only outside the default session here, so it stands
 * for any extended-only request. S3 is 100 ms.
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_owner, NULL, NULL, NULL, NULL, NULL);

static const uds_service_entry_t g_owner_service_table[] = {
    { 0x10U, uds_service_0x10_handler, true },
    { 0x3EU, stub_handler_ok,          true },
    { 0xFDU, stub_handler_cfg,         true },
    { 0x22U, stub_handler_ok,          false },
};
static const uds_access_entry_t g_owner_access_table[] = {
    { 0x10U, UDS_ACL_SESSION_ALL,         0U, false },
    { 0x3EU, UDS_ACL_SESSION_ALL,         0U, false },
    { 0xFDU, UDS_ACL_SESSION_NON_DEFAULT, 0U, false },
    { 0x22U, UDS_ACL_SESSION_ALL,         0U, false },
};

#define SRC_CAN   (0U)
#define SRC_OTHER (1U)

static uds_msg_buf_t s_owner_resp;

/* n_services: how many rows of g_owner_service_table to register. 4 is all
 * of them; 3 leaves 0x22 (the last row) out. */
static void owner_setup_n(uint8_t n_services)
{
    uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_owner_service_table,
        .service_table_count   = n_services,
        .access_table          = g_owner_access_table,
        .access_table_count    = 4U,
    };
    ctx_init_all();
    memset(&g_sess, 0, sizeof(g_sess));
    uds_session_init(&g_sess, 100U);
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK, "init");
    g_stub_status  = UDS_STATUS_OK;
    g_stub_raw_nrc = 0U;
}

static void owner_setup(void)
{
    owner_setup_n(4U);
}

/* Send sid/sub from src; return the response's first byte, 0 if none,
 * 0xEE if the dispatch itself failed. */
static uint8_t owner_send(uint8_t sid, uint8_t sub, uds_addressing_t a, uint8_t src)
{
    uds_msg_buf_t req = make_req(sid, sub);

    memset(&s_owner_resp, 0, sizeof(s_owner_resp));
    if (uds_server_process_request_src(&g_srv, &req, &s_owner_resp, a, src) != UDS_STATUS_OK) {
        return 0xEEU;
    }
    return (s_owner_resp.length > 0U) ? s_owner_resp.data[0] : 0U;
}

static uds_session_type_t owner_session(void)
{
    uds_session_type_t t = UDS_SESSION_DEFAULT;
    (void)uds_session_get_active(&g_sess, &t);
    return t;
}

/** TC-SRV-OWN-001: while CAN owns the session, a physical request from
 *  another source gets 7F sid 21 and changes nothing. */
ZTEST(test_uds_server_owner, test_other_src_physical_gets_0x21)
{
    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");

    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "refused");
    zassert_equal(s_owner_resp.data[1], 0xFDU, "echoes the SID");
    zassert_equal(s_owner_resp.data[2], 0x21U, "NRC 0x21 busyRepeatRequest");
    /* 10 01 from the other source does not end the owner's session. */
    zassert_equal(owner_send(0x10U, 0x01U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "10 01");
    zassert_equal(s_owner_resp.data[2], 0x21U, "10 01 refused 0x21");
    zassert_equal(owner_session(), UDS_SESSION_EXTENDED, "session unchanged");
    /* The owner is still served. */
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), (uint8_t)(0xFDU + 0x40U),
                  "owner served");
}

/** TC-SRV-OWN-002: a functional request from another source gets no
 *  response at all, and changes nothing. */
ZTEST(test_uds_server_owner, test_other_src_functional_is_silent)
{
    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");

    zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), 0U, "3E 00");
    zassert_equal(owner_send(0x10U, 0x01U, UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), 0U, "10 01");
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), 0U, "FD");
    zassert_equal(owner_session(), UDS_SESSION_EXTENDED, "session unchanged");
}

/** TC-SRV-OWN-003: a refused request does not restart S3; the owner's does. */
ZTEST(test_uds_server_owner, test_refused_request_does_not_restart_s3)
{
    uint32_t ms;
    uds_status_t rc = UDS_STATUS_OK;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    for (ms = 0U; ms < 60U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    /* Physical and functional TesterPresent from the other source. */
    zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "3E 00");
    zassert_equal(owner_send(0x3EU, 0x80U, UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), 0U, "3E 80");
    for (ms = 60U; (ms < 100U) && (rc == UDS_STATUS_OK); ms++) {
        rc = uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "S3 expired on the owner's clock");
    zassert_equal(ms, 100U, "at 100 ms, not restarted at 60 ms");
    zassert_equal(owner_session(), UDS_SESSION_DEFAULT, "back to DEFAULT");

    /* Control: the owner's own TesterPresent does restart it. */
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    for (ms = 0U; ms < 60U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7EU, "owner 3E");
    for (ms = 60U; ms < 100U; ms++) {
        zassert_equal(uds_server_tick_1ms(&g_srv), UDS_STATUS_OK, "S3 restarted by the owner");
    }
}

/* Send a raw request from src; same return convention as owner_send(). */
static uint8_t owner_send_raw(const uint8_t *bytes, uint16_t n, uds_addressing_t a, uint8_t src)
{
    uds_msg_buf_t req;

    memset(&req, 0, sizeof(req));
    memcpy(req.data, bytes, n);
    req.length = n;
    memset(&s_owner_resp, 0, sizeof(s_owner_resp));
    if (uds_server_process_request_src(&g_srv, &req, &s_owner_resp, a, src) != UDS_STATUS_OK) {
        return 0xEEU;
    }
    return (s_owner_resp.length > 0U) ? s_owner_resp.data[0] : 0U;
}

/** TC-SRV-OWN-009: a physical `22 F1 86` from a source that does not own the
 *  session is answered with the active session, changes nothing and is
 *  counted [EDS#757]. */
ZTEST(test_uds_server_owner, test_non_owner_reads_active_session)
{
    static const uint8_t f186[] = { 0x22U, 0xF1U, 0x86U };
    uint32_t before;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    before = g_srv.request_count;

    zassert_equal(owner_send_raw(f186, 3U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x62U,
                  "22 F1 86 from the non-owner is served");
    zassert_equal(s_owner_resp.length, 4U, "62 F1 86 <session>");
    zassert_equal(s_owner_resp.data[1], 0xF1U, "DID high");
    zassert_equal(s_owner_resp.data[2], 0x86U, "DID low");
    zassert_equal(s_owner_resp.data[3], 0x03U, "extended session");
    zassert_equal(owner_session(), UDS_SESSION_EXTENDED, "session unchanged");
    zassert_equal(g_srv.request_count, before + 1U, "counted as a request");
    zassert_equal(g_srv.negative_response_count, 0U, "not a negative response");
}

/** TC-SRV-OWN-010: everything else from a non-owner stays 0x21: another DID,
 *  two DIDs, a longer request, and a functional F186 stays silent. */
ZTEST(test_uds_server_owner, test_non_owner_other_reads_stay_0x21)
{
    static const uint8_t other_did[] = { 0x22U, 0xF1U, 0x90U };
    static const uint8_t two_dids[]  = { 0x22U, 0xF1U, 0x86U, 0xF1U, 0x90U };
    static const uint8_t f186[]      = { 0x22U, 0xF1U, 0x86U };

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");

    zassert_equal(owner_send_raw(other_did, 3U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "F190");
    zassert_equal(s_owner_resp.data[2], 0x21U, "F190: 0x21");
    zassert_equal(owner_send_raw(two_dids, 5U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "two");
    zassert_equal(s_owner_resp.data[2], 0x21U, "two DIDs: 0x21");
    zassert_equal(owner_send_raw(f186, 3U, UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), 0U,
                  "functional F186 from a non-owner: no response");
}

/** TC-SRV-OWN-010b [EDS#795]: the F186 exception exists only when 0x22 is
 *  registered. Without it, `22 F1 86` from a non-owner is 0x21 like any other
 *  request (a mutant that dropped the 0x22 lookup survived the scoping
 *  sample). */
ZTEST(test_uds_server_owner, test_non_owner_f186_without_0x22_stays_0x21)
{
    static const uint8_t f186[] = { 0x22U, 0xF1U, 0x86U };

    owner_setup_n(3U);                                  /* 0x22 not registered */
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    zassert_equal(owner_send_raw(f186, 3U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU,
                  "no session answer without 0x22");
    zassert_equal(s_owner_resp.data[1], 0x22U, "7F 22");
    zassert_equal(s_owner_resp.data[2], 0x21U, "0x21: another source owns the session");
    zassert_equal(owner_session(), UDS_SESSION_EXTENDED, "session unchanged");
}

/** TC-SRV-OWN-011: a non-owner polling F186 every second does not keep the
 *  owner's session alive: S3 runs out on the owner's clock [EDS#757]. */
ZTEST(test_uds_server_owner, test_f186_poll_does_not_restart_s3)
{
    static const uint8_t f186[] = { 0x22U, 0xF1U, 0x86U };
    uint32_t ms;
    uds_status_t rc = UDS_STATUS_OK;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    for (ms = 0U; (ms < 100U) && (rc == UDS_STATUS_OK); ms++) {
        if ((ms % 20U) == 10U) {                      /* the "1 s" poll, scaled to S3 = 100 ms */
            zassert_equal(owner_send_raw(f186, 3U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x62U,
                          "poll served");
        }
        rc = uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "S3 expired");
    zassert_equal(ms, 100U, "at 100 ms: the polls did not restart it");
    zassert_equal(owner_session(), UDS_SESSION_DEFAULT, "back to DEFAULT");
}

/** TC-SRV-OWN-012: DoIP (source 1) owns the session; CAN (source 0) sends
 *  physical and functional requests, a service the server does not support
 *  and `22 F1 86`. None of them restarts S3 on the owner's clock [EDS#757].
 *  This held before the fix: the owner check returns ahead of the restart. */
ZTEST(test_uds_server_owner, test_cross_transport_does_not_restart_s3)
{
    static const uint8_t f186[] = { 0x22U, 0xF1U, 0x86U };
    uint32_t ms;
    uds_status_t rc = UDS_STATUS_OK;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x50U, "10 03 on DoIP");
    for (ms = 0U; (ms < 100U) && (rc == UDS_STATUS_OK); ms++) {
        if ((ms % 20U) == 10U) {
            zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "3E phys");
            zassert_equal(owner_send(0x3EU, 0x80U, UDS_ADDRESSING_FUNCTIONAL, SRC_CAN), 0U, "3E func");
            zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "FD");
            zassert_equal(owner_send(0xBAU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "unsupported");
            zassert_equal(s_owner_resp.data[2], 0x21U, "0x21, not 0x11: the owner is DoIP");
            zassert_equal(owner_send_raw(f186, 3U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x62U, "F186");
        }
        rc = uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "S3 expired");
    zassert_equal(ms, 100U, "at 100 ms: CAN did not restart DoIP's S3");
}

/** TC-SRV-OWN-013: the owner's request for a service the server does not
 *  support restarts S3 (ISO 14229-2 Table 6); a non-owner's does not
 *  [EDS#790]. */
ZTEST(test_uds_server_owner, test_unsupported_service_restarts_s3_for_owner_only)
{
    uint32_t ms;
    uds_status_t rc = UDS_STATUS_OK;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    for (ms = 0U; ms < 60U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(owner_send(0xBAU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "owner, unsupported");
    zassert_equal(s_owner_resp.data[2], 0x11U, "NRC 0x11");
    for (ms = 60U; ms < 100U; ms++) {
        zassert_equal(uds_server_tick_1ms(&g_srv), UDS_STATUS_OK, "S3 restarted by the owner's 0x11");
    }

    /* Control: the same request from the other source restarts nothing. */
    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    for (ms = 0U; ms < 60U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(owner_send(0xBAU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "other, unsupported");
    zassert_equal(s_owner_resp.data[2], 0x21U, "NRC 0x21");
    for (ms = 60U; (ms < 100U) && (rc == UDS_STATUS_OK); ms++) {
        rc = uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "S3 expired");
    zassert_equal(ms, 100U, "at 100 ms");
}

/** TC-SRV-OWN-004: the owner's 10 01, and an S3 timeout, free the session
 *  for the next source that leaves DEFAULT. */
ZTEST(test_uds_server_owner, test_owner_released_by_10_01_and_s3)
{
    uint32_t ms;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "CAN 10 03");
    zassert_equal(owner_send(0x10U, 0x01U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "CAN 10 01");
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x50U, "other 10 03");
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "CAN refused");
    zassert_equal(s_owner_resp.data[2], 0x21U, "0x21");

    for (ms = 0U; ms < 100U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(owner_session(), UDS_SESSION_DEFAULT, "S3 expired");
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "CAN again");
}

/** TC-SRV-OWN-005: uds_server_end_session() ends only the caller's session
 *  (decision ⬥B for a transport's disconnect). */
ZTEST(test_uds_server_owner, test_end_session_only_by_owner)
{
    owner_setup();
    zassert_false(uds_server_end_session(NULL, SRC_CAN), "NULL");
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    zassert_false(uds_server_end_session(&g_srv, SRC_OTHER), "not the owner");
    zassert_equal(owner_session(), UDS_SESSION_EXTENDED, "kept");
    zassert_true(uds_server_end_session(&g_srv, SRC_CAN), "owner");
    zassert_equal(owner_session(), UDS_SESSION_DEFAULT, "ended");
}

/** TC-SRV-OWN-006: a non-default session no request opened (the
 *  application's own transition) has no owner and serves every source. */
ZTEST(test_uds_server_owner, test_unowned_session_serves_every_src)
{
    owner_setup();
    zassert_equal(uds_session_transition(&g_sess, UDS_SESSION_EXTENDED), UDS_STATUS_OK, "app");
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), (uint8_t)(0xFDU + 0x40U), "CAN");
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), (uint8_t)(0xFDU + 0x40U),
                  "other");
    zassert_true(uds_server_end_session(&g_srv, SRC_OTHER), "anyone may end it");
}

static uint32_t s_owner_changes;

static void owner_count_change(uds_session_type_t old_s, uds_session_type_t new_s)
{
    (void)old_s;
    (void)new_s;
    s_owner_changes++;
}

/** TC-SRV-OWN-008: one session end, one notification. S3 ends the
 *  session, then the owner's transport disconnects: the disconnect finds
 *  DEFAULT and tells the application nothing (it used to notify DEFAULT ->
 *  DEFAULT). 10 01 in DEFAULT still notifies, as a re-entered session. */
ZTEST(test_uds_server_owner, test_s3_then_end_session_notifies_once)
{
    uint32_t ms;

    owner_setup();
    (void)uds_session_register_change_cb(&g_sess, owner_count_change);
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x50U, "10 03");
    s_owner_changes = 0U;
    for (ms = 0U; ms < 100U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    zassert_equal(s_owner_changes, 1U, "S3");
    zassert_true(uds_server_end_session(&g_srv, SRC_OTHER), "disconnect");
    zassert_equal(s_owner_changes, 1U, "the disconnect ended nothing");
    zassert_equal(owner_session(), UDS_SESSION_DEFAULT, "default");

    zassert_equal(owner_send(0x10U, 0x01U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 01");
    zassert_equal(s_owner_changes, 2U, "10 01 in DEFAULT notifies once");
    (void)uds_session_register_change_cb(&g_sess, NULL);
}

/** TC-SRV-OWN-007: UDS_SERVER_SRC_NONE is not a source; _ex() is source 0. */
ZTEST(test_uds_server_owner, test_src_none_rejected_and_ex_is_src_0)
{
    uds_msg_buf_t req = make_req(0x10U, 0x03U);

    owner_setup();
    zassert_equal(uds_server_process_request_src(&g_srv, &req, &s_owner_resp,
                                                 UDS_ADDRESSING_PHYSICAL,
                                                 (uint8_t)UDS_SERVER_SRC_NONE),
                  UDS_STATUS_ERR_INVALID_PARAM, "SRC_NONE");
    zassert_equal(uds_server_process_request_ex(&g_srv, &req, &s_owner_resp,
                                                UDS_ADDRESSING_PHYSICAL), UDS_STATUS_OK, "_ex");
    zassert_equal(uds_server_request_src(&g_srv), (uint8_t)UDS_SERVER_SRC_DEFAULT, "src 0");
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU,
                  "_ex() owns as source 0");
}

/* =========================================================================
 * [EDS#444] Functional addressing: ISO 14229-1:2026 §7.7.1, Table 4
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_functional, NULL, NULL, NULL, NULL, NULL);

static uds_msg_buf_t s_func_resp;

static void func_setup(uds_status_t st, uint8_t raw_nrc)
{
    ctx_init_all();
    zassert_equal(srv_init_with_table(), UDS_STATUS_OK, "init");
    g_stub_status  = st;
    g_stub_raw_nrc = raw_nrc;
    memset(&s_func_resp, 0, sizeof(s_func_resp));
}

static uint16_t func_resp_len(uint8_t sid, uint8_t sub, uds_addressing_t a)
{
    uds_msg_buf_t req = make_req(sid, sub);
    (void)uds_server_process_request_ex(&g_srv, &req, &s_func_resp, a);
    return s_func_resp.length;
}

/** TC-SRV-FUNC-001: the five NRCs are not sent to a functional request,
 *  and are sent to a physical one. */
ZTEST(test_uds_server_functional, test_five_nrcs_suppressed)
{
    static const uds_status_t st[] = {
        UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP,                /* 0x12 */
        UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,               /* 0x31 */
        UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED_IN_SESSION,   /* 0x7F */
    };
    for (uint8_t i = 0U; i < 3U; i++) {
        func_setup(st[i], 0U);
        zassert_equal(func_resp_len(0xFDU, 0x01U, UDS_ADDRESSING_FUNCTIONAL), 0U,
                      "status %u: NRC must not be sent (functional)", i);
        func_setup(st[i], 0U);
        zassert_equal(func_resp_len(0xFDU, 0x01U, UDS_ADDRESSING_PHYSICAL), 3U,
                      "status %u: NRC must be sent (physical)", i);
    }

    func_setup(UDS_STATUS_OK, (uint8_t)UDS_NRC_SUBFUNCTION_NOT_SUPPORTED_IN_ACTIVE_SESSION);
    zassert_equal(func_resp_len(0xFDU, 0x01U, UDS_ADDRESSING_FUNCTIONAL), 0U,
                  "0x7E must not be sent (functional)");

    /* 0x11: SID with no handler. */
    func_setup(UDS_STATUS_OK, 0U);
    zassert_equal(func_resp_len(0xA5U, 0x01U, UDS_ADDRESSING_FUNCTIONAL), 0U,
                  "0x11 must not be sent (functional)");
    func_setup(UDS_STATUS_OK, 0U);
    zassert_equal(func_resp_len(0xA5U, 0x01U, UDS_ADDRESSING_PHYSICAL), 3U,
                  "0x11 must be sent (physical)");
}

/** TC-SRV-FUNC-002: other NRCs (0x13, 0x22) are still sent to a functional
 *  request, even with the suppress bit set (Table 4). */
ZTEST(test_uds_server_functional, test_other_nrcs_still_sent)
{
    func_setup(UDS_STATUS_ERR_INVALID_PARAM, 0U);
    zassert_equal(func_resp_len(0xFDU, 0x81U, UDS_ADDRESSING_FUNCTIONAL), 3U,
                  "0x13 must be sent (functional, SPRMIB set)");
    zassert_equal(s_func_resp.data[2], (uint8_t)UDS_NRC_INCORRECT_MSG_LEN_OR_FORMAT, "NRC 0x13");

    func_setup(UDS_STATUS_ERR_CONDITIONS_NOT_MET, 0U);
    zassert_equal(func_resp_len(0xFDU, 0x01U, UDS_ADDRESSING_FUNCTIONAL), 3U,
                  "0x22 must be sent (functional)");
}

/** TC-SRV-FUNC-003: positive responses are unaffected: sent without the
 *  suppress bit, suppressed with it. */
ZTEST(test_uds_server_functional, test_positive_unaffected)
{
    func_setup(UDS_STATUS_OK, 0U);
    zassert_equal(func_resp_len(0xFDU, 0x01U, UDS_ADDRESSING_FUNCTIONAL), 1U,
                  "positive response sent (functional)");
    func_setup(UDS_STATUS_OK, 0U);
    zassert_equal(func_resp_len(0xFDU, 0x81U, UDS_ADDRESSING_FUNCTIONAL), 0U,
                  "positive response suppressed by SPRMIB (functional)");
}

/* =========================================================================
 * AUTO-GENERATED: run_all_tests — wires ZTEST functions into Unity runner
 * ========================================================================= */


/* =========================================================================
 * Test suite: uds_server_timing (REQ-TIMING-001, REQ-TIMING-002)
 *
 * Verifies that:
 *   - p2_server_max_ms and p2_star_server_max_ms are stored and accessible
 *     from the server config after init (REQ-TIMING-001)
 *   - uds_server_build_negative_response correctly produces NRC 0x78
 *     (requestCorrectlyReceivedResponsePending) for the response-pending
 *     mechanism (REQ-TIMING-002)
 *   - Zero p2_server_max_ms is accepted (caller responsible for timing)
 *   - p2_star_server_max_ms >= p2_server_max_ms is the expected config
 *
 * Design note: ISO 14229-1 S7.2 assigns P2Server_max enforcement to the
 * integration layer, not the server dispatcher. uds_server.c stores the
 * configured values in cfg for the integration layer to consume. These
 * tests verify storage and NRC 0x78 mechanism correctness.
 *
 * TRACEABILITY: REQ-TIMING-001, REQ-TIMING-002
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_timing, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SRV-TIMING-001: p2_server_max_ms stored correctly after init.
 *
 * REQ-TIMING-001: p2_server_max_ms shall be configurable at init time
 * and readable from the server context by the integration layer.
 */
ZTEST(test_uds_server_timing, test_p2_server_max_stored)
{
    ctx_init_all();

    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 50U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK,
                  "Init must succeed");
    zassert_equal(g_srv.cfg.p2_server_max_ms, 50U,
                  "p2_server_max_ms must be stored correctly");
}

/**
 * TC-SRV-TIMING-002: p2_star_server_max_ms stored correctly after init.
 *
 * REQ-TIMING-001: p2_star_server_max_ms shall be configurable at init
 * time and readable from the server context by the integration layer.
 */
ZTEST(test_uds_server_timing, test_p2_star_server_max_stored)
{
    ctx_init_all();

    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 2000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK,
                  "Init must succeed");
    zassert_equal(g_srv.cfg.p2_star_server_max_ms, 2000U,
                  "p2_star_server_max_ms must be stored correctly");
}

/**
 * TC-SRV-TIMING-003: Both timing values survive init with ISO 14229-1
 * Table 4 default values. Verify p2_star >= p2 invariant holds.
 *
 * REQ-TIMING-001: ISO defaults are p2=50ms, p2_star=5000ms.
 */
ZTEST(test_uds_server_timing, test_p2_iso_default_values_stored)
{
    ctx_init_all();

    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 50U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK,
                  "Init with ISO defaults must succeed");
    zassert_equal(g_srv.cfg.p2_server_max_ms, 50U,
                  "p2_server_max_ms ISO default must be stored");
    zassert_equal(g_srv.cfg.p2_star_server_max_ms, 5000U,
                  "p2_star_server_max_ms ISO default must be stored");
    zassert_true(g_srv.cfg.p2_star_server_max_ms >= g_srv.cfg.p2_server_max_ms,
                 "p2_star_server_max_ms must be >= p2_server_max_ms");
}

/**
 * TC-SRV-TIMING-004: build_negative_response produces correct NRC 0x78 PDU.
 *
 * REQ-TIMING-002: When a service cannot respond within P2Server_max, the
 * integration layer transmits NRC 0x78
 * (requestCorrectlyReceivedResponsePending). Verify the PDU is correctly
 * encoded: 0x7F <SID> 0x78.
 */
ZTEST(test_uds_server_timing, test_nrc_0x78_response_pending_encoding)
{
    uds_msg_buf_t resp;
    memset(&resp, 0, sizeof(resp));

    zassert_equal(
        uds_server_build_negative_response(
            0x22U,
            UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING,
            &resp),
        UDS_STATUS_OK,
        "build_negative_response for NRC 0x78 must succeed");
    zassert_equal(resp.length, 3U,   "NRC 0x78 PDU must be 3 bytes");
    zassert_equal(resp.data[0], 0x7FU, "Byte 0: negative response SID");
    zassert_equal(resp.data[1], 0x22U, "Byte 1: request SID (0x22)");
    zassert_equal(resp.data[2], 0x78U, "Byte 2: NRC 0x78");
}

/**
 * TC-SRV-TIMING-005: NRC 0x78 encoding for WriteDataByIdentifier (0x2E).
 *
 * REQ-TIMING-002: Write services may need response-pending when DID
 * callbacks perform slow NVM writes.
 */
ZTEST(test_uds_server_timing, test_nrc_0x78_for_write_service)
{
    uds_msg_buf_t resp;
    memset(&resp, 0, sizeof(resp));

    zassert_equal(
        uds_server_build_negative_response(
            0x2EU,
            UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING,
            &resp),
        UDS_STATUS_OK,
        "build_negative_response for 0x2E NRC 0x78 must succeed");
    zassert_equal(resp.data[0], 0x7FU, "Must be NRC frame");
    zassert_equal(resp.data[1], 0x2EU, "SID must be 0x2E");
    zassert_equal(resp.data[2], 0x78U, "NRC must be 0x78");
}

/**
 * TC-SRV-TIMING-006: NRC 0x78 encoding for RequestDownload (0x34).
 *
 * REQ-TIMING-002: DFU flash erase operations commonly exceed P2Server_max.
 * Verify NRC 0x78 is correctly encoded for SID 0x34.
 */
ZTEST(test_uds_server_timing, test_nrc_0x78_for_download_service)
{
    uds_msg_buf_t resp;
    memset(&resp, 0, sizeof(resp));

    zassert_equal(
        uds_server_build_negative_response(
            0x34U,
            UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING,
            &resp),
        UDS_STATUS_OK,
        "build_negative_response for 0x34 NRC 0x78 must succeed");
    zassert_equal(resp.data[0], 0x7FU, "Must be NRC frame");
    zassert_equal(resp.data[1], 0x34U, "SID must be 0x34");
    zassert_equal(resp.data[2], 0x78U, "NRC must be 0x78");
}

/**
 * TC-SRV-TIMING-007: p2_server_max_ms = 0 is accepted.
 *
 * REQ-TIMING-001: The server does not enforce P2Server_max internally.
 * Zero is a valid value for CI/simulator builds where timing is not
 * enforced by the integration layer.
 */
ZTEST(test_uds_server_timing, test_p2_zero_accepted)
{
    ctx_init_all();

    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 0U,
        .p2_star_server_max_ms = 0U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK,
                  "Zero timing values must be accepted");
    zassert_equal(g_srv.cfg.p2_server_max_ms, 0U,
                  "Zero p2_server_max_ms must be stored");
}

/**
 * TC-SRV-TIMING-008: Normal dispatch succeeds when timing config is set.
 *
 * REQ-TIMING-001: Timing fields are informational for the integration
 * layer and must not affect normal service dispatch behaviour.
 */
ZTEST(test_uds_server_timing, test_timing_config_does_not_affect_dispatch)
{
    ctx_init_all();

    static const uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 50U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_test_service_table,
        .service_table_count   = (uint8_t)TEST_SVC_TABLE_COUNT,
    };
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK,
                  "Init must succeed");

    uds_msg_buf_t req  = make_req(0x3EU, 0x00U);
    uds_msg_buf_t resp = {0};

    zassert_equal(uds_server_process_request(&g_srv, &req, &resp),
                  UDS_STATUS_OK,
                  "Dispatch must succeed with timing config set");
    zassert_equal(resp.data[0], 0x7EU,
                  "TesterPresent stub response byte must be 0x7E");
}

extern void test_uds_server_init__test_null_ctx(void);
extern void test_uds_server_init__test_null_cfg(void);
extern void test_uds_server_init__test_null_session_ctx(void);
extern void test_uds_server_init__test_null_security_ctx(void);
extern void test_uds_server_init__test_too_many_handlers(void);
extern void test_uds_server_init__test_happy_path(void);
extern void test_uds_server_init__test_double_init(void);
extern void test_uds_server_process__test_null_ctx(void);
extern void test_uds_server_process__test_null_req(void);
extern void test_uds_server_process__test_null_resp(void);
extern void test_uds_server_process__test_not_initialised(void);
extern void test_uds_server_process__test_zero_length_request(void);
extern void test_uds_server_process__test_unknown_sid_returns_nrc(void);
extern void test_uds_server_process__test_handler_error_returns_nrc_22(void);
extern void test_uds_server_process__test_successful_dispatch(void);
extern void test_uds_server_process__test_request_counter(void);
extern void test_uds_server_process__test_negative_response_counter(void);
extern void test_uds_server_build_nrc__test_null_resp(void);
extern void test_uds_server_build_nrc__test_nrc_general_reject(void);
extern void test_uds_server_build_nrc__test_nrc_invalid_key(void);
extern void test_uds_server_build_nrc__test_nrc_exceeded_attempts(void);
extern void test_uds_server_build_nrc__test_nrc_incorrect_msg_len(void);
extern void test_uds_server_get_counters__test_null_ctx(void);
extern void test_uds_server_get_counters__test_null_count(void);
extern void test_uds_server_get_counters__test_fresh_counters_zero(void);
extern void test_uds_server_tick__test_null_ctx(void);
extern void test_uds_server_tick__test_not_initialized(void);
extern void test_uds_server_tick__test_s3_timeout_propagated(void);
extern void test_uds_server_tick__test_s3_timeout_resets_security_unlock(void);

extern void test_uds_server_timing__test_p2_server_max_stored(void);
extern void test_uds_server_timing__test_p2_star_server_max_stored(void);
extern void test_uds_server_timing__test_p2_iso_default_values_stored(void);
extern void test_uds_server_timing__test_nrc_0x78_response_pending_encoding(void);
extern void test_uds_server_timing__test_nrc_0x78_for_write_service(void);
extern void test_uds_server_timing__test_nrc_0x78_for_download_service(void);
extern void test_uds_server_timing__test_p2_zero_accepted(void);
extern void test_uds_server_timing__test_timing_config_does_not_affect_dispatch(void);
extern void test_uds_server_functional__test_five_nrcs_suppressed(void);
extern void test_uds_server_functional__test_other_nrcs_still_sent(void);
extern void test_uds_server_functional__test_positive_unaffected(void);
extern void test_uds_server_owner__test_other_src_physical_gets_0x21(void);
extern void test_uds_server_owner__test_non_owner_reads_active_session(void);
extern void test_uds_server_owner__test_non_owner_other_reads_stay_0x21(void);
extern void test_uds_server_owner__test_non_owner_f186_without_0x22_stays_0x21(void);
extern void test_uds_server_owner__test_f186_poll_does_not_restart_s3(void);
extern void test_uds_server_owner__test_cross_transport_does_not_restart_s3(void);
extern void test_uds_server_owner__test_unsupported_service_restarts_s3_for_owner_only(void);
extern void test_uds_server_owner__test_other_src_functional_is_silent(void);
extern void test_uds_server_owner__test_refused_request_does_not_restart_s3(void);
extern void test_uds_server_owner__test_owner_released_by_10_01_and_s3(void);
extern void test_uds_server_owner__test_end_session_only_by_owner(void);
extern void test_uds_server_owner__test_unowned_session_serves_every_src(void);
extern void test_uds_server_owner__test_src_none_rejected_and_ex_is_src_0(void);

/* =========================================================================
 * Survivor tests (weekly Mull run, E2): server init state, counters, ownership
 * edges and the tick paths
 * ========================================================================= */

ZTEST_SUITE(test_uds_server_state, NULL, NULL, NULL, NULL, NULL);

static uint32_t neg_count(void)
{
    uint32_t req = 0U;
    uint32_t neg = 0U;
    (void)uds_server_get_counters(&g_srv, &req, &neg);
    return neg;
}

ZTEST(test_uds_server_state, test_init_sets_every_field_and_clears_io_control)
{
    uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_owner_service_table,
        .service_table_count   = 4U,
        .access_table          = g_owner_access_table,
        .access_table_count    = 4U,
    };

    ctx_init_all();
    (void)uds_io_control_set(0xA001U);
    zassert_equal(uds_io_control_count(), 1U, "something is under control before init");
    memset(&g_srv, 0xFF, sizeof(g_srv));
    g_srv.initialized = false;
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK, "");
    zassert_equal(g_srv.request_count, 0U, "");
    zassert_equal(g_srv.negative_response_count, 0U, "");
    zassert_equal(g_srv.rx_addressing, UDS_ADDRESSING_PHYSICAL, "");
    zassert_equal(g_srv.rx_src, (uint8_t)UDS_SERVER_SRC_DEFAULT, "");
    zassert_equal(g_srv.session_owner, (uint8_t)UDS_SERVER_SRC_NONE, "");
    zassert_equal(g_srv.pending_src, (uint8_t)UDS_SERVER_SRC_NONE, "");
    zassert_false(g_srv.pending.active, "");
    zassert_equal(g_srv.tx_buf.length, 0U, "");
    zassert_equal(uds_io_control_count(), 0U, "init hands nothing back, it forgets (EDS#654)");
}

/* Each negative response counts once. */
ZTEST(test_uds_server_state, test_each_negative_response_counts_once)
{
    owner_setup();
    uint32_t n = neg_count();

    /* unsupported SID */
    zassert_equal(owner_send(0x77U, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "");
    zassert_equal(neg_count(), n + 1U, "unsupported service");

    /* refused by the access table: 0xFD is not allowed in the default session */
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "");
    zassert_equal(neg_count(), n + 2U, "access table refusal");

    /* handler failure */
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    g_stub_status = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7FU, "");
    g_stub_status = UDS_STATUS_OK;
    zassert_equal(neg_count(), n + 3U, "handler failure");

    /* another source, physical: busy */
    zassert_equal(owner_send(0xFDU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7FU, "");
    zassert_equal(neg_count(), n + 4U, "busy for another source");
}

/* A functional request from another source gets a response of length 0, whatever was in resp. */
ZTEST(test_uds_server_state, test_other_src_functional_response_length_is_zero)
{
    uds_msg_buf_t req = make_req(0xFDU, 0x00U);
    uds_msg_buf_t resp;

    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    memset(&resp, 0, sizeof(resp));
    resp.length = 9U;
    zassert_equal(uds_server_process_request_src(&g_srv, &req, &resp,
                  UDS_ADDRESSING_FUNCTIONAL, SRC_OTHER), UDS_STATUS_OK, "");
    zassert_equal(resp.length, 0U, "no response");
}

/* A request that leaves the session in DEFAULT does not make its source the owner. */
ZTEST(test_uds_server_state, test_default_session_request_sets_no_owner)
{
    owner_setup();
    zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x7EU, "");
    zassert_equal(g_srv.session_owner, (uint8_t)UDS_SERVER_SRC_NONE, "no owner in DEFAULT");
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x50U, "");
    zassert_equal(g_srv.session_owner, (uint8_t)SRC_OTHER, "the source that left DEFAULT owns it");
}

/* The application put the session back to DEFAULT: the owner is forgotten. */
ZTEST(test_uds_server_state, test_owner_forgotten_when_the_application_returns_to_default)
{
    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    zassert_equal(uds_session_transition(&g_sess, UDS_SESSION_DEFAULT), UDS_STATUS_OK, "");
    zassert_equal(owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER), 0x7EU,
                  "served, not busy");
    zassert_equal(g_srv.session_owner, (uint8_t)UDS_SERVER_SRC_NONE, "");
}

/* A session that cannot be read counts as DEFAULT: the owner is forgotten, not enforced. */
ZTEST(test_uds_server_state, test_unreadable_session_counts_as_default_for_ownership)
{
    owner_setup();
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    g_sess.initialized = false;
    (void)owner_send(0x3EU, 0x00U, UDS_ADDRESSING_PHYSICAL, SRC_OTHER);
    zassert_equal(g_srv.session_owner, (uint8_t)UDS_SERVER_SRC_NONE,
                  "an unreadable session is DEFAULT: nothing is owned");
}

/* The security tick runs on the tick that ends the session too. */
ZTEST(test_uds_server_state, test_security_tick_runs_when_s3_times_out)
{
    uds_status_t rc = UDS_STATUS_OK;
    uint32_t     ticks = 0U;

    owner_setup();                       /* S3 is 100 ms */
    zassert_equal(owner_send(0x10U, 0x03U, UDS_ADDRESSING_PHYSICAL, SRC_CAN), 0x50U, "10 03");
    g_sec.locked_out       = true;
    g_sec.lockout_timer_ms = 1000U;
    while ((rc == UDS_STATUS_OK) && (ticks < 200U)) {
        rc = uds_server_tick_1ms(&g_srv);
        ticks++;
    }
    zassert_equal(rc, UDS_STATUS_ERR_SESSION_TIMEOUT, "");
    zassert_equal(g_sec.lockout_timer_ms, 1000U - ticks,
                  "the lockout counted down on every tick, the timeout tick included");
}

ZTEST(test_uds_server_state, test_tick_reports_a_security_tick_failure)
{
    owner_setup();
    g_sec.initialized = false;
    zassert_equal(uds_server_tick_1ms(&g_srv), UDS_STATUS_ERR_NOT_INITIALIZED, "");
}


extern void test_uds_server_state__test_init_sets_every_field_and_clears_io_control(void);
extern void test_uds_server_state__test_each_negative_response_counts_once(void);
extern void test_uds_server_state__test_other_src_functional_response_length_is_zero(void);
extern void test_uds_server_state__test_default_session_request_sets_no_owner(void);
extern void test_uds_server_state__test_owner_forgotten_when_the_application_returns_to_default(void);
extern void test_uds_server_state__test_unreadable_session_counts_as_default_for_ownership(void);
extern void test_uds_server_state__test_security_tick_runs_when_s3_times_out(void);
extern void test_uds_server_state__test_tick_reports_a_security_tick_failure(void);

/* A request of exactly UDS_MAX_PAYLOAD_LEN bytes is processed; one more is refused. */
ZTEST(test_uds_server_state, test_request_length_bound)
{
    uds_msg_buf_t req = make_req(0x3EU, 0x00U);
    uds_msg_buf_t resp;

    owner_setup();
    memset(&resp, 0, sizeof(resp));
    req.length = (uint16_t)UDS_MAX_PAYLOAD_LEN;
    zassert_equal(uds_server_process_request(&g_srv, &req, &resp), UDS_STATUS_OK,
                  "the maximum length is accepted");
    req.length = (uint16_t)(UDS_MAX_PAYLOAD_LEN + 1U);
    zassert_equal(uds_server_process_request(&g_srv, &req, &resp), UDS_STATUS_ERR_BUFFER_OVERFLOW,
                  "one byte more is refused");
}


extern void test_uds_server_state__test_request_length_bound(void);

/* The configured access table is used only up to its count; a service not in it is refused with
 * 7F sid 7F (not 0x33), and a table pointer with count 0 means the built-in table. */
ZTEST(test_uds_server_state, test_access_table_count_is_honoured)
{
    static const uds_service_entry_t services[] = {
        { 0x3EU, stub_handler_ok,  true },
        { 0xFDU, stub_handler_cfg, true },
    };
    /* Row 1 (0xFD) lies beyond the count of 1 and must not be seen. */
    static const uds_access_entry_t table[] = {
        { 0x3EU, UDS_ACL_SESSION_ALL, 0U, false },
        { 0xFDU, UDS_ACL_SESSION_ALL, 0U, false },
    };
    uds_server_cfg_t cfg = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = services,
        .service_table_count   = 2U,
        .access_table          = table,
        .access_table_count    = 1U,
    };
    uds_msg_buf_t req = make_req(0xFDU, 0x00U);
    uds_msg_buf_t resp;

    ctx_init_all();
    g_stub_status  = UDS_STATUS_OK;
    g_stub_raw_nrc = 0U;
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK, "");
    memset(&resp, 0, sizeof(resp));
    zassert_equal(uds_server_process_request(&g_srv, &req, &resp), UDS_STATUS_OK, "");
    zassert_equal(resp.length, 3U, "");
    zassert_equal(resp.data[0], 0x7FU, "refused");
    zassert_equal(resp.data[2], 0x7FU, "a service with no row: serviceNotSupportedInActiveSession");

    /* Count 0 with a table pointer: the built-in table applies, which has a row for 0x3E. */
    ctx_init_all();
    cfg.access_table_count = 0U;
    zassert_equal(uds_server_init(&g_srv, &cfg), UDS_STATUS_OK, "");
    req = make_req(0x3EU, 0x00U);
    memset(&resp, 0, sizeof(resp));
    zassert_equal(uds_server_process_request(&g_srv, &req, &resp), UDS_STATUS_OK, "");
    zassert_equal(resp.data[0], 0x7EU, "served under the built-in table");
}


extern void test_uds_server_state__test_access_table_count_is_honoured(void);

void run_all_tests(void)
{
    RUN_TEST(test_uds_server_init__test_null_ctx);
    RUN_TEST(test_uds_server_init__test_null_cfg);
    RUN_TEST(test_uds_server_init__test_null_session_ctx);
    RUN_TEST(test_uds_server_init__test_null_security_ctx);
    RUN_TEST(test_uds_server_init__test_too_many_handlers);
    RUN_TEST(test_uds_server_init__test_happy_path);
    RUN_TEST(test_uds_server_init__test_double_init);
    RUN_TEST(test_uds_server_process__test_null_ctx);
    RUN_TEST(test_uds_server_process__test_null_req);
    RUN_TEST(test_uds_server_process__test_null_resp);
    RUN_TEST(test_uds_server_process__test_not_initialised);
    RUN_TEST(test_uds_server_process__test_zero_length_request);
    RUN_TEST(test_uds_server_process__test_unknown_sid_returns_nrc);
    RUN_TEST(test_uds_server_process__test_handler_error_returns_nrc_22);
    RUN_TEST(test_uds_server_process__test_successful_dispatch);
    RUN_TEST(test_uds_server_process__test_request_counter);
    RUN_TEST(test_uds_server_process__test_negative_response_counter);
    RUN_TEST(test_uds_server_build_nrc__test_null_resp);
    RUN_TEST(test_uds_server_build_nrc__test_nrc_general_reject);
    RUN_TEST(test_uds_server_build_nrc__test_nrc_invalid_key);
    RUN_TEST(test_uds_server_build_nrc__test_nrc_exceeded_attempts);
    RUN_TEST(test_uds_server_build_nrc__test_nrc_incorrect_msg_len);
    RUN_TEST(test_uds_server_get_counters__test_null_ctx);
    RUN_TEST(test_uds_server_get_counters__test_null_count);
    RUN_TEST(test_uds_server_get_counters__test_fresh_counters_zero);
    RUN_TEST(test_uds_server_tick__test_null_ctx);
    RUN_TEST(test_uds_server_tick__test_not_initialized);
    RUN_TEST(test_uds_server_tick__test_s3_timeout_propagated);
    RUN_TEST(test_uds_server_tick__test_s3_timeout_resets_security_unlock);
    RUN_TEST(test_uds_server_timing__test_p2_server_max_stored);
    RUN_TEST(test_uds_server_timing__test_p2_star_server_max_stored);
    RUN_TEST(test_uds_server_timing__test_p2_iso_default_values_stored);
    RUN_TEST(test_uds_server_timing__test_nrc_0x78_response_pending_encoding);
    RUN_TEST(test_uds_server_timing__test_nrc_0x78_for_write_service);
    RUN_TEST(test_uds_server_timing__test_nrc_0x78_for_download_service);
    RUN_TEST(test_uds_server_timing__test_p2_zero_accepted);
    RUN_TEST(test_uds_server_timing__test_timing_config_does_not_affect_dispatch);
    RUN_TEST(test_uds_server_functional__test_five_nrcs_suppressed);
    RUN_TEST(test_uds_server_functional__test_other_nrcs_still_sent);
    RUN_TEST(test_uds_server_functional__test_positive_unaffected);
    RUN_TEST(test_uds_server_owner__test_other_src_physical_gets_0x21);
    RUN_TEST(test_uds_server_owner__test_other_src_functional_is_silent);
    RUN_TEST(test_uds_server_owner__test_refused_request_does_not_restart_s3);
    RUN_TEST(test_uds_server_owner__test_owner_released_by_10_01_and_s3);
    RUN_TEST(test_uds_server_owner__test_end_session_only_by_owner);
    RUN_TEST(test_uds_server_owner__test_unowned_session_serves_every_src);
    RUN_TEST(test_uds_server_owner__test_src_none_rejected_and_ex_is_src_0);
    RUN_TEST(test_uds_server_owner__test_s3_then_end_session_notifies_once);
    RUN_TEST(test_uds_server_owner__test_non_owner_reads_active_session);
    RUN_TEST(test_uds_server_owner__test_non_owner_other_reads_stay_0x21);
    RUN_TEST(test_uds_server_owner__test_non_owner_f186_without_0x22_stays_0x21);
    RUN_TEST(test_uds_server_owner__test_f186_poll_does_not_restart_s3);
    RUN_TEST(test_uds_server_owner__test_cross_transport_does_not_restart_s3);
    RUN_TEST(test_uds_server_owner__test_unsupported_service_restarts_s3_for_owner_only);

    RUN_TEST(test_uds_server_state__test_init_sets_every_field_and_clears_io_control);
    RUN_TEST(test_uds_server_state__test_each_negative_response_counts_once);
    RUN_TEST(test_uds_server_state__test_other_src_functional_response_length_is_zero);
    RUN_TEST(test_uds_server_state__test_default_session_request_sets_no_owner);
    RUN_TEST(test_uds_server_state__test_owner_forgotten_when_the_application_returns_to_default);
    RUN_TEST(test_uds_server_state__test_unreadable_session_counts_as_default_for_ownership);
    RUN_TEST(test_uds_server_state__test_security_tick_runs_when_s3_times_out);
    RUN_TEST(test_uds_server_state__test_tick_reports_a_security_tick_failure);
    RUN_TEST(test_uds_server_state__test_request_length_bound);
    RUN_TEST(test_uds_server_state__test_access_table_count_is_honoured);
}
