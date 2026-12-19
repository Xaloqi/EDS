// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_doip_lifecycle.c
 *
 * MODULE UNDER TEST: transport/doip/doip_server.c — eds_doip_server_run()
 *
 * PURPOSE:
 *   Connection-lifecycle behaviour of the DoIP server loop itself, which
 *   test_doip_server (frame handling via doip_handle_frame()) and
 *   test_doip_conformance_vectors (frame-level vectors) never enter.
 *
 *   The loop never returns in normal operation. Each test scripts the
 *   platform ops: mock_tcp_recv() plays back a list of data / timeout /
 *   error events, and mock_tcp_accept() longjmp()s back into the test once
 *   the scripted connection has closed (or after a scripted number of idle
 *   accept polls). Simulated time is the sum of the timeout_ms of every
 *   recv that timed out, which is exactly what the server sees on target,
 *   plus g_ms_per_data_read for every read that returned data. The
 *   uptime_ms op returns it (EDS#412).
 *
 *   Inactivity (EDS#400):
 *     - test_doip_idle_gap_holds_session
 *     - test_doip_general_inactivity_closes_at_iso_default
 *     - test_doip_initial_inactivity_without_routing_activation
 *     - test_doip_connection_idle_budget_bounds_lifetime
 *   Guards that must not regress (EDS#193, EDS#218, dead peers):
 *     - test_doip_partial_frame_stall_still_closes_fast
 *     - test_doip_hard_error_while_idle_closes_immediately
 *     - test_doip_payload_trickle_still_capped
 *   Connection lifetime (EDS#412, replaces the EDS#218 frame cap):
 *     - test_doip_long_download_not_cut_off
 *     - test_doip_busy_client_loses_slot_at_lifetime
 *   Response-pending continuation (EDS#423):
 *     - test_doip_pending_without_callback_sends_only_0x78
 *     - test_doip_pending_callback_completes_exchange
 *     - test_doip_pending_phase_is_time_bounded
 *   ECUReset performed by the server (EDS#434):
 *     - test_doip_ecu_reset_performed_after_response
 *     - test_doip_ecu_reset_suppressed_response_still_resets
 *     - test_doip_no_reset_without_ecu_reset_request
 *   Return to DEFAULT on disconnect (SEC-SESS-COMMRESTORE-01):
 *     - test_doip_disconnect_restores_comm_and_dtc_setting
 *     - test_doip_disconnect_reset_runs_under_lock (EDS#635)
 *   Session owner across transports (EDS#197, decision ⬥B):
 *     - test_doip_disconnect_keeps_can_session
 *     - test_doip_disconnect_ends_doip_session
 *   Supervision check-in (EDS#399):
 *     - test_doip_checkin_while_idle_without_client
 *     - test_doip_checkin_while_connected_idle
 *     - test_doip_checkin_cleared_is_never_called
 *   Generic header NACK on TCP (EDS#571):
 *     - test_doip_bad_header_nack_0x00_then_close
 *     - test_doip_default_version_on_tcp_nack_0x00
 *     - test_doip_unknown_type_nack_0x01_keeps_connection
 *     - test_doip_udp_type_on_tcp_nack_0x01
 *     - test_doip_message_too_large_nack_0x02
 *     - test_doip_invalid_length_nack_0x04
 *     - test_doip_valid_frames_get_no_header_nack
 *   Alive check on contention (EDS#409): a second tester (connection B)
 *   connects while A holds the slot; mock_tcp_accept() hands B over on the
 *   server's non-blocking check (timeout 0) once the clock reaches
 *   g_b_arrive_ms, or, on a server that never checks, from the listen
 *   backlog once A is gone.
 *     - test_doip_409_dead_tester_replaced
 *     - test_doip_409_live_tester_kept_newcomer_refused
 *     - test_doip_409_request_during_check_served
 *     - test_doip_409_newcomer_without_routing_activation_dropped
 *     - test_doip_409_replacement_ends_doip_session_keeps_can
 *     - test_doip_409_checkin_during_check
 *     - test_doip_409_refused_newcomers_hit_reconnect_backoff
 *
 * FRAMEWORK: Zephyr Ztest (shim used for host builds — see tests/runner/)
 * BUILT BY : build_tests.sh
 * =============================================================================
 */

/* Covers the deprecated eds_doip_set_lock_callbacks() path too (EDS#197). */
#define EDS_DOIP_ALLOW_DEPRECATED
#include <zephyr/ztest.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#define EDS_MSG_BUF_MAX_STACK_BYTES 8192
#include "doip_server.h"
#include "uds_server.h"
#include "uds_session.h"
#include "services.h"   /* uds_service_0x11_handler() [EDS#434] */
#include "uds_comm_control.h"   /* [SEC-SESS-COMMRESTORE-01] */
#include "uds_transfer_ctx.h"   /* [EDS#442] */
#include "uds_types.h"

#define TEST_ECU_ADDR     (0x0E00U)
#define TEST_TESTER_ADDR  (0x0E80U)

/* Stand-in for a negative errno a real binding returns on a dead socket
 * (ECONNRESET on Linux/Zephyr). Deliberately not DOIP_TCP_RECV_TIMEOUT. */
#define TEST_RECV_HARD_ERROR (-104)

/* The in-tree Unity has no *_MESSAGE variants. These name the defect on
 * failure; like every TEST_ASSERT_* here they return from the enclosing
 * function, so they are only used in test bodies. */
#define EXPECT_EQ_MSG(expected, actual, msg) do { \
    if ((long long)(expected) != (long long)(actual)) { \
        char _b[320]; \
        (void)snprintf(_b, sizeof(_b), "%s: expected %lld, got %lld (" #actual ")", \
                       (msg), (long long)(expected), (long long)(actual)); \
        TEST_FAIL_MESSAGE(_b); \
        return; \
    } \
} while (0)

#define EXPECT_TRUE_MSG(cond, msg) do { \
    if (!(cond)) { TEST_FAIL_MESSAGE(msg); return; } \
} while (0)

/* =========================================================================
 * Scripted platform ops
 * ========================================================================= */

typedef enum {
    STEP_DATA,     /* return bytes from data[], possibly across several reads */
    STEP_TIMEOUT,  /* return DOIP_TCP_RECV_TIMEOUT (no data within timeout_ms) */
    STEP_ERROR     /* return TEST_RECV_HARD_ERROR (socket is dead) */
} step_kind_t;

typedef struct {
    step_kind_t    kind;
    const uint8_t *data;
    size_t         len;
    uint32_t       repeat;   /* STEP_TIMEOUT / STEP_ERROR: times to repeat */
    size_t         chunk;    /* STEP_DATA: max bytes per read, 0 = no cap */
} recv_step_t;

#define MAX_STEPS 64U

static recv_step_t g_steps[MAX_STEPS];
static uint32_t    g_step_count;
static uint32_t    g_step_idx;
static size_t      g_step_off;      /* bytes consumed of current DATA step */
static uint32_t    g_step_rep;      /* repeats consumed of current step */

static jmp_buf     g_server_exit;
static uint32_t    g_accept_timeouts;      /* idle accept polls before conn */
static bool        g_conn_given;
static uint32_t    g_accept_calls;

/* Observations — counted here, asserted only in the test body. */
static uint32_t    g_close_calls;
static bool        g_script_done_at_close;  /* true: peer closed it, not us */
static uint32_t    g_sim_idle_ms;            /* sum of timed-out recv waits */
static uint32_t    g_sim_now_ms;             /* uptime_ms op: the simulated clock */
static uint32_t    g_ms_per_data_read;       /* clock advance per data read */
static uint32_t    g_conn_open_ms;           /* clock at accept */
static uint32_t    g_sim_now_ms_at_close;
static uint32_t    g_sim_idle_ms_at_close;
static uint32_t    g_recv_calls;
static uint32_t    g_last_recv_timeout_ms;
static uint32_t    g_checkins;
static uint32_t    g_tp_calls;
static uds_session_type_t g_session_at_last_tp;

/* [EDS#409] Connection handles, and the second tester. */
#define CONN_A ((void *)(uintptr_t)0xCAFEBABEU)
#define CONN_B ((void *)(uintptr_t)0xB0B0B0B0U)

static bool        g_b_armed;          /* a second tester connects */
static uint32_t    g_b_arrive_ms;      /* when it connects */
static uint32_t    g_b_connects;       /* how many times it connects (backoff test) */
static uint32_t    g_b_given;          /* times handed to the server */
static uint32_t    g_b_given_ms;
static recv_step_t g_b_steps[8];
static uint32_t    g_b_step_count;
static uint32_t    g_b_step_idx;
static size_t      g_b_step_off;
static uint32_t    g_b_step_rep;
static uint32_t    g_b_ra_code;        /* last routing activation response code to B */
static uint32_t    g_b_ra_ms;          /* when it was sent */
static uint32_t    g_b_ra_count;
static uint32_t    g_b_closed;
static uint32_t    g_b_closed_ms;
static uint32_t    g_a_closed;
static uint32_t    g_a_closed_ms;
static uint32_t    g_a_alive_reqs;     /* 0x0007 sent to A */
static uint32_t    g_a_alive_req_ms;
static uint32_t    g_checkins_at_alive_req;
static uint32_t    g_checkins_at_b_ra;
static uint32_t    g_b_resp_count;     /* UDS responses sent to B */
static uint32_t    g_max_a_recv_timeout_ms; /* longest wait the server asked of A */

static bool script_done(void)
{
    return g_step_idx >= g_step_count;
}

static void script_reset(void)
{
    memset(g_steps, 0, sizeof(g_steps));
    g_step_count = 0U;
    g_step_idx   = 0U;
    g_step_off   = 0U;
    g_step_rep   = 0U;
}

static void add_step(step_kind_t kind, const uint8_t *data, size_t len, uint32_t repeat)
{
    if (g_step_count >= MAX_STEPS) {
        TEST_FAIL_MESSAGE("test script too long");
        return;
    }
    g_steps[g_step_count].kind   = kind;
    g_steps[g_step_count].data   = data;
    g_steps[g_step_count].len    = len;
    g_steps[g_step_count].repeat = repeat;
    g_step_count++;
}

static void add_data(const uint8_t *data, size_t len)  { add_step(STEP_DATA, data, len, 1U); }
static void add_timeouts(uint32_t n)                   { add_step(STEP_TIMEOUT, NULL, 0U, n); }
static void add_error(void)                            { add_step(STEP_ERROR, NULL, 0U, 1U); }

static int mock_tcp_listen(uint16_t port, void **server_ctx)
{
    (void)port;
    *server_ctx = (void *)(uintptr_t)0xDEADBEEFU;
    return 0;
}

static void give_b(void **conn_ctx)
{
    g_b_given++;
    g_b_given_ms  = g_sim_now_ms;
    g_b_step_idx  = 0U;
    g_b_step_off  = 0U;
    g_b_step_rep  = 0U;
    *conn_ctx     = CONN_B;
}

static int mock_tcp_accept(void *server_ctx, void **conn_ctx, uint32_t timeout_ms)
{
    (void)server_ctx;
    /* [EDS#409] A non-blocking check while A is connected: B, once it has
     * connected, else "nothing pending". It leaves every other counter
     * alone, so the single-connection tests see the same accept calls. */
    if (timeout_ms == 0U) {
        if (g_b_armed && (g_b_given < g_b_connects) && (g_sim_now_ms >= g_b_arrive_ms)) {
            give_b(conn_ctx);
            return 0;
        }
        return -11;
    }
    g_accept_calls++;
    if (g_accept_timeouts > 0U) {
        g_accept_timeouts--;
        return -11; /* poll timeout, as zephyr_tcp_accept() reports it */
    }
    if (g_conn_given || (g_step_count == 0U)) {
        /* [EDS#409] B waited in the listen backlog: the blocking accept
         * returns it once A is gone (at once if it connected meanwhile,
         * else when it connects). */
        if (g_b_armed && (g_b_given < g_b_connects)) {
            if (g_sim_now_ms < g_b_arrive_ms) {
                g_sim_now_ms = g_b_arrive_ms;
            }
            give_b(conn_ctx);
            return 0;
        }
        /* Scenario over: leave eds_doip_server_run() for good. */
        longjmp(g_server_exit, 1);
    }
    g_conn_given = true;
    g_conn_open_ms = g_sim_now_ms;
    *conn_ctx = CONN_A;
    return 0;
}

/* [EDS#423] First 3 bytes of every UDS response the server sends, in order. */
#define MAX_RESPS 64U
static uint8_t  g_resp[MAX_RESPS][3];
static uint32_t g_resp_count;

/* [EDS#571] Generic header NACK codes the server sent, in order, and any
 * diagnostic NACK (0x8003) frames. */
#define MAX_HDR_NACKS 16U
static uint8_t  g_hdr_nack[MAX_HDR_NACKS];
static uint32_t g_hdr_nack_count;
static uint32_t g_diag_nack_count;

static int mock_tcp_send(void *conn_ctx, const uint8_t *data, size_t len)
{
    /* [EDS#409] Per-connection observations. */
    if ((conn_ctx == CONN_B) && (len >= (size_t)(DOIP_HEADER_LEN + 5U)) &&
        (data[2] == 0x00U) && (data[3] == 0x06U)) {
        g_b_ra_code = data[DOIP_HEADER_LEN + 4U];
        g_b_ra_ms   = g_sim_now_ms;
        g_b_ra_count++;
        g_checkins_at_b_ra = g_checkins;
    }
    if ((conn_ctx == CONN_B) && (len >= 4U) && (data[2] == 0x80U) && (data[3] == 0x01U)) {
        g_b_resp_count++;
    }
    if ((conn_ctx == CONN_A) && (len == (size_t)DOIP_HEADER_LEN) &&
        (data[2] == 0x00U) && (data[3] == 0x07U)) {
        g_a_alive_reqs++;
        g_a_alive_req_ms = g_sim_now_ms;
        g_checkins_at_alive_req = g_checkins;
    }
    if ((len == (size_t)(DOIP_HEADER_LEN + 1U)) && (data[2] == 0x00U) && (data[3] == 0x00U) &&
        (g_hdr_nack_count < MAX_HDR_NACKS)) {
        g_hdr_nack[g_hdr_nack_count++] = data[DOIP_HEADER_LEN];
    }
    if ((len >= 4U) && (data[2] == 0x80U) && (data[3] == 0x03U)) {
        g_diag_nack_count++;
    }
    /* A DiagnosticMessage (0x8001) from us: header, 4 address bytes, UDS. */
    if ((len >= (size_t)(DOIP_HEADER_LEN + 5U)) &&
        (data[2] == 0x80U) && (data[3] == 0x01U) && (g_resp_count < MAX_RESPS)) {
        const uint8_t *uds = &data[DOIP_HEADER_LEN + 4U];
        size_t ulen = len - (size_t)(DOIP_HEADER_LEN + 4U);
        g_resp[g_resp_count][0] = uds[0];
        g_resp[g_resp_count][1] = (ulen > 1U) ? uds[1] : 0U;
        g_resp[g_resp_count][2] = (ulen > 2U) ? uds[2] : 0U;
        g_resp_count++;
    }
    return (int)len;
}

static int b_recv(uint8_t *buf, size_t buf_len, uint32_t timeout_ms)
{
    if (g_b_step_idx >= g_b_step_count) {
        return 0; /* B closed */
    }
    recv_step_t *st = &g_b_steps[g_b_step_idx];
    if (st->kind == STEP_DATA) {
        size_t left = st->len - g_b_step_off;
        size_t n    = (left < buf_len) ? left : buf_len;
        memcpy(buf, &st->data[g_b_step_off], n);
        g_b_step_off += n;
        if (g_b_step_off >= st->len) {
            g_b_step_idx++;
            g_b_step_off = 0U;
        }
        return (int)n;
    }
    if (st->kind == STEP_TIMEOUT) {
        g_sim_now_ms += timeout_ms;
        g_b_step_rep++;
        if (g_b_step_rep >= st->repeat) {
            g_b_step_idx++;
            g_b_step_rep = 0U;
        }
        return DOIP_TCP_RECV_TIMEOUT;
    }
    g_b_step_idx++;
    return TEST_RECV_HARD_ERROR;
}

static void b_add(step_kind_t kind, const uint8_t *data, size_t len, uint32_t repeat)
{
    if (g_b_step_count >= (uint32_t)(sizeof(g_b_steps) / sizeof(g_b_steps[0]))) {
        TEST_FAIL_MESSAGE("B script too long");
        return;
    }
    g_b_steps[g_b_step_count].kind   = kind;
    g_b_steps[g_b_step_count].data   = data;
    g_b_steps[g_b_step_count].len    = len;
    g_b_steps[g_b_step_count].repeat = repeat;
    g_b_step_count++;
}

static int mock_tcp_recv(void *conn_ctx, uint8_t *buf, size_t buf_len, uint32_t timeout_ms)
{
    if (conn_ctx == CONN_B) {
        return b_recv(buf, buf_len, timeout_ms);
    }
    g_recv_calls++;
    g_last_recv_timeout_ms = timeout_ms;
    if (timeout_ms > g_max_a_recv_timeout_ms) {
        g_max_a_recv_timeout_ms = timeout_ms;
    }

    if (script_done()) {
        return 0; /* peer closed cleanly */
    }

    recv_step_t *st = &g_steps[g_step_idx];
    switch (st->kind) {
    case STEP_DATA: {
        size_t left = st->len - g_step_off;
        size_t n    = (left < buf_len) ? left : buf_len;
        if ((st->chunk > 0U) && (n > st->chunk)) {
            n = st->chunk;
        }
        memcpy(buf, &st->data[g_step_off], n);
        g_step_off += n;
        g_sim_now_ms += g_ms_per_data_read;
        if (g_step_off >= st->len) {
            g_step_idx++;
            g_step_off = 0U;
        }
        return (int)n;
    }
    case STEP_TIMEOUT:
        g_sim_idle_ms += timeout_ms;
        g_sim_now_ms  += timeout_ms;
        g_step_rep++;
        if (g_step_rep >= st->repeat) {
            g_step_idx++;
            g_step_rep = 0U;
        }
        return DOIP_TCP_RECV_TIMEOUT;
    case STEP_ERROR:
    default:
        g_step_idx++;
        g_step_rep = 0U;
        return TEST_RECV_HARD_ERROR;
    }
}

static void mock_tcp_close(void *conn_ctx)
{
    if (conn_ctx == CONN_B) {
        g_b_closed++;
        g_b_closed_ms = g_sim_now_ms;
        return;
    }
    g_a_closed++;
    g_a_closed_ms = g_sim_now_ms;
    g_close_calls++;
    g_script_done_at_close  = script_done();
    g_sim_idle_ms_at_close  = g_sim_idle_ms;
    g_sim_now_ms_at_close   = g_sim_now_ms;
}

static void mock_tcp_server_close(void *server_ctx)
{
    (void)server_ctx;
}

static uint32_t mock_uptime_ms(void)
{
    return g_sim_now_ms;
}

/* [EDS#434] ecu_reset op: records instead of resetting, then returns (as
 * for an unsupported type), so the server carries on with the script. */
static uint32_t g_reset_calls;
static uint8_t  g_reset_type;
static uint32_t g_resp_count_at_reset;
static bool     g_locked_at_reset;
static bool     g_locked;

static void mock_ecu_reset(uint8_t reset_type);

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

static void checkin_cb(void)
{
    g_checkins++;
}

/* =========================================================================
 * UDS context: one TesterPresent handler that records the session it ran in
 * ========================================================================= */

static uds_session_ctx_t   g_session_ctx;
static uds_security_ctx_t  g_security_ctx;
static uds_server_ctx_t    g_uds_ctx;

static uds_status_t handler_tester_present(uds_server_ctx_t *ctx,
                                            const uds_msg_buf_t *req,
                                            uds_msg_buf_t *resp)
{
    (void)req;
    g_tp_calls++;
    (void)uds_session_get_active(ctx->cfg.session_ctx, &g_session_at_last_tp);
    resp->data[0] = 0x7EU;
    resp->data[1] = 0x00U;
    resp->length  = 2U;
    return UDS_STATUS_OK;
}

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
    *out_seed_len = 1U;
    return UDS_STATUS_OK;
}

/* [EDS#423] A service that answers 7F 22 78 and finishes later, as
 * RequestDownload's chunked erase does. */
static uds_status_t handler_pending_0x22(uds_server_ctx_t *ctx,
                                          const uds_msg_buf_t *req,
                                          uds_msg_buf_t *resp)
{
    (void)ctx; (void)req;
    resp->data[0] = 0x7FU;
    resp->data[1] = 0x22U;
    resp->data[2] = 0x78U;
    resp->length  = 3U;
    return UDS_STATUS_OK;
}

/* [EDS#423] Scripted continuation: g_pending_left more 0x78 frames, then
 * the final 62 response; or 0x78 forever when g_pending_forever. Each call
 * advances the simulated clock by g_pending_step_ms (one erase step). */
static uint32_t g_pending_calls;
static uint32_t g_pending_left;
static bool     g_pending_forever;
static uint32_t g_pending_step_ms;
static uint32_t g_pending_calls_unlocked;
static uint32_t g_checkins_at_pending;

static void mock_ecu_reset(uint8_t reset_type)
{
    g_reset_calls++;
    g_reset_type          = reset_type;
    g_resp_count_at_reset = g_resp_count;
    g_locked_at_reset     = g_locked;
}

static void lock_cb(void)   { g_locked = true; }
static void unlock_cb(void) { g_locked = false; }

static bool pending_cb(uds_msg_buf_t *out)
{
    g_pending_calls++;
    if (!g_locked) {
        g_pending_calls_unlocked++;
    }
    g_checkins_at_pending = g_checkins;
    g_sim_now_ms += g_pending_step_ms;
    /* A server that never bounds the phase would loop here forever: leave
     * the server instead, so the test fails on the call count, not a hang. */
    if (g_pending_forever && (g_pending_calls > 1000U)) {
        longjmp(g_server_exit, 1);
    }
    out->data[0] = 0x7FU;
    out->data[1] = 0x22U;
    out->data[2] = 0x78U;
    out->length  = 3U;
    if (!g_pending_forever) {
        if (g_pending_left == 0U) {
            out->data[0] = 0x62U;
            out->data[1] = 0xF1U;
            out->data[2] = 0x90U;
        } else {
            g_pending_left--;
        }
    }
    return true;
}

/* [EDS#282] A server-side pending job behind 31 01 F0 00: g_job_left steps
 * in progress, then 71 01 F0 00; or forever. Each step advances the
 * simulated clock by g_job_step_ms and declares a 4000 ms worst case. */
static uint32_t g_job_left;
static bool     g_job_forever;
static uint32_t g_job_step_ms;
static uint32_t g_job_steps;
static uint32_t g_job_steps_unlocked;
static uint32_t g_job_aborts;

static uds_step_result_t job_step(uds_msg_buf_t *final_resp, uds_nrc_t *nrc)
{
    (void)nrc;
    g_job_steps++;
    if (!g_locked) {
        g_job_steps_unlocked++;
    }
    g_sim_now_ms += g_job_step_ms;
    if (g_job_steps > 1000U) {
        longjmp(g_server_exit, 1);   /* fail on counts, not a hang */
    }
    if (g_job_forever || (g_job_left > 0U)) {
        if (g_job_left > 0U) {
            g_job_left--;
        }
        return UDS_STEP_IN_PROGRESS;
    }
    final_resp->data[0] = 0x71U;
    final_resp->data[1] = 0x01U;
    final_resp->data[2] = 0xF0U;
    final_resp->data[3] = 0x00U;
    final_resp->length  = 4U;
    return UDS_STEP_DONE;
}

static void job_abort(void)
{
    g_job_aborts++;
}

static uds_status_t handler_deferring_0x31(uds_server_ctx_t *ctx,
                                            const uds_msg_buf_t *req,
                                            uds_msg_buf_t *resp)
{
    static const uds_pending_job_t job = {
        .sid = 0x31U, .step_max_ms = 4000U, .step = job_step, .abort = job_abort,
    };
    (void)req;
    return uds_server_defer(ctx, &job, resp);
}

static uds_server_ctx_t *uds_ctx(void)
{
    static bool done;
    if (!done) {
        static const uds_service_entry_t table[] = {
            { 0x3EU, handler_tester_present, false },
            { 0x22U, handler_pending_0x22, false },
            { 0x11U, uds_service_0x11_handler, true },   /* [EDS#434] */
            { 0x31U, handler_deferring_0x31, true },     /* [EDS#282] */
            { 0x10U, uds_service_0x10_handler, true },   /* [EDS#197] */
            { 0x85U, uds_service_0x85_handler, true },   /* [EDS#197] non-default only */
        };
        static const uds_security_cfg_t sec_cfg = {
            .max_attempts     = 3U,
            .lockout_ms       = 10000U,
            .key_validate_cb  = stub_key_validate,
            .seed_generate_cb = stub_seed_gen,
        };
        uds_server_cfg_t srv_cfg = {
            .p2_server_max_ms      = 50U,
            .p2_star_server_max_ms = 5000U,
            .session_ctx           = &g_session_ctx,
            .security_ctx          = &g_security_ctx,
            .service_table         = table,
            .service_table_count   = 6U,
            .access_table          = NULL,
            .access_table_count    = 0U,
        };
        (void)uds_session_init(&g_session_ctx, 5000U);
        (void)uds_security_init(&g_security_ctx, &sec_cfg);
        (void)uds_server_init(&g_uds_ctx, &srv_cfg);
        done = true;
    }
    return &g_uds_ctx;
}

/* =========================================================================
 * Frames
 * ========================================================================= */

static const uint8_t k_routing_activation[] = {
    0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x07U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
};

/* ReadDataByIdentifier F190, answered through the pending handler above. */
static const uint8_t k_rdbi_pending[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x07U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x22U, 0xF1U, 0x90U,
};

/* [EDS#282] RoutineControl start F000, answered through the deferring
 * handler above. */
static const uint8_t k_routine_pending[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x08U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x31U, 0x01U, 0xF0U, 0x00U,
};

/* [EDS#434] ECUReset hardReset, and the same with the suppress bit. */
static const uint8_t k_ecu_reset_hard[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x11U, 0x01U,
};
static const uint8_t k_ecu_reset_hard_suppressed[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x11U, 0x81U,
};

/* [EDS#197] DiagnosticSessionControl extendedDiagnosticSession. */
static const uint8_t k_extended_session[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x10U, 0x03U,
};

static const uint8_t k_tester_present[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),    (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x3EU, 0x00U,
};

/* [EDS#409] Second tester's routing activation and TesterPresent, and
 * the first tester's alive check response. */
#define TEST_TESTER_B_ADDR (0x0E81U)
static const uint8_t k_routing_activation_b[] = {
    0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x07U,
    (uint8_t)(TEST_TESTER_B_ADDR >> 8U), (uint8_t)(TEST_TESTER_B_ADDR & 0xFFU),
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
};
/* [EDS#694] A newcomer that uses the SAME source address as the current one. */
static const uint8_t k_routing_activation_same_sa[] = {
    0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x07U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
};
static const uint8_t k_tester_present_b[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U,
    (uint8_t)(TEST_TESTER_B_ADDR >> 8U), (uint8_t)(TEST_TESTER_B_ADDR & 0xFFU),
    (uint8_t)(TEST_ECU_ADDR >> 8U),      (uint8_t)(TEST_ECU_ADDR & 0xFFU),
    0x3EU, 0x00U,
};
static const uint8_t k_alive_check_resp[] = {
    0x02U, 0xFDU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x02U,
    (uint8_t)(TEST_TESTER_ADDR >> 8U), (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
};

/* DiagnosticMessage header announcing a 300-byte payload — only the
 * header; the payload is fed one byte per read (EDS#193 trickle). */
static const uint8_t k_diag_hdr_300[] = {
    0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x00U, 0x01U, 0x2CU,
};

/* =========================================================================
 * Harness
 * ========================================================================= */

static doip_server_state_t g_doip;

static void reset_observations(void)
{
    script_reset();
    g_accept_timeouts       = 0U;
    g_conn_given            = false;
    g_accept_calls          = 0U;
    g_close_calls           = 0U;
    g_script_done_at_close  = false;
    g_sim_idle_ms           = 0U;
    g_sim_idle_ms_at_close  = 0U;
    g_sim_now_ms            = 0U;
    g_ms_per_data_read      = 0U;
    g_conn_open_ms          = 0U;
    g_sim_now_ms_at_close   = 0U;
    g_recv_calls            = 0U;
    g_last_recv_timeout_ms  = 0U;
    g_checkins              = 0U;
    g_tp_calls              = 0U;
    g_session_at_last_tp    = UDS_SESSION_DEFAULT;
    g_b_armed               = false;   /* [EDS#409] */
    g_b_arrive_ms           = 0U;
    g_b_connects            = 1U;
    g_b_given               = 0U;
    g_b_given_ms            = 0U;
    memset(g_b_steps, 0, sizeof(g_b_steps));
    g_b_step_count          = 0U;
    g_b_step_idx            = 0U;
    g_b_step_off            = 0U;
    g_b_step_rep            = 0U;
    g_b_ra_code             = 0xFFFFU;
    g_b_ra_ms               = 0U;
    g_b_ra_count            = 0U;
    g_b_closed              = 0U;
    g_b_closed_ms           = 0U;
    g_a_closed              = 0U;
    g_a_closed_ms           = 0U;
    g_a_alive_reqs          = 0U;
    g_a_alive_req_ms        = 0U;
    g_checkins_at_alive_req = 0U;
    g_checkins_at_b_ra      = 0U;
    g_b_resp_count          = 0U;

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_doip_register_platform(&g_mock_ops));
    eds_doip_set_checkin_callback(NULL);
    eds_doip_set_pending_callback(NULL);
    eds_doip_set_lock_callbacks(NULL, NULL);
    g_resp_count             = 0U;
    g_hdr_nack_count         = 0U;   /* [EDS#571] */
    g_diag_nack_count        = 0U;
    g_pending_calls          = 0U;
    g_pending_left           = 0U;
    g_pending_forever        = false;
    g_pending_step_ms        = 0U;
    g_locked                 = false;
    g_pending_calls_unlocked = 0U;
    g_checkins_at_pending    = 0U;
    g_reset_calls            = 0U;
    g_reset_type             = 0U;
    g_resp_count_at_reset    = 0U;
    g_locked_at_reset        = false;
    g_job_left               = 0U;
    g_job_forever            = false;
    g_job_step_ms            = 0U;
    g_job_steps              = 0U;
    g_job_steps_unlocked     = 0U;
    g_job_aborts             = 0U;
    uds_server_pending_abort(uds_ctx());
    g_job_aborts             = 0U;
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_doip_server_init(&g_doip, TEST_ECU_ADDR));

    /* Every scenario starts in the extended session so a test can see
     * whether a disconnect's EDS#191 reset ran in between two requests. */
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_DEFAULT);
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_EXTENDED);
}

/* Run the server until the scripted scenario has played out. */
static void run_server(void)
{
    if (setjmp(g_server_exit) == 0) {
        (void)eds_doip_server_run(&g_doip, uds_ctx(), DOIP_PORT);
        TEST_FAIL_MESSAGE("eds_doip_server_run() returned unexpectedly");
    }
}

/* =========================================================================
 * Inactivity (EDS#400)
 * ========================================================================= */

/* A tester pausing 3 s between two requests — the TesterPresent keep-alive
 * pattern — keeps its connection, and with it its session. */
ZTEST(doip_lifecycle_suite, test_doip_idle_gap_holds_session)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_tester_present, sizeof(k_tester_present));
    add_timeouts(3000U / DOIP_IDLE_POLL_MS);
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(2U, g_tp_calls,
        "TesterPresent after a 3 s idle gap was never dispatched: "
        "the server dropped an idle connection (EDS#400)");
    EXPECT_TRUE_MSG(g_session_at_last_tp == UDS_SESSION_EXTENDED,
        "session was reset across the idle gap (EDS#400)");
    EXPECT_TRUE_MSG(g_script_done_at_close,
        "server closed the connection before the peer did");
}

/* A connection silent after routing activation is closed after ISO 13400-2
 * T_TCP_General_Inactivity (5 min by default) — not before, and not never. */
ZTEST(doip_lifecycle_suite, test_doip_general_inactivity_closes_at_iso_default)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(2U * DOIP_GENERAL_INACTIVITY_POLLS);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_close_calls);
    EXPECT_TRUE_MSG(!g_script_done_at_close,
        "silent connection was never closed for inactivity");
    EXPECT_EQ_MSG(
        DOIP_GENERAL_INACTIVITY_POLLS * DOIP_IDLE_POLL_MS, g_sim_idle_ms_at_close,
        "idle connection closed at the wrong time (EDS#400)");
    EXPECT_TRUE_MSG(g_sim_idle_ms_at_close >= 300000U,
        "default general inactivity is below the ISO 13400-2 5 min default");
}

/* A client that connects and never activates routing is released after
 * ISO 13400-2 T_TCP_Initial_Inactivity (2 s) — the fast release the old
 * 150 ms read timeout gave every idle connection is kept for this case. */
ZTEST(doip_lifecycle_suite, test_doip_initial_inactivity_without_routing_activation)
{
    reset_observations();
    add_timeouts(100U);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_close_calls);
    EXPECT_EQ_MSG(2000U, g_sim_idle_ms_at_close,
        "connection without routing activation not released at 2 s");
}

