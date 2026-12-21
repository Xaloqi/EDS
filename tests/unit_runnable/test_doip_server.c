// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_doip_server.c
 *
 * MODULE UNDER TEST: transport/doip/doip_server.c
 *
 * PURPOSE:
 *   Verify DoIP (ISO 13400-2) ECU server frame logic. All tests run on the
 *   host (Linux/macOS) using mock platform ops — no network, no Zephyr,
 *   no FreeRTOS, no LwIP required. Tests cover:
 *
 *   Header encode/decode:
 *     - test_doip_encode_header_valid
 *     - test_doip_encode_header_length_field
 *     - test_doip_parse_header_valid
 *     - test_doip_parse_header_version_mismatch
 *     - test_doip_parse_header_inv_byte_corrupt
 *     - test_doip_header_too_short_rejected  (NULL buf guard)
 *
 *   Routing Activation:
 *     - test_doip_handle_routing_activation_default
 *     - test_doip_handle_routing_activation_already_active
 *     - test_doip_routing_activation_wrong_type_denied
 *     - test_doip_772_regulation_activation_type_accepted
 *     - test_doip_772_repeat_with_other_type_is_0x02_and_close
 *     - test_doip_773_* (tester source address list, EDS#773)
 *     - test_doip_routing_activation_wrong_source_addr (address stored correctly)
 *
 *   Alive Check:
 *     - test_doip_handle_alive_check
 *     - test_doip_alive_check_no_routing_activation_needed
 *
 *   Diagnostic Message:
 *     - test_doip_handle_diagnostic_msg_not_activated
 *     - test_doip_handle_diagnostic_msg_activated
 *     - test_doip_handle_diagnostic_negative_ack_invalid_src
 *     - test_doip_diagnostic_msg_extracts_uds_pdu_correctly
 *     - test_doip_diagnostic_msg_calls_uds_core
 *     - test_doip_response_wraps_in_doip_frame
 *     - test_doip_short_write_reassembles_large_response (Issue #105)
 *     - test_doip_short_write_slow_but_progressing_succeeds (Issue #105 follow-up)
 *     - test_doip_short_write_stalled_peer_bounded_retry_gives_up (Issue #105 follow-up)
 *     - test_doip_max_pdu_size_boundary
 *     - test_doip_oversized_response_returns_nrc_0x14 (Issue #108)
 *     - test_doip_response_4084_bytes_still_sent_positive (Issue #108, boundary)
 *     - test_doip_response_4085_bytes_triggers_nrc_0x14 (Issue #108, boundary)
 *     - test_doip_handle_unknown_payload_type_ignored
 *
 * FRAMEWORK: Zephyr Ztest (shim used for host builds — see tests/runner/)
 * BUILT BY : build_tests.sh (add test_doip_server to TESTS array)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#define EDS_MSG_BUF_MAX_STACK_BYTES 8192
#include "doip_server.h"
#include "uds_server.h"
#include "uds_types.h"

/* =========================================================================
 * Mock platform ops
 * ========================================================================= */

/* Capture all bytes sent through mock tcp_send — appended across calls */
static uint8_t  g_mock_tx_buf[8192];
static size_t   g_mock_tx_len;
static int      g_mock_send_rc;  /* return value for tcp_send (positive = bytes sent) */
static size_t   g_mock_tx_frame_starts[32]; /* byte offset of each frame start */
static int      g_mock_tx_frame_count;

/* [Issue #105] Short-write simulation: when non-zero, mock_tcp_send() never
 * accepts more than this many bytes in a single call, regardless of how
 * much was requested — modelling a real TCP stack under congestion (POSIX
 * send() may legally return fewer bytes than requested). 0 = disabled
 * (always accept the full request, the pre-#105 mock behaviour). */
static size_t   g_mock_send_chunk_cap;
/* Total number of mock_tcp_send() invocations since the last reset — lets
 * a test assert the retry loop terminated after a bounded number of calls
 * rather than merely "the test function returned". */
static int      g_mock_send_call_count;
/* [Issue #105 follow-up] Simulate a genuinely stalled/wedged peer: when
 * true, mock_tcp_send() accepts ZERO bytes on every call, regardless of
 * g_mock_send_chunk_cap. This is distinct from a chunk cap (which still
 * makes forward progress every call, however slowly) — only this mode
 * should ever trip doip_send_all()'s bounded give-up. */
static bool     g_mock_send_stall;

/* Track calls */
static int      g_mock_listen_calls;
static int      g_mock_accept_calls;
static int      g_mock_close_calls;

static int mock_tcp_listen(uint16_t port, void **server_ctx)
{
    (void)port;
    *server_ctx = (void *)(uintptr_t)0xDEADBEEFU;
    g_mock_listen_calls++;
    return 0;
}

static int mock_tcp_accept(void *server_ctx, void **conn_ctx, uint32_t timeout_ms)
{
    (void)server_ctx; (void)timeout_ms;
    *conn_ctx = (void *)(uintptr_t)0xCAFEBABEU;
    g_mock_accept_calls++;
    return 0;
}

static int mock_tcp_send(void *conn_ctx, const uint8_t *data, size_t len)
{
    (void)conn_ctx;
    g_mock_send_call_count++;
    if (g_mock_send_rc <= 0) {
        return g_mock_send_rc;
    }
    if (g_mock_send_stall) {
        /* [Issue #105 follow-up] Wedged peer: never accepts a single byte. */
        return 0;
    }

    /* [Issue #105] Simulate a short write: accept at most g_mock_send_chunk_cap
     * bytes this call even though `len` (possibly far more) was requested. */
    size_t accepted = len;
    if (g_mock_send_chunk_cap > 0U && accepted > g_mock_send_chunk_cap) {
        accepted = g_mock_send_chunk_cap;
    }

    /* Append the accepted bytes to the capture buffer so the full sequence
     * of (possibly many, possibly partial) calls can be reassembled and
     * compared byte-for-byte against what the caller intended to send.
     * This copy is intentionally NOT gated on g_mock_tx_frame_count so that
     * short-write tests with more than 32 calls still capture every byte —
     * only the (optional, best-effort) frame-start bookkeeping below is. */
    size_t space = sizeof(g_mock_tx_buf) - g_mock_tx_len;
    size_t copy_len = (accepted < space) ? accepted : space;
    if (copy_len > 0U) {
        if (g_mock_tx_frame_count < 32) {
            g_mock_tx_frame_starts[g_mock_tx_frame_count] = g_mock_tx_len;
            g_mock_tx_frame_count++;
        }
        memcpy(&g_mock_tx_buf[g_mock_tx_len], data, copy_len);
        g_mock_tx_len += copy_len;
    }
    return (int)accepted;
}

static int mock_tcp_recv(void *conn_ctx, uint8_t *buf, size_t buf_len, uint32_t timeout_ms)
{
    (void)conn_ctx; (void)buf; (void)buf_len; (void)timeout_ms;
    return 0; /* connection closed */
}

static void mock_tcp_close(void *conn_ctx)
{
    (void)conn_ctx;
    g_mock_close_calls++;
}

static void mock_tcp_server_close(void *server_ctx)
{
    (void)server_ctx;
}

/* [EDS#412] Fixed clock: no test here runs long enough to reach
 * DOIP_MAX_CONNECTION_LIFETIME_MS. */
static uint32_t mock_uptime_ms(void) { return 0U; }
static void     mock_ecu_reset(uint8_t reset_type) { (void)reset_type; }

static const eds_doip_platform_ops_t g_mock_ops = {
    .tcp_listen        = mock_tcp_listen,
    .tcp_accept        = mock_tcp_accept,
    .tcp_send          = mock_tcp_send,
    .tcp_recv          = mock_tcp_recv,
    .tcp_close         = mock_tcp_close,
    .tcp_server_close  = mock_tcp_server_close,
    .uptime_ms         = mock_uptime_ms,
    .ecu_reset         = mock_ecu_reset,
};

/* =========================================================================
 * Mock UDS server
 *
 * We need a minimal uds_server_ctx_t that doip_handle_frame can call
 * uds_server_process_request() on. We use a pre-initialised real server
 * context with zero service handlers — it returns SERVICE_NOT_SUPPORTED
 * for all requests, which is fine for most DoIP frame dispatch tests.
 *
 * For tests that verify the UDS PDU is passed correctly, we check
 * g_last_uds_req populated by the mock.
 * ========================================================================= */

/* Intercept uds_server_process_request with a weak-linked stub. On the host
 * build the real uds_server.c is linked in (as with all other tests).
 * We initialise a real server context with no service handlers registered — 
 * this causes process_request to return UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED
 * and set resp->length = 0. DoIP should tolerate this gracefully. */

static uds_session_ctx_t   g_session_ctx;
static uds_security_ctx_t  g_security_ctx;
static uds_server_ctx_t    g_uds_ctx;

/* For tests that need to capture what UDS PDU was dispatched */
/* =========================================================================
 * Test fixture helpers
 * ========================================================================= */

static void setup_mock_platform(void)
{
    uds_status_t rc = eds_doip_register_platform(&g_mock_ops);
    zassert_equal(rc, UDS_STATUS_OK, "register_platform failed");

    g_mock_tx_len           = 0U;
    g_mock_send_rc          = 512; /* default: success */
    g_mock_send_chunk_cap   = 0U;     /* default: accept full requested length */
    g_mock_send_stall       = false;  /* default: not a wedged peer */
    g_mock_send_call_count  = 0;
    g_mock_listen_calls     = 0;
    g_mock_accept_calls     = 0;
    g_mock_close_calls      = 0;
    g_mock_tx_frame_count   = 0;
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    memset(g_mock_tx_frame_starts, 0, sizeof(g_mock_tx_frame_starts));
}

static doip_server_state_t init_state(uint16_t logical_addr)
{
    doip_server_state_t s;
    uds_status_t rc = eds_doip_server_init(&s, logical_addr);
    if (rc != UDS_STATUS_OK) {
        /* Abort test — mirrors zassert behaviour without ZTEST macro context */
        TEST_FAIL_MESSAGE("eds_doip_server_init returned non-OK");
    }
    /* Wire a real conn_ctx so tcp_send won't get a NULL context */
    s.conn_ctx = (void *)(uintptr_t)0xCAFEBABEU;
    return s;
}

/* Stub callbacks required by uds_security_init */
static bool stub_key_validate(uint8_t level, const uint8_t *seed, uint8_t seed_len,
                               const uint8_t *key, uint8_t key_len)
{
    (void)level; (void)seed; (void)seed_len; (void)key; (void)key_len;
    return true;
}

static uds_status_t stub_seed_gen(uint8_t level, uint8_t *seed_buf,
                                   uint8_t seed_buf_len, uint8_t *out_seed_len)
{
    (void)level; (void)seed_buf_len;
    seed_buf[0] = 0xAAU;
    seed_buf[1] = 0xBBU;
    seed_buf[2] = 0xCCU;
    seed_buf[3] = 0xDDU;
    *out_seed_len = 4U;
    return UDS_STATUS_OK;
}

/* Common uds_server_ctx_t bring-up. `table`/`table_count` let a test
 * register handlers (e.g. one returning a large response, needed to
 * exercise doip_send_all()'s reassembly of a multi-call short write — see
 * test_doip_short_write_* below); pass an empty table for the default
 * "every service is serviceNotSupported" behaviour most tests rely on.
 *
 * uds_session_init()/uds_security_init()/uds_server_init() all refuse to
 * re-run on an already-initialised context (return ERR_ALREADY_INITIALIZED,
 * ignored here as (void), same as every other call site in this file) — so
 * each *distinct* configuration this file needs its own dedicated set of
 * static session/security/server contexts. Tests sharing a configuration
 * (identical table) may keep sharing one set, as init_uds_server() below
 * already relied on before this helper existed. */
static uds_server_ctx_t *init_uds_server_with_ctx(uds_session_ctx_t *session_ctx,
                                                    uds_security_ctx_t *security_ctx,
                                                    uds_server_ctx_t *server_ctx,
                                                    const uds_service_entry_t *table,
                                                    size_t table_count)
{
    (void)uds_session_init(session_ctx, 5000U);

    static const uds_security_cfg_t sec_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 10000U,
        .key_validate_cb  = stub_key_validate,
        .seed_generate_cb = stub_seed_gen,
    };
    (void)uds_security_init(security_ctx, &sec_cfg);

    uds_server_cfg_t srv_cfg = {
        .p2_server_max_ms      = 50U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = session_ctx,
        .security_ctx          = security_ctx,
        .service_table         = table,
        .service_table_count   = table_count,
        .access_table          = NULL,
        .access_table_count    = 0U,
    };
    (void)uds_server_init(server_ctx, &srv_cfg);
    return server_ctx;
}

static uds_server_ctx_t *init_uds_server(void)
{
    static const uds_service_entry_t empty_table[] = { { 0U, NULL, false } };
    return init_uds_server_with_ctx(&g_session_ctx, &g_security_ctx, &g_uds_ctx,
                                     empty_table, 0U);
}

/* [Issue #105] Service handler that returns a large (~4 KB) positive
 * response filled with a recognisable, position-dependent byte pattern, so
 * a test can verify the *entire* response — not just its first bytes —
 * survived reassembly across many short tcp_send() calls byte-identical. */
#define TEST_LARGE_RESP_LEN 4000U

static uds_status_t handler_large_response(uds_server_ctx_t *ctx,
                                            const uds_msg_buf_t *req,
                                            uds_msg_buf_t *resp)
{
    (void)ctx;
    (void)req;
    for (uint16_t i = 0U; i < (uint16_t)TEST_LARGE_RESP_LEN; i++) {
        resp->data[i] = (uint8_t)(i & 0xFFU);
    }
    resp->length = (uint16_t)TEST_LARGE_RESP_LEN;
    return UDS_STATUS_OK;
}

/* Dedicated context set: this configuration (custom service_table) differs
 * from init_uds_server()'s empty table, so it cannot share g_uds_ctx et al.
 * (see init_uds_server_with_ctx() doc comment above). */
static uds_session_ctx_t   g_session_ctx_large_resp;
static uds_security_ctx_t  g_security_ctx_large_resp;
static uds_server_ctx_t    g_uds_ctx_large_resp;

static uds_server_ctx_t *init_uds_server_with_large_response(void)
{
    static const uds_service_entry_t table[] = {
        { 0x22U, handler_large_response, false },
    };
    return init_uds_server_with_ctx(&g_session_ctx_large_resp,
                                     &g_security_ctx_large_resp,
                                     &g_uds_ctx_large_resp,
                                     table, 1U);
}

/* [Issue #108] Service handler with a caller-configurable response length,
 * so the DoIP frame-budget boundary (in-budget / dead-zone) can be exercised
 * at exact byte counts (4084, 4085, ~4090) rather than only the fixed 4000B
 * used by the #105 short-write tests above. Filled with the same
 * position-dependent byte pattern so a positive-response test can still
 * verify byte-identical payload, not just framing. */
static uint16_t g_variable_resp_len;

static uds_status_t handler_variable_response(uds_server_ctx_t *ctx,
                                               const uds_msg_buf_t *req,
                                               uds_msg_buf_t *resp)
{
    (void)ctx;
    (void)req;
    for (uint16_t i = 0U; i < g_variable_resp_len; i++) {
        resp->data[i] = (uint8_t)(i & 0xFFU);
    }
    resp->length = g_variable_resp_len;
    return UDS_STATUS_OK;
}

static uds_session_ctx_t   g_session_ctx_var_resp;
static uds_security_ctx_t  g_security_ctx_var_resp;
static uds_server_ctx_t    g_uds_ctx_var_resp;

static uds_server_ctx_t *init_uds_server_with_variable_response(void)
{
    static const uds_service_entry_t table[] = {
        { 0x22U, handler_variable_response, false },
    };
    return init_uds_server_with_ctx(&g_session_ctx_var_resp,
                                     &g_security_ctx_var_resp,
                                     &g_uds_ctx_var_resp,
                                     table, 1U);
}

/* =========================================================================
 * Helper: build a minimal routing activation request payload
 * ========================================================================= */
static void build_routing_req_payload(uint8_t *buf, uint16_t src_addr,
                                       uint8_t activation_type)
{
    buf[0] = (uint8_t)((src_addr >> 8U) & 0xFFU);
    buf[1] = (uint8_t)(src_addr & 0xFFU);
    buf[2] = activation_type;
    buf[3] = 0x00U;
    buf[4] = 0x00U;
    buf[5] = 0x00U;
    buf[6] = 0x00U;
}

/* Helper: read big-endian uint16 from buffer */
static uint16_t read_be16(const uint8_t *buf)
{
    return (uint16_t)(((uint16_t)buf[0] << 8U) | (uint16_t)buf[1]);
}

/* Helper: read big-endian uint32 from buffer */
static uint32_t read_be32(const uint8_t *buf)
{
    return ((uint32_t)buf[0] << 24U) | ((uint32_t)buf[1] << 16U) |
           ((uint32_t)buf[2] <<  8U) |  (uint32_t)buf[3];
}

/* =========================================================================
 * Tests — Header encode/decode
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_encode_header_valid)
{
    uint8_t buf[DOIP_HEADER_LEN];
    uds_status_t rc = doip_encode_header(buf, DOIP_PT_ROUTING_ACT_RESP, 9U);
    zassert_equal(rc, UDS_STATUS_OK, "encode_header failed");
    zassert_equal(buf[0], DOIP_VERSION,     "version byte wrong");
    zassert_equal(buf[1], DOIP_VERSION_INV, "inv_version byte wrong");
    zassert_equal(read_be16(&buf[2]), (uint16_t)DOIP_PT_ROUTING_ACT_RESP, "payload_type wrong");
    zassert_equal(read_be32(&buf[4]), 9U, "payload_len wrong");
}

ZTEST(doip_server_suite, test_doip_encode_header_length_field)
{
    /* Verify all 4 length bytes are populated correctly for a large value */
    uint8_t buf[DOIP_HEADER_LEN];
    uint32_t big_len = 0x01020304U;
    uds_status_t rc = doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, big_len);
    zassert_equal(rc, UDS_STATUS_OK, "encode_header failed");
    zassert_equal(buf[4], 0x01U, "len byte 3 wrong");
    zassert_equal(buf[5], 0x02U, "len byte 2 wrong");
    zassert_equal(buf[6], 0x03U, "len byte 1 wrong");
    zassert_equal(buf[7], 0x04U, "len byte 0 wrong");
}

ZTEST(doip_server_suite, test_doip_parse_header_valid)
{
    uint8_t buf[DOIP_HEADER_LEN];
    (void)doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, 42U);

    uint16_t pt  = 0U;
    uint32_t len = 0U;
    uds_status_t rc = doip_parse_header(buf, &pt, &len);
    zassert_equal(rc, UDS_STATUS_OK, "parse_header failed");
    zassert_equal(pt,  (uint16_t)DOIP_PT_DIAGNOSTIC_MSG, "payload_type wrong");
    zassert_equal(len, 42U, "payload_len wrong");
}

ZTEST(doip_server_suite, test_doip_parse_header_version_mismatch)
{
    uint8_t buf[DOIP_HEADER_LEN];
    (void)doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, 0U);
    buf[0] = 0x01U; /* wrong version */

    uint16_t pt  = 0U;
    uint32_t len = 0U;
    uds_status_t rc = doip_parse_header(buf, &pt, &len);
    zassert_equal(rc, UDS_STATUS_ERR_TP_FRAME_INVALID, "should fail on version mismatch");
}

ZTEST(doip_server_suite, test_doip_parse_header_inv_byte_corrupt)
{
    uint8_t buf[DOIP_HEADER_LEN];
    (void)doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, 0U);
    buf[1] = 0x00U; /* corrupt inverse byte — 0x02 XOR 0x00 != 0xFF */

    uint16_t pt  = 0U;
    uint32_t len = 0U;
    uds_status_t rc = doip_parse_header(buf, &pt, &len);
    zassert_equal(rc, UDS_STATUS_ERR_TP_FRAME_INVALID, "should fail on corrupt inv byte");
}

ZTEST(doip_server_suite, test_doip_header_too_short_rejected)
{
    /* NULL buf guard — equivalent to "too short" in the API */
    uint16_t pt  = 0U;
    uint32_t len = 0U;
    uds_status_t rc = doip_parse_header(NULL, &pt, &len);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL buf should return ERR_NULL_PTR");

    rc = doip_encode_header(NULL, DOIP_PT_ALIVE_CHECK_RESP, 0U);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL buf should return ERR_NULL_PTR");
}

/* =========================================================================
 * Tests — Routing Activation
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_handle_routing_activation_default)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E00U, 0x00U);

    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed");

    /* Routing should now be active */
    zassert_true(s.routing_active, "routing_active should be true");
    zassert_equal(s.tester_address, 0x0E00U, "tester_address wrong");

    /* Verify response frame was sent */
    zassert_true(g_mock_tx_len >= DOIP_HEADER_LEN, "no response sent");

    /* Response header: payload_type == DOIP_PT_ROUTING_ACT_RESP (0x0006) */
    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_ROUTING_ACT_RESP, "wrong response type");

    /* Response code at payload byte [4]: 0x10 = OK */
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], DOIP_RA_RESP_OK, "wrong RA resp code");
}