/* Total idleness per connection is bounded, so a client sending one frame
 * just inside every inactivity window still cannot hold the single serial
 * slot indefinitely. */
ZTEST(doip_lifecycle_suite, test_doip_connection_idle_budget_bounds_lifetime)
{
    const uint32_t gap = DOIP_GENERAL_INACTIVITY_POLLS - 1U;
    const uint32_t gaps_needed =
        (DOIP_MAX_CONNECTION_IDLE_POLLS + gap - 1U) / gap;

    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    for (uint32_t i = 0U; i < (gaps_needed + 2U); i++) {
        add_timeouts(gap);
        add_data(k_tester_present, sizeof(k_tester_present));
    }
    run_server();

    EXPECT_TRUE_MSG(!g_script_done_at_close,
        "slow-but-live client held the connection past the idle budget");
    TEST_ASSERT_EQUAL_UINT32(DOIP_MAX_CONNECTION_IDLE_POLLS * DOIP_IDLE_POLL_MS,
                             g_sim_idle_ms_at_close);
    TEST_ASSERT_EQUAL_UINT32(gaps_needed - 1U, g_tp_calls);
}

/* =========================================================================
 * Guards that must not regress
 * ========================================================================= */

/* Once a frame has started, a stall still ends the connection on the first
 * DOIP_TCP_RECV_TIMEOUT_MS read — the long idle wait applies only between
 * frames. */
ZTEST(doip_lifecycle_suite, test_doip_partial_frame_stall_still_closes_fast)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_tester_present, 3U);
    add_timeouts(10U);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_close_calls);
    TEST_ASSERT_EQUAL_UINT32(DOIP_TCP_RECV_TIMEOUT_MS, g_sim_idle_ms_at_close);
    TEST_ASSERT_EQUAL_UINT32(DOIP_TCP_RECV_TIMEOUT_MS, g_last_recv_timeout_ms);
}

/* A dead socket is not mistaken for a quiet one: a hard recv error while
 * waiting for the next frame closes at once instead of burning idle polls. */
ZTEST(doip_lifecycle_suite, test_doip_hard_error_while_idle_closes_immediately)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_error();
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_close_calls);
    TEST_ASSERT_EQUAL_UINT32(0U, g_tp_calls);
    TEST_ASSERT_EQUAL_UINT32(0U, g_sim_idle_ms_at_close);
}

/* [EDS#193] A payload trickled one byte per read still hits the read-attempt
 * cap and is never dispatched. */
ZTEST(doip_lifecycle_suite, test_doip_payload_trickle_still_capped)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_diag_hdr_300, sizeof(k_diag_hdr_300));
    static const uint8_t payload[300];
    add_data(payload, sizeof(payload));
    g_steps[g_step_count - 1U].chunk = 1U;
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_close_calls);
    TEST_ASSERT_EQUAL_UINT32(0U, g_tp_calls);
    TEST_ASSERT_FALSE(g_script_done_at_close);
}