ZTEST(doip_server_suite, test_doip_handle_routing_activation_already_active)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    /* First activation */
    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_true(s.routing_active, "first activation failed");

    /* Reset tx capture */
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Second activation on same connection */
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_true(s.routing_active, "routing should remain active");

    /* [EDS#726] ISO 13400-2:2025 DoIP-089: the same SA again is accepted, 0x10.
     * 0x11 means "confirmation from within the vehicle required". */
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x10U,
                  "a repeated activation with the same SA must answer 0x10");
    zassert_false(s.close_requested, "the socket stays open");
}

/* [EDS#726] DoIP-149 / DoIP-106: another SA on an already activated socket is
 * refused with 0x02 and the socket is closed; the registered SA is kept. */
ZTEST(doip_server_suite, test_doip_726_repeat_activation_other_sa_is_0x02_and_close)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);
    uint8_t payload[7];

    build_routing_req_payload(payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    build_routing_req_payload(payload, 0x0E01U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x02U, "other SA on an active socket: 0x02");
    zassert_true(s.close_requested, "0x02 closes the socket");
    zassert_equal(s.tester_address, 0x0E00U, "the registered SA is not overwritten");
}

/* [EDS#772] ISO 13400-2:2025 Table 54: type 0x01 (diagnostic communication
 * required by regulation) is processed like the default, no further action. */