/* =========================================================================
 * Connection lifetime (EDS#412)
 * ========================================================================= */

/* Enough TesterPresent frames for either test below. The old cap counted
 * frames whatever the SID, so each stands in for a TransferData block. */
#define LIFETIME_TEST_MAX_FRAMES (2100U)
static uint8_t g_many_tp[LIFETIME_TEST_MAX_FRAMES * sizeof(k_tester_present)];

static void add_tester_presents(uint32_t n)
{
    for (uint32_t i = 0U; i < n; i++) {
        memcpy(&g_many_tp[i * sizeof(k_tester_present)], k_tester_present,
               sizeof(k_tester_present));
    }
    add_data(g_many_tp, (size_t)n * sizeof(k_tester_present));
}

/* A 2 MB download (2000 x 1 KB blocks) finishes on one connection, with
 * its session intact. The EDS#218 frame cap closed the connection after 500
 * frames, ~0.5 MB, and reset session and security with it. */
ZTEST(doip_lifecycle_suite, test_doip_long_download_not_cut_off)
{
    const uint32_t blocks = 2000U;

    reset_observations();
    g_ms_per_data_read = 5U;    /* 10 ms per frame: 20 s for the download */
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_tester_presents(blocks);
    run_server();

    EXPECT_EQ_MSG(blocks, g_tp_calls,
        "download cut off: the server closed the connection after a count of "
        "frames, not a time (EDS#412)");
    EXPECT_TRUE_MSG(g_script_done_at_close,
        "server closed a 20 s download before the tester did (EDS#412)");
    EXPECT_TRUE_MSG(g_session_at_last_tp == UDS_SESSION_EXTENDED,
        "session was reset during the download (EDS#412)");
    EXPECT_EQ_MSG(0U, g_doip.connections_lifetime_capped,
        "a 20 s connection was counted as lifetime-capped");
}