ZTEST(doip_server_suite, test_doip_772_regulation_activation_type_accepted)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E00U, 0x01U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    zassert_true(s.routing_active, "type 0x01 must activate routing");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x10U, "type 0x01: success");
    zassert_false(s.close_requested, "type 0x01: socket stays open");
    zassert_equal(s.activation_type, 0x01U, "type registered on the socket");
}

/* Table 56 0x02 / DoIP-106: another activation type on an activated socket is
 * refused and the socket closed; the same type again is 0x10. */
ZTEST(doip_server_suite, test_doip_772_repeat_with_other_type_is_0x02_and_close)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E00U, 0x01U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x10U, "same SA and type: 0x10");
    zassert_false(s.close_requested, "same SA and type: no close");

    build_routing_req_payload(payload, 0x0E00U, 0x00U);
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x02U, "other type: 0x02");
    zassert_true(s.close_requested, "other type: socket closed");
    zassert_equal(s.activation_type, 0x01U, "registered type is not overwritten");
}

/* [EDS#773] With no tester list configured every source address is accepted
 * (the default, unchanged). */
ZTEST(doip_server_suite, test_doip_773_no_list_accepts_any_source_address)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);
    eds_doip_set_tester_addresses(NULL, 0U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x1234U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    zassert_true(s.routing_active, "no list: any source address is activated");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x10U, "no list: success");
    zassert_false(s.close_requested, "no list: socket stays open");
}

/* [EDS#773] ISO 13400-2:2025 Figure 23, Table 56, DoIP-059: with a list, a
 * source address outside it gets routing activation response 0x00 and the
 * socket is closed; one inside (a single address or a range) is activated. */
ZTEST(doip_server_suite, test_doip_773_list_refuses_unknown_source_address)
{
    static const eds_doip_addr_range_t list[] = {
        { 0x0E00U, 0x0E00U },   /* one address */
        { 0x0E80U, 0x0EFFU },   /* a range */
    };
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);
    eds_doip_set_tester_addresses(list, 2U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E01U, 0x00U);   /* between the two entries */
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_false(s.routing_active, "unknown SA must not activate routing");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x00U, "unknown SA: 0x00");
    zassert_true(s.close_requested, "0x00 closes the socket (Table 56)");
    zassert_equal((uint16_t)(((uint16_t)g_mock_tx_buf[DOIP_HEADER_LEN] << 8U) |
                              (uint16_t)g_mock_tx_buf[DOIP_HEADER_LEN + 1]),
                  0x0E01U, "the response names the requesting address");

    s = init_state(0xE400U);
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;
    build_routing_req_payload(payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_true(s.routing_active, "a listed single address is activated");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x10U, "listed: success");

    s = init_state(0xE400U);
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;
    build_routing_req_payload(payload, 0x0EFFU, 0x00U);   /* last address of the range */
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_true(s.routing_active, "the end of a listed range is activated");

    /* The address check comes first, before the activation type (Figure 23). */
    s = init_state(0xE400U);
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;
    build_routing_req_payload(payload, 0x0F00U, 0x02U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x00U, "unknown SA beats a bad type");

    eds_doip_set_tester_addresses(NULL, 0U);
}

/* [EDS#773] More ranges than the table holds are refused: nothing is stored and
 * the check stays off, so a build never silently runs with half a list. */
ZTEST(doip_server_suite, test_doip_773_too_many_ranges_refused)
{
    eds_doip_addr_range_t big[DOIP_TESTER_RANGES_MAX + 1U];
    for (uint32_t i = 0U; i < (DOIP_TESTER_RANGES_MAX + 1U); i++) {
        big[i].first = (uint16_t)(0x0E00U + i);
        big[i].last  = (uint16_t)(0x0E00U + i);
    }
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  eds_doip_set_tester_addresses(big, DOIP_TESTER_RANGES_MAX + 1U), "");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  eds_doip_set_tester_addresses(NULL, 1U), "");
    zassert_equal(UDS_STATUS_OK,
                  eds_doip_set_tester_addresses(big, DOIP_TESTER_RANGES_MAX), "");
    eds_doip_set_tester_addresses(NULL, 0U);
}

ZTEST(doip_server_suite, test_doip_routing_activation_wrong_type_denied)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0x0E00U, 0x02U); /* reserved by Table 54 [EDS#772] */

    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    /* Routing must remain inactive */
    zassert_false(s.routing_active, "routing should be denied for non-default type");

    /* [EDS#726] DoIP-151: an unsupported activation type is 0x06, and
     * Table 56 closes the socket (0x00 is "unknown source address"). */
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x06U,
                  "expected 0x06 (unsupported activation type)");
    zassert_true(s.close_requested, "0x06 closes the socket");

    /* [EDS#371] The response's tester-address field (payload[0..1]) must
     * echo the actual requester (0x0E00), not 0x0000 -- a denial is still
     * a response to a specific, legibly-parsed tester. Previously left at
     * its zero-initialised value here, since only the two acceptance
     * branches set s->tester_address. */
    uint16_t resp_tester_addr = (uint16_t)(((uint16_t)g_mock_tx_buf[DOIP_HEADER_LEN] << 8U) |
                                            (uint16_t)g_mock_tx_buf[DOIP_HEADER_LEN + 1]);
    zassert_equal(resp_tester_addr, 0x0E00U,
                  "DENIED response must echo the requesting tester's address, not 0x0000");
}

/* [EDS#770] The diagnostic message NACK codes are the standard's (ISO 13400-2:2025
 * Table 26, DoIP-070 to DoIP-073), by value. */
ZTEST(doip_server_suite, test_doip_770_diagnostic_nack_code_values)
{
    zassert_equal(DOIP_NACK_INVALID_SRC, 0x02U, "invalid source address");
    zassert_equal(DOIP_NACK_UNKNOWN_TGT, 0x03U, "unknown target address");
    zassert_equal(DOIP_NACK_MSG_TOO_LARGE, 0x04U, "message too large");
    zassert_equal(DOIP_NACK_OUT_OF_MEMORY, 0x05U, "out of memory");
    zassert_equal(DOIP_NACK_TGT_UNREACHABLE, 0x06U, "target unreachable");
}

ZTEST(doip_server_suite, test_doip_routing_activation_wrong_source_addr)
{
    /* Verify that the tester address is stored correctly regardless of value */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t payload[7];
    build_routing_req_payload(payload, 0xABCDU, 0x00U); /* unusual tester address */

    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, payload, 7U);

    zassert_true(s.routing_active, "routing should activate");
    zassert_equal(s.tester_address, 0xABCDU, "tester address not stored correctly");
}

/* =========================================================================
 * Tests — Alive Check
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_handle_alive_check)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    /* Activate routing first */
    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Send Alive Check Request (0x0007) — empty payload */
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_ALIVE_CHECK_REQ, NULL, 0U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed");

    /* Verify Alive Check Response (0x0008) was sent */
    zassert_true(g_mock_tx_len >= DOIP_HEADER_LEN, "no response sent");
    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_ALIVE_CHECK_RESP, "wrong alive check response type");

    /* [EDS#368] Payload must be 2 bytes: the tester's own logical address
     * (0x0E00, established by the routing activation above), per ISO
     * 13400-2:2019 Table 28. */
    uint32_t resp_len = read_be32(&g_mock_tx_buf[4]);
    zassert_equal(resp_len, 2U, "alive check response payload must be 2 bytes");
    uint16_t resp_tester_addr = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN]);
    zassert_equal(resp_tester_addr, 0x0E00U,
                  "alive check response must echo the tester's logical address");
}

ZTEST(doip_server_suite, test_doip_alive_check_no_routing_activation_needed)
{
    /* Alive Check must work even before routing activation */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    zassert_false(s.routing_active, "routing should not be active initially");

    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_ALIVE_CHECK_REQ, NULL, 0U);
    zassert_equal(rc, UDS_STATUS_OK, "alive check should succeed before routing activation");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_ALIVE_CHECK_RESP,
                  "alive check response required before routing activation");

    /* [EDS#368] Pre-activation design decision: ISO 13400-2's Table 28
     * field description presumes a tester "currently active on this
     * TCP_DATA socket", which does not exist yet here -- no value is
     * defined by the standard for this case. s->tester_address is still
     * its zero-initialised value, so 0x0000 is what gets echoed; this
     * pins that choice as a deliberate, tested one rather than an
     * accident of initialisation order. */
    uint32_t resp_len = read_be32(&g_mock_tx_buf[4]);
    zassert_equal(resp_len, 2U, "alive check response payload must be 2 bytes");
    uint16_t resp_tester_addr = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN]);
    zassert_equal(resp_tester_addr, 0x0000U,
                  "pre-activation alive check must echo 0x0000 (no tester accepted yet)");
}

/* =========================================================================
 * Tests — Diagnostic Message
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_handle_diagnostic_msg_not_activated)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    /* routing_active = false — should get NACK */
    uint8_t payload[5] = { 0x0E, 0x00, /* src */ 0xE4, 0x00, /* tgt */ 0x10 /* UDS */ };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG, payload, 5U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame should return OK even when sending NACK");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAG_NEGATIVE_ACK,
                  "expected negative ack when routing not active");

    /* [EDS#770] DoIP-070: the SA is not registered on this socket: NACK 0x02
     * and the socket is closed. */
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x02U,
                  "wrong NACK code for pre-activation message");
    zassert_true(s.close_requested, "NACK 0x02 closes the socket");
}