/* [EDS#218] The protection the frame cap gave must survive its removal: a
 * client sending a frame every 900 ms is never idle, so no idle bound ever
 * fires, and only the connection lifetime frees the slot. The clock starts
 * just below UINT32_MAX and wraps mid-connection. */
ZTEST(doip_lifecycle_suite, test_doip_busy_client_loses_slot_at_lifetime)
{
    const uint32_t frame_ms = 900U;
    const uint32_t frames   = (DOIP_MAX_CONNECTION_LIFETIME_MS / frame_ms) + 50U;

    EXPECT_TRUE_MSG(frames <= LIFETIME_TEST_MAX_FRAMES,
        "test buffer too small for DOIP_MAX_CONNECTION_LIFETIME_MS");
    reset_observations();
    g_sim_now_ms       = 0xFFF00000U;   /* wraps ~17 min into the connection */
    g_ms_per_data_read = frame_ms / 2U; /* header read + payload read */
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_tester_presents(frames);
    run_server();

    const uint32_t age = g_sim_now_ms_at_close - g_conn_open_ms;

    EXPECT_TRUE_MSG(!g_script_done_at_close,
        "a never-idle client held the single connection slot past "
        "DOIP_MAX_CONNECTION_LIFETIME_MS (EDS#218 protection lost)");
    EXPECT_EQ_MSG(0U, g_sim_idle_ms,
        "client went idle: the test no longer isolates the lifetime bound");
    EXPECT_TRUE_MSG(age >= DOIP_MAX_CONNECTION_LIFETIME_MS,
        "connection closed before DOIP_MAX_CONNECTION_LIFETIME_MS");
    EXPECT_TRUE_MSG(age < (DOIP_MAX_CONNECTION_LIFETIME_MS + frame_ms),
        "connection outlived DOIP_MAX_CONNECTION_LIFETIME_MS by more than one frame");
    EXPECT_EQ_MSG(1U, g_doip.connections_lifetime_capped,
        "lifetime close not counted in connections_lifetime_capped");
}

/* =========================================================================
 * Response-pending continuation (EDS#423)
 * ========================================================================= */

/* No continuation registered: the server sends the 7F 22 78 and nothing
 * more, as before, and goes on serving the connection. */
ZTEST(doip_lifecycle_suite, test_doip_pending_without_callback_sends_only_0x78)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_rdbi_pending, sizeof(k_rdbi_pending));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(2U, g_resp_count, "unexpected response count without a continuation");
    EXPECT_EQ_MSG(0x78U, g_resp[0][2], "first response is not the 0x78");
    EXPECT_EQ_MSG(0x7EU, g_resp[1][0], "connection not served after the 0x78");
}

/* With a continuation: the 0x78 from dispatch, two more from the
 * continuation, then the final response, in that order, each continuation
 * call made inside the lock pair and after a check-in. Before EDS#423 the
 * tester got the first 0x78 and never a final response. */
ZTEST(doip_lifecycle_suite, test_doip_pending_callback_completes_exchange)
{
    reset_observations();
    eds_doip_set_lock_callbacks(lock_cb, unlock_cb);
    eds_doip_set_checkin_callback(checkin_cb);
    eds_doip_set_pending_callback(pending_cb);
    g_pending_left = 2U;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_rdbi_pending, sizeof(k_rdbi_pending));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(3U, g_pending_calls, "continuation not driven to the final response");
    EXPECT_EQ_MSG(5U, g_resp_count, "wrong number of responses sent");
    EXPECT_EQ_MSG(0x78U, g_resp[0][2], "response 1 is not 0x78");
    EXPECT_EQ_MSG(0x78U, g_resp[1][2], "response 2 is not 0x78");
    EXPECT_EQ_MSG(0x78U, g_resp[2][2], "response 3 is not 0x78");
    EXPECT_EQ_MSG(0x62U, g_resp[3][0], "final response missing (EDS#423)");
    EXPECT_EQ_MSG(0x7EU, g_resp[4][0], "connection not served after the exchange");
    EXPECT_EQ_MSG(0U, g_pending_calls_unlocked,
        "continuation called outside the EDS#353 lock pair");
    EXPECT_TRUE_MSG(g_checkins_at_pending > 0U,
        "no supervision check-in during the pending phase");
}

/* A continuation that never finishes is cut off at DOIP_MAX_PENDING_MS and
 * the connection closed, so a stuck job cannot hold the slot. */
ZTEST(doip_lifecycle_suite, test_doip_pending_phase_is_time_bounded)
{
    const uint32_t step_ms = 4000U;

    reset_observations();
    eds_doip_set_pending_callback(pending_cb);
    g_pending_forever = true;
    g_pending_step_ms = step_ms;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_rdbi_pending, sizeof(k_rdbi_pending));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_TRUE_MSG(!g_script_done_at_close,
        "stuck response-pending phase never ended (EDS#423)");
    EXPECT_EQ_MSG(DOIP_MAX_PENDING_MS / step_ms, g_pending_calls,
        "pending phase not bounded at DOIP_MAX_PENDING_MS");
}

/* [EDS#282] No callback registered and a job deferred in the server: the
 * DoIP server polls it inside the lock pair, sends a 0x78 after each 4 s
 * step and then the final response, and serves the connection after. */
ZTEST(doip_lifecycle_suite, test_doip_server_job_polled_to_final)
{
    reset_observations();
    eds_doip_set_lock_callbacks(lock_cb, unlock_cb);
    g_job_left    = 2U;
    g_job_step_ms = 4000U;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_routine_pending, sizeof(k_routine_pending));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(3U, g_job_steps, "job not driven to the final response");
    EXPECT_EQ_MSG(5U, g_resp_count, "wrong number of responses sent");
    EXPECT_EQ_MSG(0x78U, g_resp[0][2], "response 1 is not 0x78");
    EXPECT_EQ_MSG(0x78U, g_resp[1][2], "response 2 is not 0x78");
    EXPECT_EQ_MSG(0x78U, g_resp[2][2], "response 3 is not 0x78");
    EXPECT_EQ_MSG(0x71U, g_resp[3][0], "final response missing (EDS#282)");
    EXPECT_EQ_MSG(0x7EU, g_resp[4][0], "connection not served after the job");
    EXPECT_EQ_MSG(0U, g_job_steps_unlocked, "step run outside the EDS#353 lock pair");
    EXPECT_EQ_MSG(0U, g_job_aborts, "a completed job was aborted");
}

/* [EDS#282] A job that never ends hits UDS_SERVER_MAX_PENDING_MS (the step
 * credit reaches it before DoIP's own bound): one abort, 7F 31 10, and the
 * connection is served after. */
ZTEST(doip_lifecycle_suite, test_doip_server_job_capped)
{
    reset_observations();
    g_job_forever = true;
    g_job_step_ms = 1000U;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_routine_pending, sizeof(k_routine_pending));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_TRUE_MSG(g_resp_count >= 3U, "too few responses");
    EXPECT_EQ_MSG(0x10U, g_resp[g_resp_count - 2U][2], "cap did not answer 7F 31 10");
    EXPECT_EQ_MSG(0x7EU, g_resp[g_resp_count - 1U][0], "connection not served after the cap");
    EXPECT_EQ_MSG(1U, g_job_aborts, "cap must abort the job exactly once");
    EXPECT_EQ_MSG(UDS_SERVER_MAX_PENDING_MS / 4000U, g_job_steps, "steps until the cap");
}

/* =========================================================================
 * Supervision check-in (EDS#399)
 * ========================================================================= */

/* No client at all: every accept poll wake is a check-in, so an idle
 * server never looks hung to a supervisor. */
ZTEST(doip_lifecycle_suite, test_doip_checkin_while_idle_without_client)
{
    reset_observations();
    eds_doip_set_checkin_callback(checkin_cb);
    g_accept_timeouts = 5U;
    run_server();

    EXPECT_EQ_MSG(5U, g_checkins,
        "idle accept polls did not check in (EDS#399)");
}

/* A connected client that is quiet between requests: every idle poll is a
 * check-in, so the supervisor's window only needs to cover one poll. */
ZTEST(doip_lifecycle_suite, test_doip_checkin_while_connected_idle)
{
    reset_observations();
    eds_doip_set_checkin_callback(checkin_cb);
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(10U);
    run_server();

    /* At least one check-in per recv return. */
    EXPECT_TRUE_MSG(g_checkins >= g_recv_calls,
        "connected idle polls did not check in (EDS#399)");
}

/* NULL clears the callback; the loop runs exactly as without one. */
ZTEST(doip_lifecycle_suite, test_doip_checkin_cleared_is_never_called)
{
    reset_observations();
    eds_doip_set_checkin_callback(checkin_cb);
    eds_doip_set_checkin_callback(NULL);
    g_accept_timeouts = 3U;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(3U);
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    TEST_ASSERT_EQUAL_UINT32(0U, g_checkins);
    TEST_ASSERT_EQUAL_UINT32(1U, g_tp_calls);
}

/* =========================================================================
 * ECUReset performed by the server (EDS#434)
 * ========================================================================= */

/* 11 01: the server sends 51 01, then calls ecu_reset with the type, outside
 * the lock pair. Before EDS#434 nothing called it and the ECU kept running. */
ZTEST(doip_lifecycle_suite, test_doip_ecu_reset_performed_after_response)
{
    reset_observations();
    eds_doip_set_lock_callbacks(lock_cb, unlock_cb);
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_ecu_reset_hard, sizeof(k_ecu_reset_hard));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_reset_calls,
        "ECUReset answered but never performed: ecu_reset op not called (EDS#434)");
    EXPECT_EQ_MSG(0x01U, g_reset_type, "ecu_reset got the wrong reset type");
    EXPECT_EQ_MSG(0x51U, g_resp[0][0], "positive response 51 missing");
    EXPECT_EQ_MSG(1U, g_resp_count_at_reset,
        "reset performed before the 51 01 response was sent");
    EXPECT_TRUE_MSG(!g_locked_at_reset, "ecu_reset called while holding the lock pair");
}

/* 11 81: no response is sent, and the reset is still performed. */
ZTEST(doip_lifecycle_suite, test_doip_ecu_reset_suppressed_response_still_resets)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_ecu_reset_hard_suppressed, sizeof(k_ecu_reset_hard_suppressed));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_reset_calls,
        "suppressed ECUReset never performed (EDS#434)");
    EXPECT_EQ_MSG(0x01U, g_reset_type, "suppress bit leaked into the reset type");
    EXPECT_EQ_MSG(0U, g_resp_count_at_reset, "a response was sent for 11 81");
    EXPECT_EQ_MSG(0x7EU, g_resp[0][0], "connection not served after the reset returned");
}

/* Ordinary requests never reach ecu_reset. */
ZTEST(doip_lifecycle_suite, test_doip_no_reset_without_ecu_reset_request)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_tester_present, sizeof(k_tester_present));
    add_data(k_rdbi_pending, sizeof(k_rdbi_pending));
    run_server();

    EXPECT_EQ_MSG(0U, g_reset_calls, "ecu_reset called without an ECUReset request");
}

/* [SEC-SESS-COMMRESTORE-01] A dropped connection returns the session to
 * DEFAULT, so CommunicationControl and ControlDTCSetting must be reset too
 * (ISO 14229-1:2026 §9.2.1 d)), or the ECU stays silent with DTC recording
 * off after the tester disappears. */
ZTEST(doip_lifecycle_suite, test_doip_disconnect_restores_comm_and_dtc_setting)
{
    uds_comm_mode_t        m = UDS_COMM_MODE_DISABLE_RX_TX;
    uds_dtc_setting_mode_t d = UDS_DTC_SETTING_OFF;

    reset_observations();
    uds_comm_control_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_init(NULL));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_apply(0x03U, 0x03U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_set_dtc_setting(0x02U));
    uds_transfer_ctx_get()->state = UDS_TRANSFER_ACTIVE;   /* [EDS#442] */
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_tester_present, sizeof(k_tester_present));
    add_error();
    run_server();

    (void)uds_comm_control_get_mode(&m);
    (void)uds_comm_control_get_dtc_setting(&d);
    EXPECT_EQ_MSG(UDS_COMM_MODE_ENABLE_RX_TX, m,
        "communication left disabled after DoIP disconnect (SEC-SESS-COMMRESTORE-01)");
    EXPECT_EQ_MSG(UDS_DTC_SETTING_ON, d,
        "DTC setting left off after DoIP disconnect (SEC-SESS-COMMRESTORE-01)");
    EXPECT_EQ_MSG(UDS_TRANSFER_IDLE, uds_transfer_ctx_get()->state,
        "a DoIP disconnect must abort the active transfer (EDS#442)");
}

/* [EDS#635] The disconnect's return to DEFAULT must run under the lock pair:
 * the UDS tick task holds that lock while uds_server_tick_1ms() changes the
 * same session, security and comm-control state. on_session_change fires
 * inside uds_session_transition(), so it sees whether the lock is held. */
static uint32_t g_sess_changes;
static uint32_t g_sess_changes_unlocked;

static void sess_change_cb(uds_session_type_t old_sess, uds_session_type_t new_sess)
{
    (void)old_sess; (void)new_sess;
    g_sess_changes++;
    if (!g_locked) {
        g_sess_changes_unlocked++;
    }
}

ZTEST(doip_lifecycle_suite, test_doip_disconnect_reset_runs_under_lock)
{
    reset_observations();                 /* session is EXTENDED */
    eds_doip_set_lock_callbacks(lock_cb, unlock_cb);
    g_sess_changes          = 0U;
    g_sess_changes_unlocked = 0U;
    g_session_ctx.on_session_change = sess_change_cb;
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_tester_present, sizeof(k_tester_present));
    add_error();
    run_server();
    g_session_ctx.on_session_change = NULL;

    EXPECT_EQ_MSG(1U, g_sess_changes, "disconnect did not return the session to DEFAULT");
    EXPECT_EQ_MSG(0U, g_sess_changes_unlocked,
        "disconnect reset the session outside the lock callbacks (EDS#635)");
    EXPECT_TRUE_MSG(!g_locked, "lock left held after the disconnect");
}

/* =========================================================================
 * Session owner across transports (EDS#197, decision ⬥B)
 * ========================================================================= */

/* Send a 2-byte request on the CAN path (uds_server_process_request_ex(),
 * source 0); return the response's first byte, 0 if none. */
static uint8_t can_send(uint8_t sid, uint8_t sub)
{
    static uds_msg_buf_t req;
    static uds_msg_buf_t resp;

    (void)memset(&req, 0, sizeof(req));
    (void)memset(&resp, 0, sizeof(resp));
    req.data[0] = sid;
    req.data[1] = sub;
    req.length  = 2U;
    (void)uds_server_process_request_ex(uds_ctx(), &req, &resp, UDS_ADDRESSING_PHYSICAL);
    return (resp.length > 0U) ? resp.data[0] : 0U;
}

/* Fail-first for #197 (§8.3 J2): a CAN tester opens the extended session,
 * a DoIP tester connects and drops. The CAN tester's next extended-only
 * request (85 02, ControlDTCSetting off) must still be served. Before J2
 * the DoIP disconnect reset the shared session to DEFAULT, and 85 02 got
 * 7F 85 7F. */
ZTEST(doip_lifecycle_suite, test_doip_disconnect_keeps_can_session)
{
    uds_session_type_t sess = UDS_SESSION_DEFAULT;

    reset_observations();
    uds_comm_control_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_init(NULL));
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_DEFAULT);
    EXPECT_EQ_MSG(0x50U, can_send(0x10U, 0x03U), "CAN 10 03");

    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_error();
    run_server();

    (void)uds_session_get_active(uds_ctx()->cfg.session_ctx, &sess);
    EXPECT_EQ_MSG(UDS_SESSION_EXTENDED, sess,
        "a DoIP disconnect ended the CAN tester's session (EDS#197)");
    EXPECT_EQ_MSG(0xC5U, can_send(0x85U, 0x02U),
        "CAN's extended-only request refused after a DoIP disconnect (EDS#197)");
    EXPECT_EQ_MSG(0x50U, can_send(0x10U, 0x01U), "CAN 10 01");
}

/* The other half of ⬥B: a session DoIP opened still ends with DoIP's
 * connection (EDS#191). */
ZTEST(doip_lifecycle_suite, test_doip_disconnect_ends_doip_session)
{
    uds_session_type_t sess = UDS_SESSION_EXTENDED;

    reset_observations();
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_DEFAULT);
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_extended_session, sizeof(k_extended_session));
    add_error();
    run_server();

    (void)uds_session_get_active(uds_ctx()->cfg.session_ctx, &sess);
    EXPECT_EQ_MSG(UDS_SESSION_DEFAULT, sess, "DoIP's own session survived its disconnect");
    EXPECT_EQ_MSG(0x7FU, can_send(0x85U, 0x02U), "85 02 in DEFAULT");
}

/* =========================================================================
 * Generic header NACK on TCP (EDS#571, ISO 13400-2)
 * ========================================================================= */