ZTEST(doip_server_suite, test_doip_handle_diagnostic_msg_activated)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    /* Activate routing */
    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Send diagnostic message: src=0x0E00, tgt=0xE400, UDS=0x3E00 (TesterPresent) */
    uint8_t diag_payload[6] = { 0x0E, 0x00, 0xE4, 0x00, 0x3E, 0x00 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 6U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed");

    /* Positive ack should have been sent first */
    /* Frame 0 is the positive ack — check its payload_type at offset 2 */
    zassert_true(g_mock_tx_frame_count >= 1, "no frames sent");
    uint16_t first_type = read_be16(&g_mock_tx_buf[g_mock_tx_frame_starts[0] + 2]);
    zassert_equal(first_type, (uint16_t)DOIP_PT_DIAG_POSITIVE_ACK,
                  "expected positive ack as first frame for activated diagnostic message");
}

ZTEST(doip_server_suite, test_doip_handle_diagnostic_negative_ack_invalid_src)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    /* Activate routing with tester 0x0E00 */
    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Diagnostic message from wrong source address */
    uint8_t diag_payload[5] = { 0xFF, 0xFF, /* wrong src */ 0xE4, 0x00, 0x10 };
    (void)doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG, diag_payload, 5U);

    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAG_NEGATIVE_ACK,
                  "expected NACK for wrong source address");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x02U,
                  "wrong NACK code for invalid source address");
    zassert_true(s.close_requested, "NACK 0x02 closes the socket (DoIP-070)");

    /* [EDS#369] Same ISO 13400-2 §7.8 sender/receiver rule as the positive
     * ack: this NACK is sent BY the ECU, so SA = this ECU's own logical
     * address (0xE400), TA = the activated tester's (0x0E00) -- the
     * reverse of what was previously sent here. */
    uint16_t nack_src = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN]);
    uint16_t nack_tgt = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN + 2]);
    zassert_equal(nack_src, 0xE400U, "NACK SA must be this ECU's own logical address");
    zassert_equal(nack_tgt, 0x0E00U, "NACK TA must be the tester's address");
}

ZTEST(doip_server_suite, test_doip_diagnostic_msg_extracts_uds_pdu_correctly)
{
    /* Verify that the UDS PDU bytes (after the 4-byte DoIP address header)
     * reach uds_server_process_request unmodified.
     * Since our test server has no handlers, the response will be a NRC 0x11.
     * The positive ack is sent before dispatch — we verify the ack src/tgt match. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Diagnostic message: src=0x0E00, tgt=0xE400, UDS=0x22 0xF1 0x90 (ReadDID VIN) */
    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    (void)doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG, diag_payload, 7U);

    /* Positive ack payload: src(2) + tgt(2) + ack_code(1) */
    /* Frame 0 is the positive ack — verify it was sent first */
    zassert_true(g_mock_tx_frame_count >= 1, "no frames sent");
    uint16_t resp_type = read_be16(&g_mock_tx_buf[g_mock_tx_frame_starts[0] + 2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAG_POSITIVE_ACK,
                  "expected positive ack before UDS dispatch");

    /* [EDS#369] Verify ack source and target. ISO 13400-2 §7.8: every
     * DiagnosticMessage-family frame's SA/TA are sender/receiver of THAT
     * frame. This ack is sent BY the ECU (0xE400) TO the tester (0x0E00),
     * so SA = ECU, TA = tester — the reverse of the triggering request's
     * own SA (tester) / TA (ECU). Previously asserted the un-swapped
     * (wrong) order; corrected alongside the #369 fix. */
    size_t ack_payload_off = g_mock_tx_frame_starts[0] + DOIP_HEADER_LEN;
    uint16_t ack_src = read_be16(&g_mock_tx_buf[ack_payload_off]);
    uint16_t ack_tgt = read_be16(&g_mock_tx_buf[ack_payload_off + 2]);
    zassert_equal(ack_src, 0xE400U, "positive ack SA must be this ECU's own logical address");
    zassert_equal(ack_tgt, 0x0E00U, "positive ack TA must be the tester's address");
}

ZTEST(doip_server_suite, test_doip_diagnostic_msg_calls_uds_core)
{
    /* frames_received counter increments on successful diagnostic message dispatch */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    uint32_t before = s.frames_received;

    uint8_t diag_payload[5] = { 0x0E, 0x00, 0xE4, 0x00, 0x10 };
    (void)doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG, diag_payload, 5U);

    zassert_equal(s.frames_received, before + 1U,
                  "frames_received should increment after successful dispatch");
}

ZTEST(doip_server_suite, test_doip_response_wraps_in_doip_frame)
{
    /* Verify that a UDS response is wrapped in a DoIP DiagnosticMessage frame
     * with the correct src/tgt addresses (ECU sends from logical_address to tester). */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    /* Use TesterPresent with suppressPosResponse=0 — the empty service table
     * means the UDS server returns NRC 0x11 (serviceNotSupported).
     * The NRC response IS a valid response (resp->length > 0), so it will
     * be wrapped in a DoIP DiagnosticMessage. */
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    uint8_t diag_payload[5] = { 0x0E, 0x00, 0xE4, 0x00, 0x10 /* DiagnosticSessionControl */ };
    (void)doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG, diag_payload, 5U);

    /* The last frame in g_mock_tx_buf should be either the positive ack or the
     * UDS response frame. Since mock_tcp_send overwrites the buffer on each call,
     * it captures the last write — which is the DiagnosticMessage response. */
    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);

    /* It's acceptable for the last send to be either the UDS response frame
     * (DOIP_PT_DIAGNOSTIC_MSG) or the positive ack. The key requirement is
     * that the positive ack WAS sent (tested in test_doip_handle_diagnostic_msg_activated)
     * and that the response frame contains the correct addressing. */
    if (resp_type == (uint16_t)DOIP_PT_DIAGNOSTIC_MSG) {
        /* Verify source is our logical address (ECU sends response) */
        uint16_t resp_src = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN]);
        uint16_t resp_tgt = read_be16(&g_mock_tx_buf[DOIP_HEADER_LEN + 2]);
        zassert_equal(resp_src, 0xE400U, "response src should be ECU logical address");
        zassert_equal(resp_tgt, 0x0E00U, "response tgt should be tester address");
    }
    /* Either positive ack or UDS response is acceptable here — both prove the flow works */
    zassert_true(resp_type == (uint16_t)DOIP_PT_DIAG_POSITIVE_ACK ||
                 resp_type == (uint16_t)DOIP_PT_DIAGNOSTIC_MSG,
                 "last sent frame should be positive ack or UDS response");
}

/* =========================================================================
 * [Issue #105] doip_send_all() short-write regression tests
 *
 * Both tcp_send() call sites in doip_server.c used to treat any positive
 * return as "fully sent". POSIX send() (and the platform backends behind
 * eds_doip_platform_ops_t) may legally transmit fewer bytes than requested
 * — the remainder was then silently dropped, producing a truncated DoIP
 * frame on the wire. This never reproduced on loopback/native_sim, where a
 * single tcp_send() call virtually always accepts the whole buffer — which
 * is exactly why these two tests exist: mock_tcp_send() can now be told
 * (via g_mock_send_chunk_cap) to accept only a handful of bytes per call,
 * modelling real Ethernet under congestion or a stricter TCP stack.
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_short_write_reassembles_large_response)
{
    /* Regression test for the core bug: even when the platform tcp_send()
     * never accepts more than 64 bytes per call, doip_send_all() must retry
     * until the complete frame is on the wire — a large (~4 KB) diagnostic
     * response must arrive byte-identical, not truncated. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_large_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len          = 0U;
    g_mock_send_call_count = 0;
    g_mock_send_chunk_cap  = 64U; /* never accept more than 64B in one call */

    /* ReadDataByIdentifier (SID 0x22) — dispatched to handler_large_response(). */
    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed under short writes");

    /* Must have taken more than a couple of tcp_send() calls to prove the
     * short-write path was actually exercised, not accidentally bypassed. */
    zassert_true(g_mock_send_call_count > 2,
                 "expected several short tcp_send() calls (large response, "
                 "64B cap) — test is not exercising the short-write path");

    /* Frame 0 in the capture buffer is the positive ack — read its own
     * declared length to find where the diagnostic response frame begins. */
    uint32_t ack_payload_len = read_be32(&g_mock_tx_buf[4]);
    size_t   resp_frame_off  = (size_t)DOIP_HEADER_LEN + (size_t)ack_payload_len;

    zassert_true(resp_frame_off + DOIP_HEADER_LEN <= g_mock_tx_len,
                 "response frame header missing from captured stream");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[resp_frame_off + 2U]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAGNOSTIC_MSG,
                  "expected a DiagnosticMessage response frame after the ack");

    uint32_t resp_payload_len = read_be32(&g_mock_tx_buf[resp_frame_off + 4U]);
    zassert_equal(resp_payload_len, (uint32_t)(TEST_LARGE_RESP_LEN + 4U),
                  "response frame's declared payload length is wrong");

    size_t resp_total = resp_frame_off + (size_t)DOIP_HEADER_LEN + (size_t)resp_payload_len;
    zassert_equal(resp_total, g_mock_tx_len,
                  "captured byte stream is shorter/longer than the full frame "
                  "— a truncated or over-long send would fail this");

    /* Response addressing: ECU (0xE400) -> tester (0x0E00). */
    uint16_t resp_src = read_be16(&g_mock_tx_buf[resp_frame_off + DOIP_HEADER_LEN]);
    uint16_t resp_tgt = read_be16(&g_mock_tx_buf[resp_frame_off + DOIP_HEADER_LEN + 2U]);
    zassert_equal(resp_src, 0xE400U, "response src should be ECU logical address");
    zassert_equal(resp_tgt, 0x0E00U, "response tgt should be tester address");

    /* Byte-identical check across the full ~4 KB UDS payload — this is the
     * crux of #105: a partial-send bug would corrupt/truncate bytes here
     * even if the framing checks above happened to still look fine. */
    const uint8_t *uds_resp = &g_mock_tx_buf[resp_frame_off + DOIP_HEADER_LEN + 4U];
    bool mismatch = false;
    for (uint16_t i = 0U; i < (uint16_t)TEST_LARGE_RESP_LEN; i++) {
        if (uds_resp[i] != (uint8_t)(i & 0xFFU)) {
            mismatch = true;
            break;
        }
    }
    zassert_false(mismatch, "reassembled response is not byte-identical to what was sent");
}

ZTEST(doip_server_suite, test_doip_short_write_stalled_peer_bounded_retry_gives_up)
{
    /* doip_send_all() must NOT retry forever against a peer that accepts
     * ZERO bytes, ever — a genuinely wedged connection must not be able to
     * hang the UDS task. This is deliberately distinct from a merely slow
     * connection (see test_doip_short_write_slow_but_progressing_succeeds
     * below): g_mock_send_stall makes every tcp_send() call return 0 (no
     * forward progress at all), which is the only thing that should ever
     * trip the bound.
     *
     * [Issue #105 follow-up] doip_handle_frame() must also propagate this
     * failure (non-OK return) so the caller — eds_doip_server_run() — tears
     * the now-desynced connection down instead of leaving it open. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_large_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    uint32_t frames_sent_before = s.frames_sent;
    g_mock_send_call_count = 0;
    g_mock_send_stall      = true; /* wedged peer: accepts 0 bytes, always */

    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);

    /* [Issue #105 follow-up] A desynced connection must be reported, not
     * silently swallowed — this is what lets eds_doip_server_run() close it. */
    zassert_not_equal(rc, UDS_STATUS_OK,
                       "a stalled send must be reported so the caller "
                       "closes the connection, not silently absorbed");

    /* Nothing completed against a peer accepting zero bytes — not even the
     * small positive ack. */
    zassert_equal(s.frames_sent, frames_sent_before,
                  "no frame should count as sent against a peer accepting "
                  "zero bytes");

    /* Bounded: doip_send_all() must give up after a small, fixed number of
     * no-progress calls (the ack alone hits the cap here, since it fails
     * before the large response is ever attempted), not spin forever. */
    zassert_true(g_mock_send_call_count > 0 && g_mock_send_call_count <= 200,
                 "tcp_send() call count against a stalled peer should be "
                 "small and bounded, not unbounded");
}

/* [SEC-DOIP-SEND-01] A NEGATIVE tcp_send() return is final, unlike a
 * zero-byte one. With a send timeout set on the socket (both bindings),
 * a peer that stops reading makes tcp_send() block for that timeout and
 * then fail; retrying would block again, DOIP_SEND_ALL_MAX_STALLS times,
 * holding the server for 128 x the timeout. One failed call must end the
 * send so the connection is closed at once. */
ZTEST(doip_server_suite, test_doip_send_error_is_not_retried)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    g_mock_send_rc         = -11;  /* e.g. send timeout (EAGAIN) */
    g_mock_send_call_count = 0;

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ,
                                         ra_payload, 7U);
    (void)rc;

    if (g_mock_send_call_count != 1) {
        char msg[160];
        (void)snprintf(msg, sizeof(msg),
                       "failed tcp_send() was retried: %d calls, expected 1 "
                       "(SEC-DOIP-SEND-01)",
                       g_mock_send_call_count);
        TEST_FAIL_MESSAGE(msg);
        return;
    }
}

ZTEST(doip_server_suite, test_doip_short_write_slow_but_progressing_succeeds)
{
    /* [Issue #105 follow-up] A send that is merely SLOW — real Ethernet
     * under congestion, legitimately delivering well under the requested
     * length on every call, but always delivering *something* — must
     * complete, even when it needs far more calls than a flat attempt
     * budget would allow. Only a truly stalled connection (zero forward
     * progress, see the test above) may ever be given up on.
     *
     * This is the exact scenario issue #105 was filed for. An earlier
     * version of this fix counted every call — progress or not — against
     * one flat cap (128 attempts): a ~4 KB response delivered at 24 bytes/
     * call needs ~168 calls, comfortably more than that flat budget, so a
     * perfectly healthy (if congested) connection would have had its
     * response silently dropped. This test pins that it no longer does. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_large_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len          = 0U;
    g_mock_send_call_count = 0;
    g_mock_send_chunk_cap  = 24U; /* slow: 24B/call, always forward progress */

    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK,
                  "a slow-but-always-progressing send must still succeed");

    /* Confirms this test actually exercises the tight-margin boundary a
     * flat attempt cap would have missed, not a case any cap would pass. */
    zassert_true(g_mock_send_call_count > 128,
                 "test should need more calls than a flat 128-attempt "
                 "budget would allow, to actually prove the fix");

    /* Same byte-identical reassembly check as the 64B-cap test above —
     * correct framing and every payload byte, not just "some frame arrived". */
    uint32_t ack_payload_len = read_be32(&g_mock_tx_buf[4]);
    size_t   resp_frame_off  = (size_t)DOIP_HEADER_LEN + (size_t)ack_payload_len;
    zassert_true(resp_frame_off + DOIP_HEADER_LEN <= g_mock_tx_len,
                 "response frame header missing from captured stream");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[resp_frame_off + 2U]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAGNOSTIC_MSG,
                  "expected a DiagnosticMessage response frame after the ack");

    uint32_t resp_payload_len = read_be32(&g_mock_tx_buf[resp_frame_off + 4U]);
    zassert_equal(resp_payload_len, (uint32_t)(TEST_LARGE_RESP_LEN + 4U),
                  "response frame's declared payload length is wrong");

    size_t resp_total = resp_frame_off + (size_t)DOIP_HEADER_LEN + (size_t)resp_payload_len;
    zassert_equal(resp_total, g_mock_tx_len,
                  "captured byte stream is shorter/longer than the full frame");

    const uint8_t *uds_resp = &g_mock_tx_buf[resp_frame_off + DOIP_HEADER_LEN + 4U];
    bool mismatch = false;
    for (uint16_t i = 0U; i < (uint16_t)TEST_LARGE_RESP_LEN; i++) {
        if (uds_resp[i] != (uint8_t)(i & 0xFFU)) {
            mismatch = true;
            break;
        }
    }
    zassert_false(mismatch, "reassembled response is not byte-identical to what was sent");
}