/* Bad inverse version byte: NACK 0x00, then the server closes. */
ZTEST(doip_lifecycle_suite, test_doip_bad_header_nack_0x00_then_close)
{
    static const uint8_t bad[] = { 0x02U, 0xFCU, 0x80U, 0x01U, 0x00U, 0x00U, 0x00U, 0x06U };
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(bad, sizeof(bad));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no generic header NACK for a bad pattern (EDS#571)");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_INCORRECT_PATTERN, g_hdr_nack[0], "NACK code for a bad pattern");
    EXPECT_TRUE_MSG(!g_script_done_at_close, "connection not closed after a bad pattern");
    EXPECT_EQ_MSG(0U, g_tp_calls, "a frame after a bad pattern was dispatched");
}

/* The 0xFF default version is for UDP vehicle identification only. */
ZTEST(doip_lifecycle_suite, test_doip_default_version_on_tcp_nack_0x00)
{
    static const uint8_t ff[] = { 0xFFU, 0x00U, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x07U };
    reset_observations();
    add_data(ff, sizeof(ff));
    run_server();
    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no NACK for version 0xFF on TCP");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_INCORRECT_PATTERN, g_hdr_nack[0], "NACK code");
}

/* Unknown payload type: NACK 0x01, payload discarded, connection kept. */
ZTEST(doip_lifecycle_suite, test_doip_unknown_type_nack_0x01_keeps_connection)
{
    static const uint8_t unknown[] = { 0x02U, 0xFDU, 0x12U, 0x34U, 0x00U, 0x00U, 0x00U, 0x02U,
                                       0xAAU, 0xBBU };
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(unknown, sizeof(unknown));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no generic header NACK for an unknown type (EDS#571)");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_UNKNOWN_TYPE, g_hdr_nack[0], "NACK code for an unknown type");
    EXPECT_EQ_MSG(1U, g_tp_calls, "the request after an unknown type was not served");
    EXPECT_TRUE_MSG(g_script_done_at_close, "server closed the connection for an unknown type");
}

/* UDP-only types on TCP are unknown there. */
ZTEST(doip_lifecycle_suite, test_doip_udp_type_on_tcp_nack_0x01)
{
    static const uint8_t vir[] = { 0x02U, 0xFDU, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U };
    reset_observations();
    add_data(vir, sizeof(vir));
    run_server();
    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no NACK for 0x0001 on TCP");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_UNKNOWN_TYPE, g_hdr_nack[0], "NACK code");
}

/* Too large: NACK 0x02 (not a diagnostic NACK), then close. */
ZTEST(doip_lifecycle_suite, test_doip_message_too_large_nack_0x02)
{
    static const uint8_t huge[] = { 0x02U, 0xFDU, 0x80U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U };
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(huge, sizeof(huge));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no generic header NACK for a message too large");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_MSG_TOO_LARGE, g_hdr_nack[0], "NACK code for too large");
    EXPECT_EQ_MSG(0U, g_diag_nack_count, "too large must be a header NACK, not 0x8003 (EDS#571)");
    EXPECT_TRUE_MSG(!g_script_done_at_close, "connection not closed after a message too large");
}

/* Invalid length for the type: NACK 0x04, then close. */
ZTEST(doip_lifecycle_suite, test_doip_invalid_length_nack_0x04)
{
    static const uint8_t ra8[] = { 0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x08U,
                                   0x0EU, 0x80U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
    reset_observations();
    add_data(ra8, sizeof(ra8));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(1U, g_hdr_nack_count, "no NACK for a routing activation of 8 bytes");
    EXPECT_EQ_MSG(DOIP_HDR_NACK_INVALID_LENGTH, g_hdr_nack[0], "NACK code for invalid length");
    EXPECT_TRUE_MSG(!g_script_done_at_close, "connection not closed after an invalid length");
}

/* Valid shapes get no NACK: routing activation with the 4-byte OEM field
 * (11 bytes), and a tester's alive check response (0x0008, 2 bytes). */
ZTEST(doip_lifecycle_suite, test_doip_valid_frames_get_no_header_nack)
{
    static const uint8_t ra11[] = { 0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x0BU,
                                    (uint8_t)(TEST_TESTER_ADDR >> 8U),
                                    (uint8_t)(TEST_TESTER_ADDR & 0xFFU),
                                    0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
                                    0x00U, 0x00U, 0x00U, 0x00U };
    static const uint8_t alive_resp[] = { 0x02U, 0xFDU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x02U,
                                          (uint8_t)(TEST_TESTER_ADDR >> 8U),
                                          (uint8_t)(TEST_TESTER_ADDR & 0xFFU) };
    reset_observations();
    add_data(ra11, sizeof(ra11));
    add_data(alive_resp, sizeof(alive_resp));
    add_data(k_tester_present, sizeof(k_tester_present));
    run_server();

    EXPECT_EQ_MSG(0U, g_hdr_nack_count, "a valid frame got a generic header NACK");
    EXPECT_EQ_MSG(1U, g_tp_calls, "TesterPresent after RA(11) + alive check response not served");
}

ZTEST_SUITE(doip_lifecycle_suite, NULL, NULL, NULL, NULL, NULL);

/* =========================================================================
 * Alive check on contention (EDS#409)
 * ========================================================================= */

/* ISO 13400-2 A_DoIP_Alive_Check. Defined here too when the server header
 * does not, so this file builds on a base without EDS#409 (fail-first). */
#ifndef DOIP_ALIVE_CHECK_TIMEOUT_MS
#define DOIP_ALIVE_CHECK_TIMEOUT_MS (500U)
#endif

/* The longest a waiting tester may wait for its answer: the server notices
 * it at its next wake (at most one idle poll), then the alive check. */
#define TEST_409_MAX_WAIT_MS (DOIP_IDLE_POLL_MS + DOIP_ALIVE_CHECK_TIMEOUT_MS)

/* Fail-first: A activates routing and then goes silent without FIN/RST (a
 * pulled cable). B connects at t = 3 s. Before EDS#409 B sat in the listen
 * backlog until A's 5 min T_TCP_General_Inactivity ran out, far past any
 * tester's routing activation timeout. Now A gets 0x0007, does not answer
 * within A_DoIP_Alive_Check, is closed, and B is activated (0x10) and
 * served. */
ZTEST(doip_lifecycle_suite, test_doip_409_dead_tester_replaced)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(400U);
    g_b_armed     = true;
    g_b_arrive_ms = 3000U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    b_add(STEP_DATA, k_tester_present_b, sizeof(k_tester_present_b), 1U);
    run_server();

    EXPECT_EQ_MSG(0x10U, g_b_ra_code, "the waiting tester was not activated");
    EXPECT_TRUE_MSG((g_b_ra_ms - g_b_arrive_ms) <= TEST_409_MAX_WAIT_MS,
        "the waiting tester was answered only after the silent tester's "
        "inactivity bound, not after an alive check (EDS#409)");
    EXPECT_EQ_MSG(1U, g_a_alive_reqs, "alive check requests sent to the silent tester");
    EXPECT_EQ_MSG(1U, g_a_closed, "the silent tester's connection was not closed");
    EXPECT_TRUE_MSG(g_a_closed_ms >= (g_a_alive_req_ms + DOIP_ALIVE_CHECK_TIMEOUT_MS),
        "the silent tester was closed before A_DoIP_Alive_Check ran out");
    EXPECT_EQ_MSG(1U, g_b_resp_count, "the new tester's request was not served");
}

/* A answers the alive check with 0x0008: it keeps the slot, its next
 * request is served, and B is refused with routing activation response
 * 0x01 and closed. */
ZTEST(doip_lifecycle_suite, test_doip_409_live_tester_kept_newcomer_refused)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(2U);
    add_data(k_alive_check_resp, sizeof(k_alive_check_resp));
    add_data(k_tester_present, sizeof(k_tester_present));
    g_b_armed     = true;
    g_b_arrive_ms = 1500U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    run_server();

    EXPECT_EQ_MSG(0x01U, g_b_ra_code,
        "a live tester's slot was not defended with response 0x01 (EDS#409)");
    EXPECT_EQ_MSG(1U, g_b_ra_count, "routing activation responses sent to the newcomer");
    EXPECT_EQ_MSG(1U, g_b_closed, "the refused newcomer's connection was not closed");
    EXPECT_TRUE_MSG((g_b_closed_ms - g_b_arrive_ms) <= TEST_409_MAX_WAIT_MS,
        "the newcomer was refused too late");
    EXPECT_EQ_MSG(1U, g_a_alive_reqs, "alive check requests sent to the live tester");
    EXPECT_EQ_MSG(1U, g_tp_calls, "the live tester's next request was not served");
    EXPECT_TRUE_MSG(g_script_done_at_close,
        "the live tester's connection was closed before it was done");
    EXPECT_EQ_MSG(0U, g_b_resp_count, "the refused newcomer was served");
}

/* [EDS#694] ISO 13400-2:2025 Figure 27, DoIP-093: the SA is already
 * registered and active on another socket and that tester answers the alive
 * check: the newcomer is refused with 0x03 (not 0x01, which is for "all
 * sockets in use by other source addresses") and closed. */
ZTEST(doip_lifecycle_suite, test_doip_694_same_address_newcomer_refused_with_0x03)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(2U);
    add_data(k_alive_check_resp, sizeof(k_alive_check_resp));
    add_data(k_tester_present, sizeof(k_tester_present));
    g_b_armed     = true;
    g_b_arrive_ms = 1500U;
    b_add(STEP_DATA, k_routing_activation_same_sa, sizeof(k_routing_activation_same_sa), 1U);
    run_server();

    EXPECT_EQ_MSG(0x03U, g_b_ra_code,
        "a newcomer with the registered source address was not refused with 0x03 (EDS#694)");
    EXPECT_EQ_MSG(1U, g_b_ra_count, "routing activation responses sent to the newcomer");
    EXPECT_EQ_MSG(1U, g_b_closed, "the refused newcomer's connection was not closed");
    EXPECT_EQ_MSG(1U, g_tp_calls, "the live tester's next request was not served");
    EXPECT_EQ_MSG(0U, g_b_resp_count, "the refused newcomer was served");
}

/* A sends a diagnostic request instead of 0x0008 while the check runs: the
 * request is served, and it proves A alive. */
ZTEST(doip_lifecycle_suite, test_doip_409_request_during_check_served)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(2U);
    add_data(k_tester_present, sizeof(k_tester_present));
    add_data(k_tester_present, sizeof(k_tester_present));
    g_b_armed     = true;
    g_b_arrive_ms = 1500U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    run_server();

    EXPECT_EQ_MSG(0x01U, g_b_ra_code,
        "a request during the alive check did not count as alive (EDS#409)");
    EXPECT_EQ_MSG(1U, g_a_alive_reqs, "alive check requests sent");
    EXPECT_EQ_MSG(2U, g_tp_calls, "a request arriving during the check was not served");
    EXPECT_EQ_MSG(2U, g_resp_count, "responses sent to the live tester");
    EXPECT_TRUE_MSG(g_script_done_at_close, "the live tester was closed early");
}