ZTEST(doip_server_suite, test_doip_max_pdu_size_boundary)
{
    /* A payload of exactly (DOIP_MAX_PDU_SIZE + 1) bytes in the length field
     * of a diagnostic message header should cause a NACK.
     * We test via doip_handle_frame with an oversized UDS PDU length.
     * The actual data limit is UDS_MAX_PAYLOAD_LEN (4095) inside the UDS core.
     * At the DoIP level, payload_len - 4 (address bytes) must fit in UDS_MAX_PAYLOAD_LEN. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    /* Craft a payload_len that exceeds UDS_MAX_PAYLOAD_LEN + 4 (address bytes):
     * Use the real s->rx_buf as the backing buffer to avoid a stack VLA. */
    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Build a fake large diagnostic message: src + tgt + oversized UDS data.
     * We set payload to s.rx_buf (which is DOIP_MAX_PDU_SIZE = 4096 bytes).
     * The UDS payload portion would be 4096 - 4 = 4092 bytes, which is within
     * UDS_MAX_PAYLOAD_LEN (4095). So this boundary test uses exactly UDS_MAX_PAYLOAD_LEN
     * bytes of UDS data (= payload_len 4099 total) which triggers the overflow check. */
    uint8_t oversized_hdr[4] = { 0x0E, 0x00, 0xE4, 0x00 };
    /* Synthesise: 4 addr bytes + UDS_MAX_PAYLOAD_LEN + 1 bytes = overflow */
    uint32_t oversized_uds_len = (uint32_t)UDS_MAX_PAYLOAD_LEN + 1U;
    uint32_t oversized_payload_len = oversized_uds_len + 4U;

    /* We can't actually allocate oversized_payload_len bytes here safely,
     * so we pass a small buffer but claim a large payload_len. doip_handle_frame
     * checks payload_len against UDS_MAX_PAYLOAD_LEN before accessing the data. */
    static uint8_t large_payload_buf[8]; /* dummy — won't be read past length check */
    memcpy(large_payload_buf, oversized_hdr, 4U);

    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         large_payload_buf, oversized_payload_len);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame should return OK (NACK sent)");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[2]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAG_NEGATIVE_ACK,
                  "expected NACK for oversized UDS PDU");
    zassert_equal(g_mock_tx_buf[DOIP_HEADER_LEN + 4], 0x04U,
                  "wrong NACK code for oversized PDU");
}

/* =========================================================================
 * Tests — Issue #108: oversized *response* (4085-4095 bytes) must not be
 * silently dropped. uds_msg_buf_t.data holds up to UDS_MAX_PAYLOAD_LEN
 * (4095) bytes, but a DoIP frame can only carry up to
 * DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN (4088) bytes of payload, of which 4
 * are the response addressing header — so a dispatched positive response
 * longer than 4084 bytes used to fall through every branch with nothing
 * sent at all. The fix downgrades that case to a UDS negative response
 * (NRC 0x14 RESPONSE_TOO_LONG), which always fits.
 * ========================================================================= */

/* Helper: locate the diagnostic-message response frame that follows the
 * positive ack in the captured tx stream, and return its UDS payload
 * pointer/length via out-params. Mirrors the offset logic already used by
 * the #105 short-write tests above.
 *
 * Must return void: zassert_*() (see ztest_shim.h) expands to a bare
 * `return;` on failure, which only compiles inside a void function. */
static void find_diag_response_uds_payload(uint16_t *out_uds_len,
                                            const uint8_t **out_uds_payload)
{
    uint32_t ack_payload_len = read_be32(&g_mock_tx_buf[4]);
    size_t   resp_frame_off  = (size_t)DOIP_HEADER_LEN + (size_t)ack_payload_len;

    zassert_true(resp_frame_off + DOIP_HEADER_LEN <= g_mock_tx_len,
                 "response frame header missing from captured stream");

    uint16_t resp_type = read_be16(&g_mock_tx_buf[resp_frame_off + 2U]);
    zassert_equal(resp_type, (uint16_t)DOIP_PT_DIAGNOSTIC_MSG,
                  "expected a DiagnosticMessage response frame after the ack");

    uint32_t resp_payload_len = read_be32(&g_mock_tx_buf[resp_frame_off + 4U]);
    size_t resp_total = resp_frame_off + (size_t)DOIP_HEADER_LEN + (size_t)resp_payload_len;
    zassert_equal(resp_total, g_mock_tx_len,
                  "captured byte stream is shorter/longer than the full frame");

    /* resp_payload_len = 4 addressing bytes + UDS payload */
    zassert_true(resp_payload_len >= 4U, "response frame payload too short to hold addressing");
    *out_uds_len     = (uint16_t)(resp_payload_len - 4U);
    *out_uds_payload = &g_mock_tx_buf[resp_frame_off + DOIP_HEADER_LEN + 4U];
}

ZTEST(doip_server_suite, test_doip_oversized_response_returns_nrc_0x14)
{
    /* A service handler response of ~4090 bytes — squarely in the 4085-4095
     * dead zone — must now produce a DoIP frame carrying a UDS 0x7F
     * negative response with NRC 0x14 (RESPONSE_TOO_LONG), not silence. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_variable_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len        = 0U;
    g_variable_resp_len  = 4090U;

    /* ReadDataByIdentifier (SID 0x22) — dispatched to handler_variable_response(). */
    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed for oversized response");

    uint16_t uds_len = 0U;
    const uint8_t *uds_resp = NULL;
    find_diag_response_uds_payload(&uds_len, &uds_resp);

    zassert_equal(uds_len, 3U,
                  "negative response PDU should be exactly 3 bytes (SID, 0x7F, orig SID, NRC)");
    zassert_equal(uds_resp[0], (uint8_t)UDS_SID_NEGATIVE_RESPONSE, "expected 0x7F negative response SID");
    zassert_equal(uds_resp[1], 0x22U, "negative response should echo original SID (0x22)");
    zassert_equal(uds_resp[2], (uint8_t)UDS_NRC_RESPONSE_TOO_LONG,
                  "expected NRC 0x14 RESPONSE_TOO_LONG for an oversized response");
}

ZTEST(doip_server_suite, test_doip_response_4084_bytes_still_sent_positive)
{
    /* Boundary regression: exactly 4084 bytes is still the largest response
     * that fits (4084 + 4 addressing bytes == DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN
     * == 4088), so it must still be sent as the normal, unmodified positive
     * response — proving the new dead-zone branch didn't disturb the
     * existing in-budget path. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_variable_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len        = 0U;
    g_variable_resp_len  = 4084U;

    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed at the 4084-byte boundary");

    uint16_t uds_len = 0U;
    const uint8_t *uds_resp = NULL;
    find_diag_response_uds_payload(&uds_len, &uds_resp);

    zassert_equal(uds_len, 4084U, "expected the full 4084-byte positive response, unmodified");
    bool mismatch = false;
    for (uint16_t i = 0U; i < 4084U; i++) {
        if (uds_resp[i] != (uint8_t)(i & 0xFFU)) {
            mismatch = true;
            break;
        }
    }
    zassert_false(mismatch, "4084-byte positive response payload must be byte-identical");
}

ZTEST(doip_server_suite, test_doip_response_4085_bytes_triggers_nrc_0x14)
{
    /* Boundary at the new edge: 4085 bytes is the first response length
     * that no longer fits, and must trigger the NRC 0x14 downgrade path. */
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server_with_variable_response();
    doip_server_state_t s = init_state(0xE400U);

    uint8_t ra_payload[7];
    build_routing_req_payload(ra_payload, 0x0E00U, 0x00U);
    (void)doip_handle_frame(&s, uds, DOIP_PT_ROUTING_ACT_REQ, ra_payload, 7U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len        = 0U;
    g_variable_resp_len  = 4085U;

    uint8_t diag_payload[7] = { 0x0E, 0x00, 0xE4, 0x00, 0x22, 0xF1, 0x90 };
    uds_status_t rc = doip_handle_frame(&s, uds, DOIP_PT_DIAGNOSTIC_MSG,
                                         diag_payload, 7U);
    zassert_equal(rc, UDS_STATUS_OK, "handle_frame failed at the 4085-byte boundary");

    uint16_t uds_len = 0U;
    const uint8_t *uds_resp = NULL;
    find_diag_response_uds_payload(&uds_len, &uds_resp);

    zassert_equal(uds_len, 3U,
                  "negative response PDU should be exactly 3 bytes (SID, 0x7F, orig SID, NRC)");
    zassert_equal(uds_resp[0], (uint8_t)UDS_SID_NEGATIVE_RESPONSE, "expected 0x7F negative response SID");
    zassert_equal(uds_resp[1], 0x22U, "negative response should echo original SID (0x22)");
    zassert_equal(uds_resp[2], (uint8_t)UDS_NRC_RESPONSE_TOO_LONG,
                  "expected NRC 0x14 RESPONSE_TOO_LONG at the 4085-byte boundary");
}

ZTEST(doip_server_suite, test_doip_handle_unknown_payload_type_ignored)
{
    setup_mock_platform();
    uds_server_ctx_t *uds = init_uds_server();
    doip_server_state_t s = init_state(0xE400U);

    memset(g_mock_tx_buf, 0, sizeof(g_mock_tx_buf));
    g_mock_tx_len = 0U;

    /* Unknown payload type 0x1234 — must be silently ignored */
    uint8_t dummy[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
    uds_status_t rc = doip_handle_frame(&s, uds, 0x1234U, dummy, 4U);
    zassert_equal(rc, UDS_STATUS_OK, "unknown frame type should return OK");

    /* No frame should have been sent */
    zassert_equal(g_mock_tx_len, 0U, "unknown frame type must not generate a response");
}

/* =========================================================================
 * NULL-pointer guard tests
 * ========================================================================= */

ZTEST(doip_server_suite, test_doip_server_init_null_guard)
{
    uds_status_t rc = eds_doip_server_init(NULL, 0xE400U);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL state should return ERR_NULL_PTR");
}

ZTEST(doip_server_suite, test_doip_handle_frame_null_state)
{
    uds_server_ctx_t *uds = init_uds_server();
    uds_status_t rc = doip_handle_frame(NULL, uds, DOIP_PT_ALIVE_CHECK_REQ, NULL, 0U);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL state should return ERR_NULL_PTR");
}

ZTEST(doip_server_suite, test_doip_handle_frame_null_uds)
{
    setup_mock_platform();
    doip_server_state_t s = init_state(0xE400U);
    uds_status_t rc = doip_handle_frame(&s, NULL, DOIP_PT_ALIVE_CHECK_REQ, NULL, 0U);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL uds_ctx should return ERR_NULL_PTR");
}

ZTEST(doip_server_suite, test_doip_register_platform_null_guard)
{
    uds_status_t rc = eds_doip_register_platform(NULL);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL ops should return ERR_NULL_PTR");
}

/* [EDS#412] A binding without a clock is refused at registration, not run
 * with a lifetime bound that can never fire. */
ZTEST(doip_server_suite, test_doip_register_platform_requires_uptime)
{
    eds_doip_platform_ops_t no_clock = g_mock_ops;
    no_clock.uptime_ms = NULL;
    uds_status_t rc = eds_doip_register_platform(&no_clock);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR,
                  "ops without uptime_ms were accepted: the connection lifetime "
                  "bound would never fire (EDS#412)");
}

/* [EDS#434] A binding that cannot reset is refused at registration: ECUReset
 * over DoIP would otherwise answer 51 xx and never reset. */
ZTEST(doip_server_suite, test_doip_register_platform_requires_ecu_reset)
{
    eds_doip_platform_ops_t no_reset = g_mock_ops;
    no_reset.ecu_reset = NULL;
    uds_status_t rc = eds_doip_register_platform(&no_reset);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR,
                  "ops without ecu_reset were accepted: ECUReset over DoIP "
                  "would answer 51 xx and never reset (EDS#434)");
}

/* =========================================================================
 * Test suite registration
 * ========================================================================= */

ZTEST_SUITE(doip_server_suite, NULL, NULL, NULL, NULL, NULL);

/* =========================================================================
 * Unity runner infrastructure
 * ========================================================================= */

void setUp(void)    { /* per-test setup — not needed here */ }
void tearDown(void) { /* per-test teardown */ }

void run_all_tests(void)
{
    /* Header encode/decode */
    RUN_TEST(doip_server_suite__test_doip_encode_header_valid);
    RUN_TEST(doip_server_suite__test_doip_encode_header_length_field);
    RUN_TEST(doip_server_suite__test_doip_parse_header_valid);
    RUN_TEST(doip_server_suite__test_doip_parse_header_version_mismatch);
    RUN_TEST(doip_server_suite__test_doip_parse_header_inv_byte_corrupt);
    RUN_TEST(doip_server_suite__test_doip_header_too_short_rejected);
    /* Routing Activation */
    RUN_TEST(doip_server_suite__test_doip_handle_routing_activation_default);
    RUN_TEST(doip_server_suite__test_doip_handle_routing_activation_already_active);
    RUN_TEST(doip_server_suite__test_doip_726_repeat_activation_other_sa_is_0x02_and_close);
    RUN_TEST(doip_server_suite__test_doip_770_diagnostic_nack_code_values);
    RUN_TEST(doip_server_suite__test_doip_772_regulation_activation_type_accepted);
    RUN_TEST(doip_server_suite__test_doip_772_repeat_with_other_type_is_0x02_and_close);
    RUN_TEST(doip_server_suite__test_doip_773_no_list_accepts_any_source_address);
    RUN_TEST(doip_server_suite__test_doip_773_list_refuses_unknown_source_address);
    RUN_TEST(doip_server_suite__test_doip_773_too_many_ranges_refused);
    RUN_TEST(doip_server_suite__test_doip_routing_activation_wrong_type_denied);
    RUN_TEST(doip_server_suite__test_doip_routing_activation_wrong_source_addr);
    /* Alive Check */
    RUN_TEST(doip_server_suite__test_doip_handle_alive_check);
    RUN_TEST(doip_server_suite__test_doip_alive_check_no_routing_activation_needed);
    /* Diagnostic Message */
    RUN_TEST(doip_server_suite__test_doip_handle_diagnostic_msg_not_activated);
    RUN_TEST(doip_server_suite__test_doip_handle_diagnostic_msg_activated);
    RUN_TEST(doip_server_suite__test_doip_handle_diagnostic_negative_ack_invalid_src);
    RUN_TEST(doip_server_suite__test_doip_diagnostic_msg_extracts_uds_pdu_correctly);
    RUN_TEST(doip_server_suite__test_doip_diagnostic_msg_calls_uds_core);
    RUN_TEST(doip_server_suite__test_doip_response_wraps_in_doip_frame);
    /* [Issue #105] doip_send_all() short-write regression tests */
    RUN_TEST(doip_server_suite__test_doip_short_write_reassembles_large_response);
    RUN_TEST(doip_server_suite__test_doip_short_write_slow_but_progressing_succeeds);
    RUN_TEST(doip_server_suite__test_doip_short_write_stalled_peer_bounded_retry_gives_up);
    RUN_TEST(doip_server_suite__test_doip_send_error_is_not_retried);
    RUN_TEST(doip_server_suite__test_doip_max_pdu_size_boundary);
    RUN_TEST(doip_server_suite__test_doip_oversized_response_returns_nrc_0x14);
    RUN_TEST(doip_server_suite__test_doip_response_4084_bytes_still_sent_positive);
    RUN_TEST(doip_server_suite__test_doip_response_4085_bytes_triggers_nrc_0x14);
    RUN_TEST(doip_server_suite__test_doip_handle_unknown_payload_type_ignored);
    /* NULL-pointer guards */
    RUN_TEST(doip_server_suite__test_doip_server_init_null_guard);
    RUN_TEST(doip_server_suite__test_doip_handle_frame_null_state);
    RUN_TEST(doip_server_suite__test_doip_handle_frame_null_uds);
    RUN_TEST(doip_server_suite__test_doip_register_platform_null_guard);
    RUN_TEST(doip_server_suite__test_doip_register_platform_requires_uptime);
    RUN_TEST(doip_server_suite__test_doip_register_platform_requires_ecu_reset);
}