/* B connects and sends nothing. It is closed once its routing activation
 * has had its time, A gets no alive check, and A is served throughout. */
ZTEST(doip_lifecycle_suite, test_doip_409_newcomer_without_routing_activation_dropped)
{
    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(5U);
    add_data(k_tester_present, sizeof(k_tester_present));
    g_b_armed     = true;
    g_b_arrive_ms = 1500U;
    b_add(STEP_TIMEOUT, NULL, 0U, 50U);
    run_server();

    EXPECT_EQ_MSG(1U, g_b_closed, "the silent newcomer was not closed");
    EXPECT_TRUE_MSG((g_b_closed_ms - g_b_arrive_ms) <= TEST_409_MAX_WAIT_MS,
        "a newcomer that sends no routing activation held the server too long (EDS#409)");
    EXPECT_EQ_MSG(0U, g_b_ra_count, "a newcomer without a request got a response");
    EXPECT_EQ_MSG(0U, g_a_alive_reqs, "an alive check ran without a routing activation request");
    EXPECT_EQ_MSG(1U, g_tp_calls, "the current tester was not served");
    EXPECT_TRUE_MSG(g_script_done_at_close, "the current tester was closed early");
}

/* Adoption is a disconnect of the old tester: a session DoIP opened ends
 * (EDS#191), a session CAN opened does not (EDS#197 ⬥B, EDS#664). */
ZTEST(doip_lifecycle_suite, test_doip_409_replacement_ends_doip_session_keeps_can)
{
    uds_session_type_t sess = UDS_SESSION_DEFAULT;

    /* DoIP opened the extended session, then went silent. */
    reset_observations();
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_DEFAULT);
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_data(k_extended_session, sizeof(k_extended_session));
    add_timeouts(400U);
    g_b_armed     = true;
    g_b_arrive_ms = 2000U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    b_add(STEP_DATA, k_tester_present_b, sizeof(k_tester_present_b), 1U);
    run_server();
    EXPECT_EQ_MSG(0x10U, g_b_ra_code, "phase 1: newcomer not activated");
    EXPECT_EQ_MSG(UDS_SESSION_DEFAULT, g_session_at_last_tp,
        "the replaced tester's session survived into the new tester's (EDS#191)");

    /* CAN opened the extended session; the silent DoIP tester is replaced. */
    reset_observations();
    uds_comm_control_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_init(NULL));
    (void)uds_session_transition(uds_ctx()->cfg.session_ctx, UDS_SESSION_DEFAULT);
    EXPECT_EQ_MSG(0x50U, can_send(0x10U, 0x03U), "CAN 10 03");
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(400U);
    g_b_armed     = true;
    g_b_arrive_ms = 2000U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    run_server();
    EXPECT_EQ_MSG(0x10U, g_b_ra_code, "phase 2: newcomer not activated");
    (void)uds_session_get_active(uds_ctx()->cfg.session_ctx, &sess);
    EXPECT_EQ_MSG(UDS_SESSION_EXTENDED, sess,
        "replacing a DoIP tester ended the CAN tester's session (EDS#197)");
    EXPECT_EQ_MSG(0xC5U, can_send(0x85U, 0x02U), "CAN's extended-only request");
    EXPECT_EQ_MSG(0x50U, can_send(0x10U, 0x01U), "CAN 10 01");
}

/* EDS#399: the server keeps checking in during the alive check and while it
 * reads the newcomer's routing activation, and no wait on the current
 * tester exceeds one idle poll. */
ZTEST(doip_lifecycle_suite, test_doip_409_checkin_during_check)
{
    reset_observations();
    eds_doip_set_checkin_callback(checkin_cb);
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(400U);
    g_b_armed     = true;
    g_b_arrive_ms = 3000U;
    b_add(STEP_DATA, k_routing_activation_b, sizeof(k_routing_activation_b), 1U);
    g_max_a_recv_timeout_ms = 0U;
    run_server();
    eds_doip_set_checkin_callback(NULL);

    EXPECT_EQ_MSG(0x10U, g_b_ra_code, "newcomer not activated");
    EXPECT_TRUE_MSG(g_checkins_at_b_ra > g_checkins_at_alive_req,
        "no supervision check-in while the alive check ran (EDS#399)");
    EXPECT_TRUE_MSG(g_max_a_recv_timeout_ms <= DOIP_IDLE_POLL_MS,
        "a wait on the current tester exceeded one idle poll (EDS#399)");
}

/* EDS#218: newcomers that never send a routing activation count as
 * connections that did no work. After DOIP_RAPID_RECONNECT_THRESHOLD of
 * them, the next DOIP_RECONNECT_BACKOFF_REJECTS are closed unread. */
ZTEST(doip_lifecycle_suite, test_doip_409_refused_newcomers_hit_reconnect_backoff)
{
    const uint32_t n = (uint32_t)DOIP_RAPID_RECONNECT_THRESHOLD + 2U;

    reset_observations();
    add_data(k_routing_activation, sizeof(k_routing_activation));
    add_timeouts(60U);
    add_data(k_tester_present, sizeof(k_tester_present));
    g_b_armed     = true;
    g_b_arrive_ms = 1000U;
    g_b_connects  = n;
    b_add(STEP_TIMEOUT, NULL, 0U, 50U);
    run_server();

    EXPECT_EQ_MSG(n, g_b_given, "newcomers accepted");
    EXPECT_EQ_MSG(n, g_b_closed, "newcomers closed");
    EXPECT_EQ_MSG(2U, g_doip.connections_rate_rejected,
        "newcomers past the reconnect threshold were not rejected unread (EDS#218)");
    EXPECT_EQ_MSG(0U, g_a_alive_reqs, "an alive check ran without a routing activation request");
    EXPECT_EQ_MSG(1U, g_tp_calls, "the current tester was not served");
}

/* =========================================================================
 * Unity runner infrastructure
 * ========================================================================= */

void setUp(void)    { }
void tearDown(void) { }

void run_all_tests(void)
{
    RUN_TEST(doip_lifecycle_suite__test_doip_idle_gap_holds_session);
    RUN_TEST(doip_lifecycle_suite__test_doip_general_inactivity_closes_at_iso_default);
    RUN_TEST(doip_lifecycle_suite__test_doip_initial_inactivity_without_routing_activation);
    RUN_TEST(doip_lifecycle_suite__test_doip_connection_idle_budget_bounds_lifetime);
    RUN_TEST(doip_lifecycle_suite__test_doip_partial_frame_stall_still_closes_fast);
    RUN_TEST(doip_lifecycle_suite__test_doip_hard_error_while_idle_closes_immediately);
    RUN_TEST(doip_lifecycle_suite__test_doip_payload_trickle_still_capped);
    RUN_TEST(doip_lifecycle_suite__test_doip_long_download_not_cut_off);
    RUN_TEST(doip_lifecycle_suite__test_doip_busy_client_loses_slot_at_lifetime);
    RUN_TEST(doip_lifecycle_suite__test_doip_pending_without_callback_sends_only_0x78);
    RUN_TEST(doip_lifecycle_suite__test_doip_pending_callback_completes_exchange);
    RUN_TEST(doip_lifecycle_suite__test_doip_pending_phase_is_time_bounded);
    RUN_TEST(doip_lifecycle_suite__test_doip_server_job_polled_to_final);
    RUN_TEST(doip_lifecycle_suite__test_doip_server_job_capped);
    RUN_TEST(doip_lifecycle_suite__test_doip_ecu_reset_performed_after_response);
    RUN_TEST(doip_lifecycle_suite__test_doip_ecu_reset_suppressed_response_still_resets);
    RUN_TEST(doip_lifecycle_suite__test_doip_no_reset_without_ecu_reset_request);
    RUN_TEST(doip_lifecycle_suite__test_doip_disconnect_restores_comm_and_dtc_setting);
    RUN_TEST(doip_lifecycle_suite__test_doip_disconnect_reset_runs_under_lock);
    RUN_TEST(doip_lifecycle_suite__test_doip_disconnect_keeps_can_session);
    RUN_TEST(doip_lifecycle_suite__test_doip_disconnect_ends_doip_session);
    RUN_TEST(doip_lifecycle_suite__test_doip_checkin_while_idle_without_client);
    RUN_TEST(doip_lifecycle_suite__test_doip_checkin_while_connected_idle);
    RUN_TEST(doip_lifecycle_suite__test_doip_checkin_cleared_is_never_called);
    RUN_TEST(doip_lifecycle_suite__test_doip_bad_header_nack_0x00_then_close);
    RUN_TEST(doip_lifecycle_suite__test_doip_default_version_on_tcp_nack_0x00);
    RUN_TEST(doip_lifecycle_suite__test_doip_unknown_type_nack_0x01_keeps_connection);
    RUN_TEST(doip_lifecycle_suite__test_doip_udp_type_on_tcp_nack_0x01);
    RUN_TEST(doip_lifecycle_suite__test_doip_message_too_large_nack_0x02);
    RUN_TEST(doip_lifecycle_suite__test_doip_invalid_length_nack_0x04);
    RUN_TEST(doip_lifecycle_suite__test_doip_valid_frames_get_no_header_nack);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_dead_tester_replaced);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_live_tester_kept_newcomer_refused);
    RUN_TEST(doip_lifecycle_suite__test_doip_694_same_address_newcomer_refused_with_0x03);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_request_during_check_served);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_newcomer_without_routing_activation_dropped);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_replacement_ends_doip_session_keeps_can);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_checkin_during_check);
    RUN_TEST(doip_lifecycle_suite__test_doip_409_refused_newcomers_hit_reconnect_backoff);
}
