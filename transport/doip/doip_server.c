// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: transport/doip/doip_server.c
 *
 * PURPOSE: DoIP (ISO 13400-2) ECU server implementation.
 *
 *          This module implements the ECU side of the DoIP diagnostics
 *          protocol. It is the C firmware counterpart to the Python
 *          xaloqi-tester DoipBus client in TestLab v1.2.0. Frame format,
 *          constants, and timing values are byte-for-byte symmetric.
 *
 *          Design constraints (enforced, not aspirational):
 *            - NO malloc / free. All buffers are static in doip_server_state_t.
 *            - NO recursion.
 *            - NO direct calls to LwIP, zsock_*, or any RTOS API.
 *              All platform interaction goes through eds_doip_platform_ops_t.
 *            - [EDS#197] Every UDS server call runs on the server's owner:
 *              the diagnostic executor (eds_doip_set_executor()), or,
 *              deprecated, this thread between the lock callbacks. The
 *              doip_srv_*() functions below hold all of them;
 *              scripts/verify_doip_exec_path.py checks that. One request
 *              at a time per connection.
 *            - The ASIL-B 5-step safety chain runs inside uds_server.c
 *              unchanged regardless of transport.
 *
 *          Frame handling reference: ISO 13400-2:2019 §9.
 *
 * SAFETY  : ASIL-B candidate. Reset and NVM flush paths are safety-relevant.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "doip_server.h"
#include "uds_server.h"
#include "uds_types.h"
#include "eds_elapsed.h"      /* [EDS#412] connection lifetime */
#include "uds_security_algo.h" /* [EDS#358] EDS_BUILD_IS_PRODUCTION (SEC-BUILD-MODE-01) */
#if EDS_ROE_ENABLED
#include "uds_roe.h"          /* [EDS#828] uds_roe_is_started() */
#endif

/* [#31] WCET measurement scaffolding — see platform/zephyr/zephyr_wcet.h's
 * header comment. DIAG_WCET_MEASURE is never defined by any real build; this
 * is the one place this otherwise-portable file becomes Zephyr-specific,
 * accepted here as a deliberate, clearly-marked, temporary trade-off rather
 * than build a cross-platform timing abstraction for a one-off measurement
 * campaign that touches no shipped code path. */
#if defined(DIAG_WCET_MEASURE)
#include "zephyr_wcet.h"

/* [EDS#830] doip_forward split in three: doip_pre (frame received up to
 * posted to the executor, which includes the DoIP ACK), exec_path, and
 * doip_post (response handed to the stack up to doip_handle_frame()'s
 * return). DoIP thread only. */
static uint64_t s_wcet_fwd_t0;
static uint64_t s_wcet_path_end;
static bool     s_wcet_path_done;
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Module-level platform ops (registered once at startup)
 * ------------------------------------------------------------------------ */

static const eds_doip_platform_ops_t *s_ops = NULL;

/* [EDS#197] The diagnostic executor -- see eds_doip_set_executor(). In a
 * production build eds_doip_server_run() needs it or the lock pair below. */
static uds_exec_t              *s_exec      = NULL;
static eds_doip_exec_wait_cb_t  s_exec_wait = NULL;

/* A request given up on while it may still run (DOIP_EXEC_WAIT_MS): its
 * buffers stay the executor's until a later post shows the slot free. */
static bool s_exec_abandoned = false;

/* This server's request source (core/uds_exec.h, uds_server.h). */
#define DOIP_SRC            ((uint8_t)EDS_DOIP_UDS_SRC)

/* Longest single wait for the executor: the server checks in after each. */
#define DOIP_EXEC_SLICE_MS  (100U)

/* [EDS#353] Lock callbacks around the UDS calls -- deprecated (EDS#197 ⬥D),
 * [EDS#358] accepted by the production gate in place of an executor during
 * the deprecation release. */
static eds_doip_lock_cb_t   s_doip_lock_cb   = NULL;
static eds_doip_unlock_cb_t s_doip_unlock_cb = NULL;

/* [EDS#399] Optional supervision check-in -- see
 * eds_doip_set_checkin_callback() in doip_server.h. */
static eds_doip_checkin_cb_t s_doip_checkin_cb = NULL;

/* [EDS#423] Response-pending continuation -- see eds_doip_set_pending_callback(). */
static eds_doip_pending_cb_t s_doip_pending_cb = NULL;

/* [EDS#392] Vehicle discovery configuration -- see eds_doip_set_discovery().
 * Starts at the defaults eds_doip_set_discovery(NULL) restores. */
static eds_doip_discovery_cfg_t s_discovery = {
    .enabled        = true,
    .announce       = true,
    .get_vin        = NULL,
    .eid_set        = false,
    .gid_set        = false,
    .further_action = DOIP_FURTHER_ACTION_NONE,
    .get_power_mode = NULL,
};

/* [EDS#392] Set by eds_doip_announce_request() from any thread, consumed by
 * the server thread. A single bool store; a request that lands between the
 * read and the clear is folded into the burst that read starts. */
static volatile bool s_announce_requested = false;

/* ---------------------------------------------------------------------------
 * Internal helpers — forward declarations
 * ------------------------------------------------------------------------ */

static uds_status_t doip_send_routing_activation_response(doip_server_state_t *s,
                                                            uint8_t resp_code);
static uds_status_t doip_send_diagnostic_positive_ack(doip_server_state_t *s,
                                                        uint16_t src,
                                                        uint16_t tgt);
static uds_status_t doip_send_diagnostic_negative_ack(doip_server_state_t *s,
                                                        uint8_t nack_code);
static uds_status_t doip_send_alive_check_response(doip_server_state_t *s);
static uds_status_t doip_send_uds_response(doip_server_state_t *s,
                                           uint8_t original_sid,
                                           uds_msg_buf_t *resp_buf);
static bool doip_is_response_pending(const uds_msg_buf_t *resp_buf);
static uds_status_t doip_run_pending_poll(doip_server_state_t *s,
                                          uds_server_ctx_t    *uds_ctx,
                                          uint8_t              original_sid,
                                          uds_msg_buf_t       *resp_buf);
static uds_status_t doip_run_pending(doip_server_state_t *s,
                                     uds_server_ctx_t    *uds_ctx,
                                     uint8_t original_sid,
                                     uds_msg_buf_t *resp_buf);
static void doip_run_pending_reset(uds_server_ctx_t *uds_ctx);
static uds_status_t doip_lock_exchange(doip_server_state_t *s,
                                       uds_server_ctx_t    *uds_ctx,
                                       uint8_t              original_sid,
                                       uds_msg_buf_t       *req_buf,
                                       uds_msg_buf_t       *resp_buf);
static uds_status_t doip_exec_exchange(doip_server_state_t *s,
                                       uint8_t              original_sid,
                                       uds_msg_buf_t       *req_buf,
                                       uds_msg_buf_t       *resp_buf);
static uds_status_t doip_send_frame(doip_server_state_t *s,
                                     uint16_t payload_type,
                                     const uint8_t *payload,
                                     uint32_t payload_len);
static uds_status_t doip_send_all(doip_server_state_t *s,
                                   const uint8_t *buf,
                                   size_t len);

/* ---------------------------------------------------------------------------
 * Frame byte layout helpers
 *
 * DoIP generic header (8 bytes, big-endian):
 *   [0]    version        = DOIP_VERSION (0x02)
 *   [1]    inv_version    = DOIP_VERSION_INV (0xFD)
 *   [2..3] payload_type   (uint16_t BE)
 *   [4..7] payload_length (uint32_t BE)
 *
 * Symmetric with Python struct.pack(">BBH I", ...) in DoipBus.
 * ------------------------------------------------------------------------ */

#define DOIP_HDR_OFF_VERSION     (0U)
#define DOIP_HDR_OFF_INV_VERSION (1U)
#define DOIP_HDR_OFF_TYPE_HI     (2U)
#define DOIP_HDR_OFF_TYPE_LO     (3U)
#define DOIP_HDR_OFF_LEN_3       (4U)
#define DOIP_HDR_OFF_LEN_2       (5U)
#define DOIP_HDR_OFF_LEN_1       (6U)
#define DOIP_HDR_OFF_LEN_0       (7U)

/* Routing Activation Response payload layout (ISO 13400-2 §9.3.7):
 *   [0..1] logical_address_tester (2B)
 *   [2..3] entity_logical_address  (2B)
 *   [4]    response_code           (1B)
 *   [5..8] reserved                (4B, 0x00000000)
 */
#define DOIP_RA_RESP_PAYLOAD_LEN  (9U)

/* Diagnostic Positive Ack payload (ISO 13400-2 §9.5.2):
 *   [0..1] source_address (2B)
 *   [1..2] target_address (2B) — note: some stacks put ack_code at [4]
 *   [4]    ack_code (1B, 0x00 = ACK)
 * Using minimal 5-byte payload matching DoipBus expectations.
 */
#define DOIP_DIAG_ACK_PAYLOAD_LEN (5U)

/* Diagnostic Negative Ack payload:
 *   [0..1] source_address (2B)
 *   [2..3] target_address (2B)
 *   [4]    nack_code      (1B)
 */
#define DOIP_DIAG_NACK_PAYLOAD_LEN (5U)

/* [EDS#368] Alive Check Response payload (ISO 13400-2:2019 Table 28):
 *   [0..1] source_address (2B) — logical address of the client DoIP
 *          entity currently active on this TCP_DATA socket, i.e. the
 *          tester's address established by routing activation. NOT
 *          empty, despite this module's own comment claiming otherwise
 *          for several releases — see the issue for the two independent
 *          cross-checks (jacobschaer/python-doipclient's production
 *          code, and the standard's own wording) that found the error.
 */
#define DOIP_ALIVE_CHECK_RESP_PAYLOAD_LEN (2U)

/* ---------------------------------------------------------------------------
 * Public: eds_doip_register_platform
 * ------------------------------------------------------------------------ */

uds_status_t eds_doip_register_platform(const eds_doip_platform_ops_t *ops)
{
    if (ops == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (ops->tcp_listen       == NULL ||
        ops->tcp_accept       == NULL ||
        ops->tcp_send         == NULL ||
        ops->tcp_recv         == NULL ||
        ops->tcp_close        == NULL ||
        ops->tcp_server_close == NULL ||
        ops->uptime_ms        == NULL ||
        ops->ecu_reset        == NULL) {   /* [EDS#434] */
        return UDS_STATUS_ERR_NULL_PTR;
    }
    /* [EDS#392] The UDP ops are all or none: a partial set would open a
     * socket the server cannot wait on, or read from one it cannot answer. */
    uint32_t udp_ops = 0U;
    udp_ops += (ops->udp_open      != NULL) ? 1U : 0U;
    udp_ops += (ops->udp_recvfrom  != NULL) ? 1U : 0U;
    udp_ops += (ops->udp_sendto    != NULL) ? 1U : 0U;
    udp_ops += (ops->udp_close     != NULL) ? 1U : 0U;
    udp_ops += (ops->wait_readable != NULL) ? 1U : 0U;
    if ((udp_ops != 0U) && (udp_ops != 5U)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    s_ops = ops;
    return UDS_STATUS_OK;
}

uds_status_t eds_doip_set_executor(uds_exec_t *ex, eds_doip_exec_wait_cb_t wait)
{
    uds_status_t rc = UDS_STATUS_OK;

    if ((ex != NULL) && (wait == NULL)) {
        rc = UDS_STATUS_ERR_NULL_PTR;
    } else {
        s_exec           = ex;
        s_exec_wait      = wait;
        s_exec_abandoned = false;
    }
    return rc;
}

void eds_doip_set_lock_callbacks(
    eds_doip_lock_cb_t   lock_cb,
    eds_doip_unlock_cb_t unlock_cb)
{
    s_doip_lock_cb   = lock_cb;
    s_doip_unlock_cb = unlock_cb;
}

/* ---------------------------------------------------------------------------
 * Public: eds_doip_set_checkin_callback  [EDS#399]
 * ------------------------------------------------------------------------ */

void eds_doip_set_checkin_callback(eds_doip_checkin_cb_t cb)
{
    s_doip_checkin_cb = cb;
}

void eds_doip_set_pending_callback(eds_doip_pending_cb_t cb)
{
    s_doip_pending_cb = cb;
}

/* ---------------------------------------------------------------------------
 * Public: eds_doip_set_discovery / eds_doip_announce_request  [EDS#392]
 * ------------------------------------------------------------------------ */

void eds_doip_set_discovery(const eds_doip_discovery_cfg_t *cfg)
{
    static const eds_doip_discovery_cfg_t defaults = {
        .enabled        = true,
        .announce       = true,
        .get_vin        = NULL,
        .eid_set        = false,
        .gid_set        = false,
        .further_action = DOIP_FURTHER_ACTION_NONE,
        .get_power_mode = NULL,
    };
    s_discovery = (cfg != NULL) ? *cfg : defaults;
}

/* ---------------------------------------------------------------------------
 * Public: eds_doip_set_tester_addresses  [EDS#773]
 * ------------------------------------------------------------------------ */

static eds_doip_addr_range_t s_tester_ranges[DOIP_TESTER_RANGES_MAX];
static size_t                s_tester_range_count;   /* 0: every address is known */

uds_status_t eds_doip_set_tester_addresses(const eds_doip_addr_range_t *ranges,
                                           size_t count)
{
    if (count > (size_t)DOIP_TESTER_RANGES_MAX) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if ((count > 0U) && (ranges == NULL)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    for (size_t i = 0U; i < count; i++) {
        if (ranges[i].first > ranges[i].last) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        }
    }
    for (size_t i = 0U; i < count; i++) {
        s_tester_ranges[i] = ranges[i];
    }
    s_tester_range_count = count;
    return UDS_STATUS_OK;
}

/* true when no list is set, or sa is inside it. */
static bool doip_source_address_known(uint16_t sa)
{
    if (s_tester_range_count == 0U) {
        return true;
    }
    for (size_t i = 0U; i < s_tester_range_count; i++) {
        if ((sa >= s_tester_ranges[i].first) && (sa <= s_tester_ranges[i].last)) {
            return true;
        }
    }
    return false;
}

void eds_doip_announce_request(void)
{
    s_announce_requested = true;
}

/* [EDS#399] Called by eds_doip_server_run() every time it wakes. */
static void doip_checkin(void)
{
    if (s_doip_checkin_cb != NULL) {
        s_doip_checkin_cb();
    }
}

/* ===========================================================================
 * [EDS#197] The executor path: every call into the UDS server
 *
 * Each doip_srv_*() function runs where the server is owned: on the
 * executor through uds_exec_call(), or (deprecated) on this thread between
 * the lock callbacks, or, in a development build with neither, on this
 * thread as before EDS#353. They are only ever passed to doip_on_server().
 * A diagnostic request goes through uds_exec_submit() instead
 * (doip_exec_dispatch()). scripts/verify_doip_exec_path.py fails CI on a
 * UDS server, session or security call anywhere else in transport/doip/.
 *
 * Their arguments are the static blocks below, read directly (the arg is
 * unused): a call the server gave up on (DOIP_EXEC_WAIT_MS) may still run,
 * and must not write to a stack frame that has gone. The slot stays busy
 * until it has, so the next call cannot reuse a block early.
 * ======================================================================== */

typedef struct {
    const uds_msg_buf_t *req;
    uds_msg_buf_t       *resp;
    uds_status_t         rc;
} doip_srv_dispatch_arg_t;

typedef struct {
    uds_msg_buf_t     *frame;
    uds_poll_result_t  rc;
    bool               more;
} doip_srv_job_arg_t;

typedef struct {
    uint8_t      vin[DOIP_VIN_LEN];
    uds_status_t rc;
} doip_srv_vin_arg_t;

static doip_srv_dispatch_arg_t s_srv_dispatch;
static doip_srv_job_arg_t      s_srv_job;
static doip_srv_vin_arg_t      s_srv_vin;
static uint8_t                 s_srv_reset_type;

/* Lock path only: the executor dispatches through uds_exec_submit(). */
static void doip_srv_dispatch(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    s_srv_dispatch.rc = uds_server_process_request_src(srv, s_srv_dispatch.req,
                                                       s_srv_dispatch.resp,
                                                       UDS_ADDRESSING_PHYSICAL, DOIP_SRC);
}

/* Lock path only: the executor polls the job itself. */
static void doip_srv_poll(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    s_srv_job.rc = uds_server_poll(srv, s_srv_job.frame);
}

static void doip_srv_frame_sent(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    uds_server_frame_sent(srv);
}

/* Lock path only: the executor takes the reset after each request. */
static void doip_srv_take_reset(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    (void)uds_server_take_pending_reset(srv, &s_srv_reset_type);
}

/* [EDS#423] The deprecated continuation touches the server too. */
static void doip_srv_pending_cb(uds_server_ctx_t *srv, void *arg)
{
    (void)srv;
    (void)arg;
    s_srv_job.more = s_doip_pending_cb(s_srv_job.frame);
}

static void doip_srv_read_vin(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    s_srv_vin.rc = s_discovery.get_vin(srv, s_srv_vin.vin);
}

static void doip_srv_end_session(uds_server_ctx_t *srv, void *arg)
{
    (void)arg;
    (void)uds_server_end_session(srv, DOIP_SRC);
    uds_server_source_disconnected(srv, DOIP_SRC);   /* [EDS#52 A3] */
}

/* Touches nothing: posting it shows that the slot is free again. */
static void doip_srv_barrier(uds_server_ctx_t *srv, void *arg)
{
    (void)srv;
    (void)arg;
}

/* True once DOIP_EXEC_WAIT_MS has passed since age. */
static bool doip_exec_late(const eds_elapsed_t *age)
{
    return eds_elapsed_since(age, s_ops->uptime_ms()) >= (uint32_t)DOIP_EXEC_WAIT_MS;
}

/* Wait until the DoIP slot's request or call has run, checking in between
 * waits. false: not within DOIP_EXEC_WAIT_MS of age. */
static bool doip_exec_wait_done(const eds_elapsed_t *age)
{
    bool done = uds_exec_done(s_exec, DOIP_SRC);

    while (!done && !doip_exec_late(age)) {
        doip_checkin();
        (void)s_exec_wait(DOIP_SRC, DOIP_EXEC_SLICE_MS);
        done = uds_exec_done(s_exec, DOIP_SRC);
    }
    return done;
}

/* fn on the executor, through the DoIP slot. The slot is busy only while a
 * request or call given up on still runs: retry until it is free. Released
 * on every path (contract 1). false: fn did not run in time. */
static bool doip_exec_call(uds_exec_fn_t fn, void *arg)
{
    eds_elapsed_t age;
    bool          posted = false;
    bool          ran    = false;

    eds_elapsed_init(&age, s_ops->uptime_ms());
    posted = (uds_exec_call(s_exec, DOIP_SRC, fn, arg) == UDS_STATUS_OK);
    while (!posted && !doip_exec_late(&age)) {
        doip_checkin();
        (void)s_exec_wait(DOIP_SRC, DOIP_EXEC_SLICE_MS);
        posted = (uds_exec_call(s_exec, DOIP_SRC, fn, arg) == UDS_STATUS_OK);
    }
    if (posted) {
        s_exec_abandoned = false;   /* the slot was free: nothing still runs */
        ran = doip_exec_wait_done(&age);
        uds_exec_release(s_exec, DOIP_SRC);
        s_exec_abandoned = !ran;
    }
    return ran;
}

/* Run fn where the server is owned (see above). false: the executor did
 * not run it within DOIP_EXEC_WAIT_MS; fn's results are not set. */
static bool doip_on_server(uds_server_ctx_t *uds_ctx, uds_exec_fn_t fn, void *arg)
{
    bool ran = true;

    if (s_exec != NULL) {
        ran = doip_exec_call(fn, arg);
    } else {
        if (s_doip_lock_cb != NULL) {
            s_doip_lock_cb();
        }
        fn(uds_ctx, arg);
        if (s_doip_unlock_cb != NULL) {
            s_doip_unlock_cb();
        }
    }
    return ran;
}

/* ---------------------------------------------------------------------------
 * Public: eds_doip_server_init
 * ------------------------------------------------------------------------ */

uds_status_t eds_doip_server_init(doip_server_state_t *s, uint16_t logical_address)
{
    if (s == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    (void)memset(s, 0, sizeof(*s));
    s->logical_address = logical_address;
    s->routing_active  = false;
    s->activation_type = DOIP_ACT_TYPE_DEFAULT;
    s->conn_ctx        = NULL;
    return UDS_STATUS_OK;
}

/* ---------------------------------------------------------------------------
 * Public: doip_encode_header
 * ------------------------------------------------------------------------ */

uds_status_t doip_encode_header(uint8_t *buf, uint16_t payload_type, uint32_t payload_len)
{
    if (buf == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    buf[DOIP_HDR_OFF_VERSION]     = DOIP_VERSION;
    buf[DOIP_HDR_OFF_INV_VERSION] = DOIP_VERSION_INV;
    buf[DOIP_HDR_OFF_TYPE_HI]     = (uint8_t)((payload_type >> 8U) & 0xFFU);
    buf[DOIP_HDR_OFF_TYPE_LO]     = (uint8_t)(payload_type & 0xFFU);
    buf[DOIP_HDR_OFF_LEN_3]       = (uint8_t)((payload_len >> 24U) & 0xFFU);
    buf[DOIP_HDR_OFF_LEN_2]       = (uint8_t)((payload_len >> 16U) & 0xFFU);
    buf[DOIP_HDR_OFF_LEN_1]       = (uint8_t)((payload_len >>  8U) & 0xFFU);
    buf[DOIP_HDR_OFF_LEN_0]       = (uint8_t)(payload_len & 0xFFU);
    return UDS_STATUS_OK;
}

/* [EDS#772] Activation types this server processes (Table 54: 0x00 default,
 * 0x01 regulation; 0x02..0xDF reserved, 0xE0.. optional and OEM-specific). */
static bool doip_activation_type_supported(uint8_t act_type)
{
    return (act_type == DOIP_ACT_TYPE_DEFAULT) || (act_type == DOIP_ACT_TYPE_REGULATION);
}

/* ---------------------------------------------------------------------------
 * Public: doip_parse_header
 * ------------------------------------------------------------------------ */

uds_status_t doip_parse_header(const uint8_t *buf,
                                uint16_t      *payload_type,
                                uint32_t      *payload_len)
{
    if (buf == NULL || payload_type == NULL || payload_len == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    /* Version byte validation */
    if (buf[DOIP_HDR_OFF_VERSION] != DOIP_VERSION) {
        return UDS_STATUS_ERR_TP_FRAME_INVALID;
    }

    /* Inverse byte validation: version XOR inv_version must equal 0xFF */
    if (((uint8_t)(buf[DOIP_HDR_OFF_VERSION] ^ buf[DOIP_HDR_OFF_INV_VERSION])) != 0xFFU) {
        return UDS_STATUS_ERR_TP_FRAME_INVALID;
    }

    *payload_type = ((uint16_t)buf[DOIP_HDR_OFF_TYPE_HI] << 8U) |
                     (uint16_t)buf[DOIP_HDR_OFF_TYPE_LO];

    *payload_len  = ((uint32_t)buf[DOIP_HDR_OFF_LEN_3] << 24U) |
                    ((uint32_t)buf[DOIP_HDR_OFF_LEN_2] << 16U) |
                    ((uint32_t)buf[DOIP_HDR_OFF_LEN_1] <<  8U) |
                     (uint32_t)buf[DOIP_HDR_OFF_LEN_0];

    return UDS_STATUS_OK;
}

/* ---------------------------------------------------------------------------
 * Public: doip_handle_frame
 *
 * Dispatches one parsed DoIP frame. Called by the server loop and exposed
 * for unit testing via mock platform ops.
 * ------------------------------------------------------------------------ */

uds_status_t doip_handle_frame(doip_server_state_t *s,
                                uds_server_ctx_t    *uds_ctx,
                                uint16_t             payload_type,
                                const uint8_t       *payload,
                                uint32_t             payload_len)
{
    if (s == NULL || uds_ctx == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    switch (payload_type) {

    /* ------------------------------------------------------------------
     * Routing Activation Request (0x0005)
     * Payload: source_address(2B) + activation_type(1B) + reserved(4B)
     * ---------------------------------------------------------------- */
    case DOIP_PT_ROUTING_ACT_REQ: {
        /* Minimum payload: 2 (src addr) + 1 (type) + 4 (reserved) = 7 bytes */
        if (payload_len < 7U || payload == NULL) {
            (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_DENIED);
            return UDS_STATUS_OK;
        }
        uint16_t src_addr = ((uint16_t)payload[0] << 8U) | (uint16_t)payload[1];
        uint8_t  act_type = payload[2];

        /* [EDS#773] ISO 13400-2:2025 Figure 23: the first decision is whether
         * the source address is known. Unknown: response 0x00, then the
         * socket is closed (Table 56, DoIP-059). The response names the
         * requester, like the 0x06 below (EDS#371). */
        if (!doip_source_address_known(src_addr)) {
            uint16_t registered = s->tester_address;
            s->tester_address = src_addr;
            (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_DENIED);
            s->tester_address = registered;
            s->close_requested = true;
            return UDS_STATUS_OK;
        }

        /* [EDS#772] Types 0x00 (default) and 0x01 (diagnostic communication
         * required by regulation) are both mandatory to process, with no
         * further action (ISO 13400-2:2025 Table 54, DoIP-100); anything
         * else is refused. */
        if (!doip_activation_type_supported(act_type)) {
            /* [EDS#371] Echo the actual requesting tester's address in the
             * denial response (ISO 13400-2 Table 55 names the requester, not
             * a confirmed tester). Does not set routing_active.
             * [EDS#726] 0x06, and the socket is closed (DoIP-151, Table 56);
             * 0x00 is "unknown source address". */
            s->tester_address = src_addr;
            (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_BAD_TYPE);
            s->close_requested = true;
            return UDS_STATUS_OK;
        }

        if (s->routing_active) {
            if ((src_addr != s->tester_address) || (act_type != s->activation_type)) {
                /* [EDS#726] DoIP-149/106: another SA, or another activation
                 * type, on an activated socket is refused, 0x02, and the
                 * socket is closed (Table 56). The registered SA and type
                 * are not overwritten. */
                uint16_t registered = s->tester_address;
                s->tester_address = src_addr;
                (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_SA_DIFFERS);
                s->tester_address = registered;
                s->close_requested = true;
            } else {
                /* [EDS#726] DoIP-089: the same SA and type again is accepted,
                 * 0x10 (0x11 would say "confirmation required"). */
                (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_OK);
            }
        } else {
            s->tester_address  = src_addr;
            s->activation_type = act_type;
            s->routing_active  = true;
            (void)doip_send_routing_activation_response(s, DOIP_RA_RESP_OK);
        }
        return UDS_STATUS_OK;
    }

    /* ------------------------------------------------------------------
     * Alive Check Request (0x0007) — no routing activation required
     * ---------------------------------------------------------------- */
    case DOIP_PT_ALIVE_CHECK_REQ:
        (void)doip_send_alive_check_response(s);
        return UDS_STATUS_OK;

    /* ------------------------------------------------------------------
     * Diagnostic Message (0x8001)
     * Payload: source_address(2B) + target_address(2B) + uds_data(N)
     * ---------------------------------------------------------------- */
    case DOIP_PT_DIAGNOSTIC_MSG: {
        /* Must have completed routing activation first */
        if (!s->routing_active) {
            /* [EDS#770] DoIP-070: the SA is not registered on this socket:
             * NACK 0x02 and the socket is closed. */
            (void)doip_send_diagnostic_negative_ack(s, DOIP_NACK_INVALID_SRC);
            s->close_requested = true;
            return UDS_STATUS_OK;
        }

        /* Minimum payload: 4 bytes of addressing */
        if (payload_len < 4U || payload == NULL) {
            (void)doip_send_diagnostic_negative_ack(s, DOIP_NACK_INVALID_SRC);
            return UDS_STATUS_OK;
        }

        uint16_t src_addr  = ((uint16_t)payload[0] << 8U) | (uint16_t)payload[1];
        uint16_t tgt_addr  = ((uint16_t)payload[2] << 8U) | (uint16_t)payload[3];
        const uint8_t *uds_pdu = &payload[4];
        uint32_t uds_len   = payload_len - 4U;

        /* [Issue #108] Capture the request's SID now, before req_buf/resp_buf
         * are filled and (potentially) overwritten below — it is needed
         * after dispatch to build a negative response if the dispatched
         * response turns out too large to fit a DoIP frame. */
        uint8_t original_sid = (uds_len >= 1U) ? uds_pdu[0] : 0U;

        /* Validate source matches activated tester */
        if (src_addr != s->tester_address) {
            (void)doip_send_diagnostic_negative_ack(s, DOIP_NACK_INVALID_SRC);
            s->close_requested = true;   /* [EDS#770] DoIP-070 */
            return UDS_STATUS_OK;
        }

        /* Validate target matches our logical address */
        if (tgt_addr != s->logical_address) {
            (void)doip_send_diagnostic_negative_ack(s, DOIP_NACK_UNKNOWN_TGT);
            return UDS_STATUS_OK;
        }

        /* Buffer overflow check */
        if (uds_len > (uint32_t)(UDS_MAX_PAYLOAD_LEN)) {
            (void)doip_send_diagnostic_negative_ack(s, DOIP_NACK_MSG_TOO_LARGE);
            return UDS_STATUS_OK;
        }

        /* [EDS#197] A request this thread gave up on may still be using
         * req_buf/resp_buf on the executor: wait for its slot first. */
        if (s_exec_abandoned && !doip_on_server(uds_ctx, doip_srv_barrier, NULL)) {
            s->frames_received++;
            return UDS_STATUS_ERR_PLATFORM;
        }

        /* Send positive ack before dispatching (ISO 13400-2 §9.5).
         *
         * [Issue #105 follow-up] A failed/partial ack send leaves this
         * connection's byte stream desynced — the peer may have received
         * only part of a frame, with more of it never coming. Propagate
         * the failure so the caller (eds_doip_server_run()) tears the
         * connection down via its one existing close path, rather than
         * dispatch a UDS request on a connection that's already corrupt. */
        uds_status_t ack_rc = doip_send_diagnostic_positive_ack(s, src_addr, tgt_addr);
        if (ack_rc != UDS_STATUS_OK) {
            s->frames_received++;
            return UDS_STATUS_ERR_PLATFORM;
        }

        /* --- Assemble request into uds_msg_buf_t and dispatch --- */
        /* Use the static buffers in doip_server_state_t — no stack allocation
         * of uds_msg_buf_t (each ~4 KB; would overflow a typical 4 KB task stack). */
        uds_msg_buf_t * const req_buf  = &s->uds_req;
        uds_msg_buf_t * const resp_buf = &s->uds_resp;

        (void)memset(req_buf,  0, sizeof(*req_buf));
        (void)memset(resp_buf, 0, sizeof(*resp_buf));
        (void)memcpy(req_buf->data, uds_pdu, (size_t)uds_len);
        req_buf->length = (uint16_t)uds_len;

        /* [Issue #105 follow-up] A failed response send can leave a partial
         * DoIP frame on the wire, so the connection must be torn down rather
         * than left open — the peer would otherwise wait on bytes that are
         * never coming, or misparse whatever arrives next as a continuation
         * of this frame. So does a request the executor did not run in time. */
        uds_status_t exch_rc = (s_exec != NULL)
            ? doip_exec_exchange(s, original_sid, req_buf, resp_buf)
            : doip_lock_exchange(s, uds_ctx, original_sid, req_buf, resp_buf);
        if (exch_rc != UDS_STATUS_OK) {
            return UDS_STATUS_ERR_PLATFORM;
        }
        return UDS_STATUS_OK;
    }

    /* ------------------------------------------------------------------
     * All other payload types — silently ignore (ISO 13400-2 §9)
     * ---------------------------------------------------------------- */
    default:
        return UDS_STATUS_OK;
    }
}

/* ---------------------------------------------------------------------------
 * Internal: doip_lock_exchange / doip_exec_exchange  [EDS#197]
 *
 * One diagnostic request, dispatched and answered. Non-OK: close the
 * connection (a send failed, or the executor did not run the request).
 * ------------------------------------------------------------------------ */

/* Deprecated lock path, and development builds with neither: the server is
 * called from this thread, as before EDS#197. */
static uds_status_t doip_lock_exchange(doip_server_state_t *s,
                                       uds_server_ctx_t    *uds_ctx,
                                       uint8_t              original_sid,
                                       uds_msg_buf_t       *req_buf,
                                       uds_msg_buf_t       *resp_buf)
{
    uds_status_t resp_send_rc = UDS_STATUS_OK;

    s_srv_dispatch.req  = req_buf;
    s_srv_dispatch.resp = resp_buf;
    (void)doip_on_server(uds_ctx, doip_srv_dispatch, NULL);
    if ((s_srv_dispatch.rc == UDS_STATUS_OK) && (resp_buf->length > 0U)) {
        resp_send_rc = doip_send_uds_response(s, original_sid, resp_buf);
        /* [EDS#423] A 7F xx 78 answer is not the end of the exchange:
         * finish it here if the application registered a continuation. */
        if ((resp_send_rc == UDS_STATUS_OK) && doip_is_response_pending(resp_buf)) {
            if (s_doip_pending_cb != NULL) {
                resp_send_rc = doip_run_pending(s, uds_ctx, original_sid, resp_buf);
            } else {
                /* [EDS#282] The server's own pending job. */
                resp_send_rc = doip_run_pending_poll(s, uds_ctx, original_sid, resp_buf);
            }
        }
    }
    /* Suppress-positive-response: if dispatch returned suppress status,
     * no response frame is sent (ISO 14229-1:2026 §7.7.3). This is
     * handled inside uds_server_process_request — resp_buf->length == 0. */
    s->frames_received++;

    /* [EDS#434] An ECUReset is performed only now, with its response
     * handed to the stack (or suppressed). Not after a failed send: the
     * tester never got its answer, and the connection is torn down. */
    if (resp_send_rc == UDS_STATUS_OK) {
        doip_run_pending_reset(uds_ctx);
    }
    return resp_send_rc;
}

/* Post the request to the executor and wait for it. OK: resp_buf holds the
 * answer (length 0: none) and, if posted, the slot is still held. */
static uds_status_t doip_exec_dispatch(uint8_t        original_sid,
                                       uds_msg_buf_t *req_buf,
                                       uds_msg_buf_t *resp_buf)
{
    uds_status_t  rc = UDS_STATUS_OK;
    eds_elapsed_t age;

    eds_elapsed_init(&age, s_ops->uptime_ms());
    switch (uds_exec_submit(s_exec, DOIP_SRC, req_buf, resp_buf, UDS_ADDRESSING_PHYSICAL)) {
    case UDS_EXEC_POSTED:
        if (!doip_exec_wait_done(&age)) {
            /* Contract 1, a timeout: withdrawn if it has not run yet. */
            uds_exec_release(s_exec, DOIP_SRC);
            s_exec_abandoned = true;
            rc = UDS_STATUS_ERR_TIMEOUT;
        }
        break;
    case UDS_EXEC_REJECT_BUSY:
        /* Another producer's job step runs now: busyRepeatRequest, within P2. */
        (void)uds_server_build_negative_response(original_sid,
                                                  UDS_NRC_BUSY_REPEAT_REQUEST,
                                                  resp_buf);
        break;
    default:
        /* DROPPED is for functional requests; INVALID: no executor slot
         * for EDS_DOIP_UDS_SRC. Nothing to send either way. */
        resp_buf->length = 0U;
        break;
    }
    return rc;
}

/* The executor's job routes its frames here; send each, report it. Ends at
 * the final response, when the job ends without one (aborted with its
 * session), on a send error, or after DOIP_MAX_PENDING_MS. */
static uds_status_t doip_exec_run_job(doip_server_state_t *s,
                                      uint8_t              original_sid,
                                      uds_msg_buf_t       *resp_buf)
{
    uds_status_t         rc   = UDS_STATUS_OK;
    bool                 done = false;
    const uds_msg_buf_t *frame;
    eds_elapsed_t        pending_age;

    eds_elapsed_init(&pending_age, s_ops->uptime_ms());
    while (!done) {
        if (eds_elapsed_since(&pending_age, s_ops->uptime_ms()) >=
            (uint32_t)DOIP_MAX_PENDING_MS) {
            rc = UDS_STATUS_ERR_TIMEOUT;
            break;
        }
        doip_checkin();
        frame = uds_exec_push_frame(s_exec, DOIP_SRC, NULL);
        if (frame != NULL) {
            resp_buf->length = frame->length;
            (void)memcpy(resp_buf->data, frame->data, (size_t)frame->length);
            rc = doip_send_uds_response(s, original_sid, resp_buf);
            uds_exec_push_done(s_exec, DOIP_SRC, rc == UDS_STATUS_OK);
            done = (rc != UDS_STATUS_OK) || !doip_is_response_pending(resp_buf);
        } else if (!uds_exec_job_pending(s_exec, DOIP_SRC)) {
            done = true;
        } else {
            (void)s_exec_wait(DOIP_SRC, DOIP_EXEC_SLICE_MS);
        }
    }
    return rc;
}

#if EDS_ROE_ENABLED
/* [EDS#828] True while this server's source has a started event logic (and
 * the executor routes events): the idle wait then runs in DOIP_EVENT_POLL_MS
 * slices. */
static bool doip_event_started(void)
{
    return (s_exec != NULL) && uds_roe_is_started(DOIP_SRC);
}

/* [EDS#828] A ResponseOnEvent event the executor routed to this source.
 * Called between frames only: before the wait for the next frame starts
 * [EDS#857] and after a wait slice with nothing received. Either way no
 * request is being received on this connection (ISO 14229-1:2026 §9.9.1
 * rule b; the executor itself waits for every slot to be free). Taken, it
 * is copied into tx_buf as a 0x8001 diagnostic message to the tester's
 * logical address and sent once (fire-and-forget, ISO 14229-5 §8.8.2).
 * Without routing active it is dropped: there is no tester address to send
 * it to. Either way the executor is told (event_sent / event_dropped). */
static void doip_exec_send_event(doip_server_state_t *s)
{
    const uds_msg_buf_t *f;
    uds_status_t         rc = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    uint32_t             payload_len;

    if ((s_exec == NULL) || !uds_exec_push_is_event(s_exec, DOIP_SRC)) {
        return;
    }
    f = uds_exec_push_take_event(s_exec, DOIP_SRC);
    if (f == NULL) {
        return;
    }
    payload_len = (uint32_t)f->length + 4U;
    if (s->routing_active && (f->length > 0U) &&
        (payload_len <= (uint32_t)(DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN))) {
        (void)doip_encode_header(s->tx_buf, DOIP_PT_DIAGNOSTIC_MSG, payload_len);
        s->tx_buf[DOIP_HEADER_LEN + 0U] = (uint8_t)((s->logical_address >> 8U) & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 1U] = (uint8_t)(s->logical_address & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 2U] = (uint8_t)((s->tester_address >> 8U) & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 3U] = (uint8_t)(s->tester_address & 0xFFU);
        (void)memcpy(&s->tx_buf[DOIP_HEADER_LEN + 4U], f->data, (size_t)f->length);
        rc = doip_send_all(s, s->tx_buf, (size_t)(DOIP_HEADER_LEN + payload_len));
    }
    if (rc == UDS_STATUS_OK) {
        s->frames_sent++;
        s->events_sent++;
    } else {
        s->events_dropped++;
    }
    uds_exec_push_done(s_exec, DOIP_SRC, rc == UDS_STATUS_OK);
}
#endif /* EDS_ROE_ENABLED */

/* The executor path: no UDS call on this thread. */
static uds_status_t doip_exec_exchange(doip_server_state_t *s,
                                       uint8_t              original_sid,
                                       uds_msg_buf_t       *req_buf,
                                       uds_msg_buf_t       *resp_buf)
{
#if defined(DIAG_WCET_MEASURE)
    /* [EDS#796] The executor path: posted to the executor (t0), its answer
     * seen here (exec_wait), handed to the stack (exec_path). A response
     * that starts a pending job (0x78) is not a sample. */
    static wcet_stats_t s_exec_wait_wcet = WCET_STATS_INIT;
    static wcet_stats_t s_exec_path_wcet = WCET_STATS_INIT;
    uint64_t wcet_t0 = wcet_now();
#endif
    uds_status_t rc      = doip_exec_dispatch(original_sid, req_buf, resp_buf);
    bool         pending = false;
#if defined(DIAG_WCET_MEASURE)
    uint64_t wcet_t1 = wcet_now();
#endif

    if (rc == UDS_STATUS_OK) {
        if (resp_buf->length > 0U) {
            rc = doip_send_uds_response(s, original_sid, resp_buf);
            pending = (rc == UDS_STATUS_OK) && doip_is_response_pending(resp_buf);
#if defined(DIAG_WCET_MEASURE)
            if ((rc == UDS_STATUS_OK) && !pending) {
                uint64_t wcet_t2 = wcet_now();

                static wcet_stats_t s_doip_pre_wcet = WCET_STATS_INIT;

                wcet_sample_deferred(&s_exec_wait_wcet, "exec_wait", wcet_t1 - wcet_t0, 50U);
                wcet_sample_deferred(&s_exec_path_wcet, "exec_path", wcet_t2 - wcet_t0, 50U);
                wcet_sample_deferred(&s_doip_pre_wcet, "doip_pre", wcet_t0 - s_wcet_fwd_t0, 50U);
                s_wcet_path_end  = wcet_t2;
                s_wcet_path_done = true;
            }
#endif
        }
        /* Contract 1: sent, suppressed, or a send error. An ECUReset the
         * request owes is performed by the executor after this, even when
         * the send failed: the request ran (EDS#197, as for a producer that
         * dropped). */
        uds_exec_release(s_exec, DOIP_SRC);
    }
    if (pending) {
        rc = (s_doip_pending_cb != NULL)
            ? doip_run_pending(s, NULL, original_sid, resp_buf)
            : doip_exec_run_job(s, original_sid, resp_buf);
    }
    s->frames_received++;
    return rc;
}

/* ---------------------------------------------------------------------------
 * Internal: doip_send_uds_response
 *
 * Send one UDS response as a DoIP DiagnosticMessage from this ECU to the
 * tester. Moved out of doip_handle_frame() unchanged (EDS#423) so the
 * response-pending continuation sends its frames the same way.
 * ------------------------------------------------------------------------ */

static uds_status_t doip_send_uds_response(doip_server_state_t *s,
                                           uint8_t original_sid,
                                           uds_msg_buf_t *resp_buf)
{
    uds_status_t resp_send_rc = UDS_STATUS_OK;

    /* Encode DoIP Diagnostic Message response:
     * payload = our_logical_addr(2B) + tester_addr(2B) + UDS_resp(N) */
    uint32_t resp_payload_len = (uint32_t)resp_buf->length + 4U;

    /* [Issue #108] The dispatched positive response does not fit
     * this connection's DoIP frame budget (uds_msg_buf_t.data is
     * sized up to UDS_MAX_PAYLOAD_LEN=4095 bytes, 11 bytes above
     * what a DOIP_MAX_PDU_SIZE frame can carry after the 4-byte
     * DoIP address header and DOIP_HEADER_LEN). The request's
     * positive ack was already sent (ISO 13400-2 §9.5), so the
     * tester is committed to waiting for a response frame here —
     * dropping it silently just leaves the tester to time out on
     * its own P2 timer. Downgrade to a UDS negative response
     * (NRC 0x14 RESPONSE_TOO_LONG, ISO 14229-1) instead: it is
     * always small (SID + 0x7F + original SID + NRC), so it is
     * guaranteed to fit, and gives the tester a deterministic
     * protocol-level rejection rather than silence.
     *
     * Deliberately NOT counted in ctx->negative_response_count: that
     * counter lives in the UDS core (core/uds_server.c) and tracks
     * outcomes of the *dispatch* itself (bad SID, access denied,
     * handler error) — see uds_server_process_request(). Here,
     * dispatch succeeded (dispatch_rc == UDS_STATUS_OK); the
     * *transport* is what could not carry the result. Folding this
     * in would blur two different failure classes behind one
     * counter and would mean reaching into uds_server_ctx_t's
     * internals from the transport layer, which this module
     * otherwise never does (uds_ctx is always treated as opaque,
     * passed only to uds_server_process_request() and, for EDS#434,
     * uds_server_take_pending_reset()). */
    if (resp_payload_len > (uint32_t)(DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN)) {
        (void)uds_server_build_negative_response(original_sid,
                                                  UDS_NRC_RESPONSE_TOO_LONG,
                                                  resp_buf);
        resp_payload_len = (uint32_t)resp_buf->length + 4U;
    }
    /* This guard now always holds once the downgrade above has run
     * (the NRC PDU it builds is a fixed 3 bytes, well under budget);
     * kept as an explicit, self-contained check anyway — rather than
     * an `else`/unconditional fall-through — so this block's
     * correctness never silently depends on that invariant holding
     * elsewhere. */
    if (resp_payload_len <= (uint32_t)(DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN)) {
        (void)doip_encode_header(s->tx_buf, DOIP_PT_DIAGNOSTIC_MSG,
                                 resp_payload_len);
        s->tx_buf[DOIP_HEADER_LEN + 0U] = (uint8_t)((s->logical_address >> 8U) & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 1U] = (uint8_t)(s->logical_address & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 2U] = (uint8_t)((s->tester_address >> 8U) & 0xFFU);
        s->tx_buf[DOIP_HEADER_LEN + 3U] = (uint8_t)(s->tester_address & 0xFFU);
        (void)memcpy(&s->tx_buf[DOIP_HEADER_LEN + 4U],
                     resp_buf->data,
                     (size_t)resp_buf->length);

        resp_send_rc = doip_send_all(
            s, s->tx_buf, (size_t)(DOIP_HEADER_LEN + resp_payload_len));
        if (resp_send_rc == UDS_STATUS_OK) {
            s->frames_sent++;
        }
    }

    return resp_send_rc;
}

/* True for a 7F xx 78 (requestCorrectlyReceived-ResponsePending) response. */
static bool doip_is_response_pending(const uds_msg_buf_t *resp_buf)
{
    return (resp_buf->length == 3U) &&
           (resp_buf->data[0] == 0x7FU) &&
           (resp_buf->data[2] == (uint8_t)UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING);
}

/* ---------------------------------------------------------------------------
 * Internal: doip_run_pending  [EDS#423]
 *
 * Drive a response-pending exchange to its final response through the
 * registered continuation -- see eds_doip_set_pending_callback().
 * ------------------------------------------------------------------------ */

static uds_status_t doip_run_pending(doip_server_state_t *s,
                                     uds_server_ctx_t    *uds_ctx,
                                     uint8_t original_sid,
                                     uds_msg_buf_t *resp_buf)
{
    uds_status_t  rc = UDS_STATUS_OK;
    bool          more = true;
    eds_elapsed_t pending_age;

    eds_elapsed_init(&pending_age, s_ops->uptime_ms());

    while (more && doip_is_response_pending(resp_buf)) {
        if (eds_elapsed_since(&pending_age, s_ops->uptime_ms()) >=
            (uint32_t)DOIP_MAX_PENDING_MS) {
            rc = UDS_STATUS_ERR_TIMEOUT;
            break;
        }
        doip_checkin();
        s_srv_job.frame = resp_buf;
        s_srv_job.more  = false;
        if (!doip_on_server(uds_ctx, doip_srv_pending_cb, NULL)) {
            rc = UDS_STATUS_ERR_TIMEOUT;
            break;
        }
        more = s_srv_job.more;
        if (more) {
            rc = doip_send_uds_response(s, original_sid, resp_buf);
            if (rc != UDS_STATUS_OK) {
                break;
            }
        }
    }
    return rc;
}

/* ---------------------------------------------------------------------------
 * Internal: doip_run_pending_poll  [EDS#282]
 *
 * Drive the server's pending job (uds_server_defer()) to its final
 * response: poll inside the lock pair, send each frame, report it sent.
 * Lock path only: on the executor, doip_exec_run_job() does this.
 * Bounded by DOIP_MAX_PENDING_MS as the callback path is, as a backstop to
 * UDS_SERVER_MAX_PENDING_MS. A failed send or the bound returns an error,
 * and the caller closes the connection, which aborts the job.
 * ------------------------------------------------------------------------ */

static uds_status_t doip_run_pending_poll(doip_server_state_t *s,
                                          uds_server_ctx_t    *uds_ctx,
                                          uint8_t              original_sid,
                                          uds_msg_buf_t       *resp_buf)
{
    uds_status_t      rc   = UDS_STATUS_OK;
    bool              done = false;
    uds_poll_result_t poll_rc;
    eds_elapsed_t     pending_age;

    eds_elapsed_init(&pending_age, s_ops->uptime_ms());

    while (!done) {
        if (eds_elapsed_since(&pending_age, s_ops->uptime_ms()) >=
            (uint32_t)DOIP_MAX_PENDING_MS) {
            rc = UDS_STATUS_ERR_TIMEOUT;
            break;
        }
        doip_checkin();
        s_srv_job.frame = resp_buf;
        (void)doip_on_server(uds_ctx, doip_srv_poll, NULL);
        poll_rc = s_srv_job.rc;

        switch (poll_rc) {
            case UDS_POLL_FRAME:
                rc = doip_send_uds_response(s, original_sid, resp_buf);
                if (rc != UDS_STATUS_OK) {
                    done = true;
                } else {
                    done = !doip_is_response_pending(resp_buf);
                    (void)doip_on_server(uds_ctx, doip_srv_frame_sent, NULL);
                }
                break;

            case UDS_POLL_NOTHING_NOW:
                if (s_ops->sleep_ms != NULL) {
                    s_ops->sleep_ms(1U);
                }
                break;

            case UDS_POLL_IDLE:
            default:
                done = true;
                break;
        }
    }
    return rc;
}

/* ---------------------------------------------------------------------------
 * Internal: doip_run_pending_reset  [EDS#434]
 *
 * service_0x11 only records a reset (pending_reset_type) so that its
 * positive response goes out first; CAN poll loops then perform it, and
 * until EDS#434 no DoIP path did. Take it inside the lock pair, as dispatch
 * set it, and hand it to the binding's ecu_reset op, which drains the
 * response, flushes NVM and resets. Returns only if the platform does not
 * support the reset type. Lock path only: on the executor, the executor
 * takes the reset and performs it once the slot is released.
 * ------------------------------------------------------------------------ */

static void doip_run_pending_reset(uds_server_ctx_t *uds_ctx)
{
    uint8_t reset_type;

    s_srv_reset_type = 0U;
    (void)doip_on_server(uds_ctx, doip_srv_take_reset, NULL);
    reset_type = s_srv_reset_type;

    if (reset_type != 0U) {
        s_ops->ecu_reset(reset_type);
    }
}

/* ---------------------------------------------------------------------------
 * Internal: doip_lifetime_spent  [EDS#412]
 *
 * True once the connection opened at conn_age has been open for
 * DOIP_MAX_CONNECTION_LIFETIME_MS; counts the forced close.
 * ------------------------------------------------------------------------ */

static bool doip_lifetime_spent(doip_server_state_t *s, const eds_elapsed_t *conn_age)
{
    bool spent = false;

    if (eds_elapsed_since(conn_age, s_ops->uptime_ms()) >=
        (uint32_t)DOIP_MAX_CONNECTION_LIFETIME_MS) {
        s->connections_lifetime_capped++;
        spent = true;
    }
    return spent;
}

/* ---------------------------------------------------------------------------
 * [EDS#571] Generic header handling on TCP (ISO 13400-2)
 * ------------------------------------------------------------------------ */

/* Payload types served on a TCP connection. 0x0008 (a tester's alive check
 * response) is accepted and ignored. Anything else gets NACK 0x01. */
static bool doip_tcp_type_known(uint16_t payload_type)
{
    return (payload_type == DOIP_PT_ROUTING_ACT_REQ) ||
           (payload_type == DOIP_PT_ALIVE_CHECK_REQ) ||
           (payload_type == DOIP_PT_ALIVE_CHECK_RESP) ||
           (payload_type == DOIP_PT_DIAGNOSTIC_MSG);
}

/* Payload length valid for a known TCP payload type: routing activation 7,
 * or 11 with the OEM-specific field; alive check request 0, response 2;
 * diagnostic message SA + TA + at least one UDS byte. */
static bool doip_tcp_length_valid(uint16_t payload_type, uint32_t payload_len)
{
    bool valid;

    switch (payload_type) {
    case DOIP_PT_ROUTING_ACT_REQ:  valid = (payload_len == 7U) || (payload_len == 11U); break;
    case DOIP_PT_ALIVE_CHECK_REQ:  valid = (payload_len == 0U);                         break;
    case DOIP_PT_ALIVE_CHECK_RESP: valid = (payload_len == 2U);                         break;
    default:                       valid = (payload_len >= 5U);                         break;
    }
    return valid;
}

static void doip_send_generic_nack(doip_server_state_t *s, uint8_t nack_code)
{
    (void)doip_send_frame(s, DOIP_PT_GENERIC_NACK, &nack_code, 1U);
}

/* ===========================================================================
 * [EDS#392] Vehicle discovery over UDP
 *
 * Served on the server thread, between TCP waits (doip_wait_tcp()), so it
 * adds no thread and no new unsupervised surface. Reactive answers go to
 * the requester's own address and port (the CDA sends from 13400,
 * python-doipclient from an ephemeral port); announcements go to
 * 255.255.255.255:13400.
 * ======================================================================== */

/* Vehicle identification response payload: VIN(17) LA(2) EID(6) GID(6)
 * further action(1), plus the optional VIN/GID sync status(1). */
#define DOIP_VAM_PAYLOAD_LEN       (32U)
#define DOIP_VAM_PAYLOAD_LEN_SYNC  (33U)
/* Entity status response: node type(1) max sockets(1) open sockets(1)
 * max data size(4). */
#define DOIP_ENTITY_STATUS_PAYLOAD_LEN (7U)
/* The server serves one TCP connection at a time (DOIP_MAX_CONNECTIONS is a
 * listen() backlog), so that is the number it reports. */
#define DOIP_MAX_CONCURRENT_SOCKETS (1U)

/* UDP payloads larger than this cannot be held, whatever their type. */
#define DOIP_UDP_MAX_PAYLOAD ((uint32_t)DOIP_UDP_RX_BUF_LEN - (uint32_t)DOIP_HEADER_LEN)

/* Payload types that are themselves responses. Never answered, not even
 * with a NACK: two entities on one segment would otherwise NACK each
 * other's announcements forever, and our own broadcast echo is one too. */
static bool doip_udp_is_response_type(uint16_t payload_type)
{
    return (payload_type == DOIP_PT_GENERIC_NACK) ||
           (payload_type == DOIP_PT_VEHICLE_ANNOUNCE) ||
           (payload_type == DOIP_PT_ENTITY_STATUS_RESP) ||
           (payload_type == DOIP_PT_POWER_MODE_RESP);
}

static bool doip_udp_is_vir_type(uint16_t payload_type)
{
    return (payload_type == DOIP_PT_VEHICLE_ID_REQ) ||
           (payload_type == DOIP_PT_VEHICLE_ID_REQ_EID) ||
           (payload_type == DOIP_PT_VEHICLE_ID_REQ_VIN);
}

/* Expected payload length of a request served on UDP; false if the type is
 * not served on UDP. */
static bool doip_udp_expected_len(uint16_t payload_type, uint32_t *len)
{
    bool served = true;

    switch (payload_type) {
    case DOIP_PT_VEHICLE_ID_REQ:     *len = 0U;                       break;
    case DOIP_PT_VEHICLE_ID_REQ_EID: *len = (uint32_t)DOIP_EID_LEN;   break;
    case DOIP_PT_VEHICLE_ID_REQ_VIN: *len = (uint32_t)DOIP_VIN_LEN;   break;
    case DOIP_PT_ENTITY_STATUS_REQ:  *len = 0U;                       break;
    case DOIP_PT_POWER_MODE_REQ:     *len = 0U;                       break;
    default:                         served = false;                  break;
    }
    return served;
}

static void doip_get_eid(uint8_t eid[DOIP_EID_LEN])
{
    int rc = -1;

    if (s_discovery.eid_set) {
        (void)memcpy(eid, s_discovery.eid, (size_t)DOIP_EID_LEN);
        rc = 0;
    } else if (s_ops->get_eid != NULL) {
        rc = s_ops->get_eid(eid);
    } else {
        /* no EID source: all zeros below */
    }
    if (rc != 0) {
        (void)memset(eid, 0, (size_t)DOIP_EID_LEN);
    }
}

/* VIN for a response, read through the integrator's callback where the
 * server is owned (doip_on_server(): the executor, or the deprecated lock
 * pair), so the DID path sees a consistent session/security state.
 * false: not available (no callback, the safety wrapper refused, or the
 * executor did not run the read in time). */
static bool doip_read_vin(uds_server_ctx_t *uds_ctx, uint8_t vin[DOIP_VIN_LEN])
{
    uds_status_t rc = UDS_STATUS_ERR_NOT_INITIALIZED;

    if (s_discovery.get_vin != NULL) {
        s_srv_vin.rc = UDS_STATUS_ERR_NOT_INITIALIZED;
        if (doip_on_server(uds_ctx, doip_srv_read_vin, NULL)) {
            rc = s_srv_vin.rc;
            (void)memcpy(vin, s_srv_vin.vin, (size_t)DOIP_VIN_LEN);
        }
    }
    if (rc != UDS_STATUS_OK) {
        /* ISO 13400-2 invalidity value for a VIN that is not available. */
        (void)memset(vin, 0, (size_t)DOIP_VIN_LEN);
    }
    return (rc == UDS_STATUS_OK);
}

static void doip_udp_send(doip_server_state_t *s,
                          const eds_doip_udp_peer_t *peer,
                          uint16_t payload_type,
                          const uint8_t *payload,
                          uint32_t payload_len)
{
    /* Callers pass at most DOIP_VAM_PAYLOAD_LEN_SYNC bytes. */
    (void)doip_encode_header(s->udp_tx_buf, payload_type, payload_len);
    if (payload_len > 0U) {
        (void)memcpy(&s->udp_tx_buf[DOIP_HEADER_LEN], payload, (size_t)payload_len);
    }
    int rc = s_ops->udp_sendto(s->udp_ctx, peer, s->udp_tx_buf,
                               (size_t)(DOIP_HEADER_LEN + payload_len));
    if (rc < 0) {
        s->udp_send_failed++;
    }
}

/* Build a vehicle identification response / announcement payload. Returns
 * its length: 32, or 33 with sync status "incomplete" when the VIN is not
 * available. vin_out receives the VIN used (zeros when not available). */
static uint32_t doip_build_vam(const doip_server_state_t *s,
                               uds_server_ctx_t *uds_ctx,
                               uint8_t payload[DOIP_VAM_PAYLOAD_LEN_SYNC],
                               bool *vin_ok)
{
    *vin_ok = doip_read_vin(uds_ctx, &payload[0]);
    payload[17] = (uint8_t)((s->logical_address >> 8U) & 0xFFU);
    payload[18] = (uint8_t)(s->logical_address & 0xFFU);
    doip_get_eid(&payload[19]);
    if (s_discovery.gid_set) {
        (void)memcpy(&payload[25], s_discovery.gid, (size_t)DOIP_GID_LEN);
    } else {
        (void)memcpy(&payload[25], &payload[19], (size_t)DOIP_GID_LEN);
    }
    payload[31] = s_discovery.further_action;
    payload[32] = DOIP_SYNC_STATUS_INCOMPLETE;
    return *vin_ok ? DOIP_VAM_PAYLOAD_LEN : DOIP_VAM_PAYLOAD_LEN_SYNC;
}

/* The reply rate cap (DOIP_UDP_MAX_REPLIES_PER_S). true: this reply may go;
 * false: drop the datagram and count it. */
static bool doip_udp_reply_allowed(doip_server_state_t *s)
{
    uint32_t now = s_ops->uptime_ms();

    if ((uint32_t)(now - s->udp_rate_window_ms) >= 1000U) {
        s->udp_rate_window_ms    = now;
        s->udp_replies_in_window = 0U;
    }
    if (s->udp_replies_in_window >= (uint32_t)DOIP_UDP_MAX_REPLIES_PER_S) {
        s->udp_dropped++;
        return false;
    }
    s->udp_replies_in_window++;
    s->udp_replied++;
    return true;
}

static void doip_udp_send_nack(doip_server_state_t *s,
                               const eds_doip_udp_peer_t *peer,
                               uint8_t nack_code)
{
    if (doip_udp_reply_allowed(s)) {
        doip_udp_send(s, peer, DOIP_PT_GENERIC_NACK, &nack_code, 1U);
    }
}

/* ---------------------------------------------------------------------------
 * Public: doip_handle_udp_datagram  [EDS#392]
 * ------------------------------------------------------------------------ */

uds_status_t doip_handle_udp_datagram(doip_server_state_t       *s,
                                      uds_server_ctx_t          *uds_ctx,
                                      const uint8_t             *buf,
                                      uint32_t                   len,
                                      const eds_doip_udp_peer_t *peer)
{
    if ((s == NULL) || (uds_ctx == NULL) || (buf == NULL) || (peer == NULL) ||
        (s_ops == NULL) || (s->udp_ctx == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    /* Too short to hold a header: nothing to judge or answer. */
    if (len < (uint32_t)DOIP_HEADER_LEN) {
        return UDS_STATUS_OK;
    }

    uint8_t  version      = buf[DOIP_HDR_OFF_VERSION];
    uint16_t payload_type = ((uint16_t)buf[DOIP_HDR_OFF_TYPE_HI] << 8U) |
                             (uint16_t)buf[DOIP_HDR_OFF_TYPE_LO];
    uint32_t payload_len  = ((uint32_t)buf[DOIP_HDR_OFF_LEN_3] << 24U) |
                            ((uint32_t)buf[DOIP_HDR_OFF_LEN_2] << 16U) |
                            ((uint32_t)buf[DOIP_HDR_OFF_LEN_1] <<  8U) |
                             (uint32_t)buf[DOIP_HDR_OFF_LEN_0];

    if (doip_udp_is_response_type(payload_type)) {
        return UDS_STATUS_OK;
    }

    /* Generic header handling, ISO 13400-2. UDP has no socket to close, so
     * the "close the socket" cases become NACK and discard. */
    bool version_ok = (version == DOIP_VERSION) ||
                      ((version == DOIP_VERSION_DEFAULT) &&
                       doip_udp_is_vir_type(payload_type));
    if (!version_ok ||
        (((uint8_t)(version ^ buf[DOIP_HDR_OFF_INV_VERSION])) != 0xFFU)) {
        doip_udp_send_nack(s, peer, DOIP_HDR_NACK_INCORRECT_PATTERN);
        return UDS_STATUS_OK;
    }
    uint32_t expected_len = 0U;
    if (!doip_udp_expected_len(payload_type, &expected_len)) {
        doip_udp_send_nack(s, peer, DOIP_HDR_NACK_UNKNOWN_TYPE);
        return UDS_STATUS_OK;
    }
    if (payload_len > DOIP_UDP_MAX_PAYLOAD) {
        doip_udp_send_nack(s, peer, DOIP_HDR_NACK_MSG_TOO_LARGE);
        return UDS_STATUS_OK;
    }
    if ((payload_len != expected_len) ||
        (len != ((uint32_t)DOIP_HEADER_LEN + payload_len))) {
        doip_udp_send_nack(s, peer, DOIP_HDR_NACK_INVALID_LENGTH);
        return UDS_STATUS_OK;
    }

    const uint8_t *payload = &buf[DOIP_HEADER_LEN];
    uint8_t out[DOIP_VAM_PAYLOAD_LEN_SYNC];

    switch (payload_type) {
    case DOIP_PT_VEHICLE_ID_REQ:
    case DOIP_PT_VEHICLE_ID_REQ_EID:
    case DOIP_PT_VEHICLE_ID_REQ_VIN: {
        bool vin_ok = false;
        uint32_t out_len = doip_build_vam(s, uds_ctx, out, &vin_ok);
        /* A filtered request that does not match gets no answer at all
         * (ISO 13400-2). A VIN that is not available never matches. */
        bool match = true;
        if (payload_type == DOIP_PT_VEHICLE_ID_REQ_EID) {
            match = (memcmp(payload, &out[19], (size_t)DOIP_EID_LEN) == 0);
        } else if (payload_type == DOIP_PT_VEHICLE_ID_REQ_VIN) {
            match = vin_ok && (memcmp(payload, &out[0], (size_t)DOIP_VIN_LEN) == 0);
        } else {
            /* 0x0001: everyone answers */
        }
        if (match && doip_udp_reply_allowed(s)) {
            doip_udp_send(s, peer, DOIP_PT_VEHICLE_ANNOUNCE, out, out_len);
        }
        break;
    }
    case DOIP_PT_ENTITY_STATUS_REQ:
        out[0] = DOIP_NODE_TYPE_NODE;
        out[1] = (uint8_t)DOIP_MAX_CONCURRENT_SOCKETS;
        out[2] = (s->conn_ctx != NULL) ? 1U : 0U;
        out[3] = (uint8_t)(((uint32_t)DOIP_MAX_PDU_SIZE >> 24U) & 0xFFU);
        out[4] = (uint8_t)(((uint32_t)DOIP_MAX_PDU_SIZE >> 16U) & 0xFFU);
        out[5] = (uint8_t)(((uint32_t)DOIP_MAX_PDU_SIZE >>  8U) & 0xFFU);
        out[6] = (uint8_t)((uint32_t)DOIP_MAX_PDU_SIZE & 0xFFU);
        if (doip_udp_reply_allowed(s)) {
            doip_udp_send(s, peer, DOIP_PT_ENTITY_STATUS_RESP, out,
                          (uint32_t)DOIP_ENTITY_STATUS_PAYLOAD_LEN);
        }
        break;
    case DOIP_PT_POWER_MODE_REQ:
    default: /* only DOIP_PT_POWER_MODE_REQ reaches here */
        out[0] = (s_discovery.get_power_mode != NULL) ?
                 s_discovery.get_power_mode() : DOIP_POWER_MODE_READY;
        if (doip_udp_reply_allowed(s)) {
            doip_udp_send(s, peer, DOIP_PT_POWER_MODE_RESP, out, 1U);
        }
        break;
    }
    return UDS_STATUS_OK;
}

/* Read and answer up to DOIP_UDP_MAX_PER_WAKE queued datagrams. */
static void doip_udp_service(doip_server_state_t *s, uds_server_ctx_t *uds_ctx)
{
    for (uint32_t i = 0U; i < (uint32_t)DOIP_UDP_MAX_PER_WAKE; i++) {
        eds_doip_udp_peer_t peer = { 0U, 0U };
        int n = s_ops->udp_recvfrom(s->udp_ctx, s->udp_rx_buf,
                                    sizeof(s->udp_rx_buf), &peer);
        if (n < 0) {
            break; /* DOIP_UDP_NO_DATA, or an error: try again next wake */
        }
        s->udp_received++;
        (void)doip_handle_udp_datagram(s, uds_ctx, s->udp_rx_buf, (uint32_t)n, &peer);
    }
}

/* Run the announcement schedule: start a burst if one was requested, send
 * the one that is due. Returns ms until the next one is due, UINT32_MAX if
 * none is pending. */
static uint32_t doip_announce_step(doip_server_state_t *s, uds_server_ctx_t *uds_ctx)
{
    uint32_t now = s_ops->uptime_ms();

    if (s_announce_requested) {
        s_announce_requested = false;
        if (s_discovery.announce) {
            /* A_DoIP_Announce_Wait jitter, seeded from the EID so entities
             * powered together pick different delays; no TRNG needed. */
            uint8_t  eid[DOIP_EID_LEN];
            uint32_t seed = now;
            doip_get_eid(eid);
            for (uint32_t i = 0U; i < (uint32_t)DOIP_EID_LEN; i++) {
                seed = (seed * 31U) + (uint32_t)eid[i];
            }
            s->announce_remaining = (uint8_t)DOIP_ANNOUNCE_NUM;
            s->announce_anchor_ms = now;
            s->announce_delay_ms  = seed % ((uint32_t)DOIP_ANNOUNCE_WAIT_MAX_MS + 1U);
        }
    }
    if (s->announce_remaining == 0U) {
        return UINT32_MAX;
    }
    uint32_t elapsed = now - s->announce_anchor_ms;
    if (elapsed < s->announce_delay_ms) {
        return s->announce_delay_ms - elapsed;
    }

    static const eds_doip_udp_peer_t broadcast = {
        DOIP_UDP_BROADCAST_ADDR, (uint16_t)DOIP_PORT
    };
    uint8_t out[DOIP_VAM_PAYLOAD_LEN_SYNC];
    bool vin_ok = false;
    uint32_t out_len = doip_build_vam(s, uds_ctx, out, &vin_ok);
    doip_udp_send(s, &broadcast, DOIP_PT_VEHICLE_ANNOUNCE, out, out_len);
    s->announcements_sent++;
    s->announce_remaining--;
    s->announce_anchor_ms = now;
    s->announce_delay_ms  = (uint32_t)DOIP_ANNOUNCE_INTERVAL_MS;
    return (s->announce_remaining > 0U) ? (uint32_t)DOIP_ANNOUNCE_INTERVAL_MS : UINT32_MAX;
}

/* Wait up to timeout_ms for tcp_ctx to become readable, serving discovery
 * meanwhile. true: TCP is readable (or the wait op failed), so the caller
 * makes its usual TCP call, which returns at once; false: timeout_ms passed
 * on the uptime clock with nothing on TCP, which the caller treats exactly
 * as its TCP call timing out. Measuring the whole timeout on the clock,
 * across UDP wakes, keeps an idle poll worth DOIP_IDLE_POLL_MS (EDS#400).
 * Checks in on every wake (EDS#399). */
static bool doip_wait_tcp(doip_server_state_t *s, uds_server_ctx_t *uds_ctx,
                          void *tcp_ctx, uint32_t timeout_ms)
{
    eds_elapsed_t waited;
    eds_elapsed_init(&waited, s_ops->uptime_ms());

    for (;;) {
        uint32_t next_announce = doip_announce_step(s, uds_ctx);
        uint32_t spent = eds_elapsed_since(&waited, s_ops->uptime_ms());
        if (spent >= timeout_ms) {
            return false;
        }
        uint32_t left = timeout_ms - spent;
        if (next_announce < left) {
            left = next_announce;
        }
        int ready = s_ops->wait_readable(tcp_ctx, s->udp_ctx, left);
        doip_checkin();
        if (ready < 0) {
            return true;
        }
        if (((uint32_t)ready & DOIP_READY_UDP) != 0U) {
            doip_udp_service(s, uds_ctx);
        }
        if (((uint32_t)ready & DOIP_READY_TCP) != 0U) {
            return true;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Internal: alive check on contention  [EDS#409]
 *
 * While a tester is connected, the server takes a second one from the
 * listen backlog without blocking (tcp_accept() with timeout 0, which both
 * in-tree bindings implement as a poll), reads only its routing activation
 * request, and sends the current tester an alive check request (0x0007).
 * Any frame from the current tester within DOIP_ALIVE_CHECK_TIMEOUT_MS
 * proves it alive: the waiting tester gets routing activation response 0x01
 * and is closed. No frame: the current tester is closed through the usual
 * disconnect path (executor disconnect, end of DoIP's session) and the
 * waiting one takes the slot. The waiting socket is never dispatched to UDS,
 * so it needs no producer slot on the executor.
 * ------------------------------------------------------------------------ */

/** Routing activation request payload, 7 bytes or 11 with the OEM field. */
#define DOIP_RA_REQ_MAX_LEN (11U)

typedef struct doip_waiting {
    void    *conn;                       /**< NULL: nobody is waiting. */
    uint32_t ra_len;
    uint8_t  ra[DOIP_RA_REQ_MAX_LEN];    /**< Its routing activation request. */
} doip_waiting_t;

/* [EDS#218] One more connection that did no work; past the threshold, the
 * next DOIP_RECONNECT_BACKOFF_REJECTS connections are rejected unread. */
static void doip_note_idle_connection(uint32_t *rapid_reconnects,
                                      uint32_t *backoff_rejects_remaining)
{
    (*rapid_reconnects)++;
    if (*rapid_reconnects >= (uint32_t)DOIP_RAPID_RECONNECT_THRESHOLD) {
        *backoff_rejects_remaining = (uint32_t)DOIP_RECONNECT_BACKOFF_REJECTS;
        *rapid_reconnects = 0U;
    }
}

/* Read exactly len bytes from conn within budget_ms of age, each read
 * bounded by DOIP_TCP_RECV_TIMEOUT_MS and the EDS#193 attempt cap.
 * Checks in after every read (EDS#399). */
static bool doip_read_bounded(void *conn, uint8_t *buf, uint32_t len,
                              const eds_elapsed_t *age, uint32_t budget_ms)
{
    uint32_t got      = 0U;
    uint32_t attempts = 0U;

    while (got < len) {
        uint32_t spent = eds_elapsed_since(age, s_ops->uptime_ms());
        if ((spent >= budget_ms) || (attempts >= (uint32_t)DOIP_MAX_FRAME_READ_ATTEMPTS)) {
            return false;
        }
        attempts++;
        uint32_t wait = budget_ms - spent;
        if (wait > (uint32_t)DOIP_TCP_RECV_TIMEOUT_MS) {
            wait = (uint32_t)DOIP_TCP_RECV_TIMEOUT_MS;
        }
        int n = s_ops->tcp_recv(conn, &buf[got], (size_t)(len - got), wait);
        doip_checkin();
        if (n == DOIP_TCP_RECV_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        got += (uint32_t)n;
    }
    return true;
}

/* Routing activation response on a connection that is not the current
 * one, naming that connection's tester. */
static void doip_send_ra_on(doip_server_state_t *s, void *conn, uint16_t tester,
                            uint8_t resp_code)
{
    void    *cur_conn   = s->conn_ctx;
    uint16_t cur_tester = s->tester_address;

    s->conn_ctx       = conn;
    s->tester_address = tester;
    (void)doip_send_routing_activation_response(s, resp_code);
    s->conn_ctx       = cur_conn;
    s->tester_address = cur_tester;
}

/* Take one waiting tester from the backlog, if any, and read its routing
 * activation request. true: w->conn waits for the alive check. false:
 * nobody waits, or the tester was rejected (EDS#218 backoff), sent no valid
 * request in DOIP_WAITING_RA_TIMEOUT_MS, or asked for an activation type
 * the server does not support; it has been closed. */
static bool doip_take_waiting(doip_server_state_t *s, void *server_ctx,
                              doip_waiting_t *w, uint32_t *rapid_reconnects,
                              uint32_t *backoff_rejects_remaining)
{
    void         *conn = NULL;
    uint8_t       hdr[DOIP_HEADER_LEN];
    uint16_t      type = 0U;
    uint32_t      len  = 0U;
    eds_elapsed_t age;

    if (s_ops->tcp_accept(server_ctx, &conn, 0U) != 0) {
        return false;
    }
    if (*backoff_rejects_remaining > 0U) {
        s_ops->tcp_close(conn);
        (*backoff_rejects_remaining)--;
        s->connections_rate_rejected++;
        return false;
    }

    eds_elapsed_init(&age, s_ops->uptime_ms());
    bool ok = doip_read_bounded(conn, hdr, (uint32_t)DOIP_HEADER_LEN, &age,
                                (uint32_t)DOIP_WAITING_RA_TIMEOUT_MS) &&
              (doip_parse_header(hdr, &type, &len) == UDS_STATUS_OK) &&
              (type == DOIP_PT_ROUTING_ACT_REQ) &&
              doip_tcp_length_valid(type, len) &&
              doip_read_bounded(conn, w->ra, len, &age,
                                (uint32_t)DOIP_WAITING_RA_TIMEOUT_MS);
    if (ok && !doip_activation_type_supported(w->ra[2])) {
        /* Same answer as on the current connection: an activation type
         * other than 0x00 and 0x01 is not supported. */
        doip_send_ra_on(s, conn, (uint16_t)(((uint16_t)w->ra[0] << 8U) | (uint16_t)w->ra[1]),
                        DOIP_RA_RESP_BAD_TYPE);   /* [EDS#726] */
        ok = false;
    }
    if (!ok) {
        s_ops->tcp_close(conn);
        s->waiting_dropped++;
        doip_note_idle_connection(rapid_reconnects, backoff_rejects_remaining);
        return false;
    }
    w->conn   = conn;
    w->ra_len = len;
    return true;
}

/* The current tester answered: refuse the waiting one, 0x01 or 0x03 (EDS#694). */
static void doip_refuse_waiting(doip_server_state_t *s, doip_waiting_t *w,
                                uint32_t *rapid_reconnects,
                                uint32_t *backoff_rejects_remaining)
{
    uint16_t waiting_sa = (uint16_t)(((uint16_t)w->ra[0] << 8U) | (uint16_t)w->ra[1]);

    /* [EDS#694] ISO 13400-2:2025 Figure 27: the newcomer's SA is the one
     * registered on the live socket: 0x03. Another SA, and every socket in
     * use by a live tester: 0x01. */
    doip_send_ra_on(s, w->conn, waiting_sa,
                    (waiting_sa == s->tester_address) ? DOIP_RA_RESP_SA_ACTIVE
                                                      : DOIP_RA_RESP_NO_SOCKET);
    s_ops->tcp_close(w->conn);
    w->conn = NULL;
    s->testers_refused++;
    doip_note_idle_connection(rapid_reconnects, backoff_rejects_remaining);
}

/* A tester waits: send the current one 0x0007 and start the clock. false:
 * the send failed, so the current tester is gone already. */
static bool doip_start_alive_check(doip_server_state_t *s, eds_elapsed_t *alive_age)
{
    if (doip_send_frame(s, DOIP_PT_ALIVE_CHECK_REQ, NULL, 0U) != UDS_STATUS_OK) {
        return false;
    }
    s->alive_checks_sent++;
    eds_elapsed_init(alive_age, s_ops->uptime_ms());
    return true;
}

/* ---------------------------------------------------------------------------
 * Public: eds_doip_server_run
 *
 * Blocking server loop. One connection at a time per logical address.
 * Multiple clients connect sequentially; concurrent clients share the same
 * UDS session (routing_active is reset on new connection).
 *
 * [EDS#400] Between frames the server waits in DOIP_IDLE_POLL_MS polls,
 * bounded by the inactivity counts in doip_server.h; inside a frame each
 * read is bounded by DOIP_TCP_RECV_TIMEOUT_MS and the read-attempt cap
 * (DOIP_MAX_FRAME_READ_ATTEMPTS, EDS#193). [EDS#399] Every wake checks in
 * with the optional supervision callback.
 *
 * [EDS#218] Two additional bounds:
 *   - [EDS#412] DOIP_MAX_CONNECTION_LIFETIME_MS forces a disconnect once
 *     a connection has been open that long, idle or busy.
 *   - DOIP_RAPID_RECONNECT_THRESHOLD / DOIP_RECONNECT_BACKOFF_REJECTS
 *     reject new connections outright for a while after a burst of
 *     connections that never dispatched a single frame, mitigating
 *     connect/disconnect cycling.
 *
 * [EDS#409] While connected, at every idle poll and after every frame, a
 * tester waiting in the backlog starts an alive check (see the helpers
 * above). The check's wait is part of the per-connection wait below, so
 * every bound there and the EDS#399 check-ins apply to it unchanged; its
 * time is not counted as idle polls.
 * ------------------------------------------------------------------------ */

uds_status_t eds_doip_server_run(doip_server_state_t *s,
                                  uds_server_ctx_t    *uds_ctx,
                                  uint16_t             port)
{
    if (s == NULL || uds_ctx == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (s_ops == NULL) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

#if EDS_BUILD_IS_PRODUCTION
    /* [EDS#358] This server's dispatch call and a DoIP-only build's UDS
     * tick task (EDS#191) both touch uds_server_ctx_t with no
     * synchronization unless the integrator registers the lock callbacks
     * below (EDS#353) -- registration that defaults to absent and left a
     * real instance of this exact race shipping unprotected for about a
     * month before anyone noticed. Every build that reaches this function
     * in production needs that tick task for S3/lockout timing to work at
     * all (EDS#191), so "DoIP is about to run in production" and "the
     * race is live" are the same condition here -- refuse to boot
     * unprotected rather than silently do so, the same silent-skip ->
     * loud-failure correction already applied to the CRIT-4 key gate
     * (#84) and the TRNG entropy fallback (#85). Development/CI builds
     * keep today's permissive behaviour (EDS_BUILD_IS_PRODUCTION is 0
     * under UNIT_TEST and under the Kconfig/CMake dev-mode default) so a
     * harness or CAN-only build with no tick task is never forced to
     * register a lock it does not need.
     *
     * [EDS#197] The executor (eds_doip_set_executor()) removes the race:
     * accepted in place of the locks, which stay accepted for the one
     * deprecation release (decision ⬥D). */
    if ((s_exec == NULL) &&
        ((s_doip_lock_cb == NULL) || (s_doip_unlock_cb == NULL))) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }
#endif

    void *server_ctx = NULL;
    int rc = s_ops->tcp_listen(port, &server_ctx);
    if (rc != 0) {
        return UDS_STATUS_ERR_PLATFORM;
    }

    /* [EDS#392] Discovery socket, when the platform has UDP and discovery
     * is enabled. Failing to open it leaves the server TCP-only. Bindings
     * start this thread once the interface is up, so this is where the
     * first announcement burst is requested. */
    s->udp_ctx = NULL;
    if ((s_ops->udp_open != NULL) && s_discovery.enabled) {
        void *udp_ctx = NULL;
        if (s_ops->udp_open(port, &udp_ctx) == 0) {
            s->udp_ctx = udp_ctx;
            s->udp_rate_window_ms = s_ops->uptime_ms();
            if (s_discovery.announce) {
                s_announce_requested = true;
            }
        } else {
            s->udp_open_failed++;
        }
    }

    /* [EDS#218] Rapid-reconnect tracking across connections — see
     * DOIP_RAPID_RECONNECT_THRESHOLD / DOIP_RECONNECT_BACKOFF_REJECTS in
     * doip_server.h (a bounded count used in place of a cooldown timer). */
    uint32_t rapid_reconnects          = 0U;
    uint32_t backoff_rejects_remaining = 0U;

    /* [EDS#409] A tester waiting for an alive check's outcome. */
    doip_waiting_t waiting;
    (void)memset(&waiting, 0, sizeof(waiting));

    /* Accept → receive → handle → repeat */
    for (;;) {
        void *conn_ctx = NULL;
        bool  adopted  = false;

        if (waiting.conn != NULL) {
            /* [EDS#409] The previous tester did not answer its alive check
             * (or its connection ended during it): the waiting tester takes
             * the slot. Its routing activation request was read already. */
            conn_ctx     = waiting.conn;
            waiting.conn = NULL;
            adopted      = true;
        } else {
            /* [EDS#392] With discovery on, wait on both sockets first; a poll
             * that passes with no connection is an accept timeout. */
            if ((s->udp_ctx != NULL) &&
                !doip_wait_tcp(s, uds_ctx, server_ctx, DOIP_ACCEPT_POLL_TIMEOUT_MS)) {
                continue;
            }
            rc = s_ops->tcp_accept(server_ctx, &conn_ctx, DOIP_ACCEPT_POLL_TIMEOUT_MS);
            /* [EDS#399] Every accept wake checks in, client or not: an idle
             * server must never look hung to a supervisor. */
            doip_checkin();
            if (rc != 0) {
                /* Timeout or transient error — keep listening */
                continue;
            }

            if (backoff_rejects_remaining > 0U) {
                /* [EDS#218] Reject outright: this connection follows a burst
                 * of connections that never completed any real work (see
                 * DOIP_RAPID_RECONNECT_THRESHOLD below), so it is treated as
                 * part of a connect/disconnect-cycling pattern rather than
                 * given a full serial slot. */
                s_ops->tcp_close(conn_ctx);
                backoff_rejects_remaining--;
                s->connections_rate_rejected++;
                continue;
            }
        }

        /* New connection: reset routing state */
        s->routing_active  = false;
        s->close_requested = false;
        s->tester_address  = 0U;
        s->conn_ctx        = conn_ctx;

        /* [EDS#218] Whether this connection dispatched any frame — tells
         * the rapid-reconnect tracking below whether it did real work. */
        bool conn_did_work = false;

        /* [EDS#412] Connection age, for DOIP_MAX_CONNECTION_LIFETIME_MS. */
        eds_elapsed_t conn_age;
        eds_elapsed_init(&conn_age, s_ops->uptime_ms());

#if EDS_ROE_ENABLED
        /* [EDS#828] Idle ms on this connection in the waits before this one:
         * with event slices, the bounds are counted in elapsed ms. */
        uint32_t conn_idle_ms = 0U;
#else
        /* [EDS#400] Idle polls on this connection so far, in total — see
         * DOIP_INITIAL_INACTIVITY_POLLS / DOIP_MAX_CONNECTION_IDLE_POLLS. */
        uint32_t conn_idle_polls = 0U;
#endif

        /* [EDS#409] An alive check of this connection is running. */
        bool          alive_check = false;
        eds_elapsed_t alive_age;
        eds_elapsed_init(&alive_age, 0U);

        if (adopted) {
            /* [EDS#409] Answer the routing activation request it sent while
             * it waited: 0x10, on its own connection. */
            s->testers_replaced++;
            (void)doip_handle_frame(s, uds_ctx, DOIP_PT_ROUTING_ACT_REQ,
                                    waiting.ra, waiting.ra_len);
            doip_checkin();
            conn_did_work = true;
        }

        /* Per-connection receive loop */
        for (;;) {
            /* --- Wait for the next frame [EDS#400] ---
             * Silence between frames is the tester's to choose (ISO 13400-2
             * T_TCP_General_Inactivity), not a stall: wait in
             * DOIP_IDLE_POLL_MS polls and close only once an inactivity
             * bound is spent. Only DOIP_TCP_RECV_TIMEOUT is silence; any
             * other non-positive return is a closed or dead socket. */
            uint8_t hdr_buf[DOIP_HEADER_LEN];
#if EDS_ROE_ENABLED
            /* [EDS#828] This wait's idle time, in ms, as of its last quiet
             * poll (an alive check's wait is not counted, as before). */
            eds_elapsed_t idle_age;
            uint32_t      idle_ms = 0U;
            eds_elapsed_init(&idle_age, s_ops->uptime_ms());
#else
            uint32_t idle_polls = 0U;
#endif
            int first = 0;

#if EDS_ROE_ENABLED
            /* [EDS#857] The last frame is handled and no byte of the next
             * one is read yet: an event can go out here too. A tester that
             * sends its next request within DOIP_EVENT_POLL_MS of every
             * answer never leaves a slice quiet, and the event would wait
             * for one until EDS_EXEC_EVENT_TTL_MS dropped it. */
            doip_exec_send_event(s);
#endif
            for (;;) {
                uint32_t wait_ms = (uint32_t)DOIP_IDLE_POLL_MS;

#if EDS_ROE_ENABLED
                if (doip_event_started()) {
                    wait_ms = (uint32_t)DOIP_EVENT_POLL_MS;   /* [EDS#828] */
                }
#endif
                if (alive_check) {
                    /* [EDS#409] The current tester has until
                     * DOIP_ALIVE_CHECK_TIMEOUT_MS to send anything. */
                    uint32_t spent = eds_elapsed_since(&alive_age, s_ops->uptime_ms());
                    if (spent >= (uint32_t)DOIP_ALIVE_CHECK_TIMEOUT_MS) {
                        goto connection_closed;   /* the waiting tester takes over */
                    }
#if EDS_ROE_ENABLED
                    if (((uint32_t)DOIP_ALIVE_CHECK_TIMEOUT_MS - spent) < wait_ms) {
                        wait_ms = (uint32_t)DOIP_ALIVE_CHECK_TIMEOUT_MS - spent;
                    }
#else
                    wait_ms = (uint32_t)DOIP_ALIVE_CHECK_TIMEOUT_MS - spent;
#endif
                }

                /* [EDS#392] With discovery on, a poll that passes on the
                 * clock with nothing on TCP is one idle poll, as if
                 * tcp_recv() had timed out (doip_wait_tcp() checked in). */
                if ((s->udp_ctx != NULL) &&
                    !doip_wait_tcp(s, uds_ctx, s->conn_ctx, wait_ms)) {
                    first = DOIP_TCP_RECV_TIMEOUT;
                } else {
                    first = s_ops->tcp_recv(s->conn_ctx, hdr_buf,
                                            (size_t)DOIP_HEADER_LEN,
                                            wait_ms);
                    doip_checkin();
                }
                if (first != DOIP_TCP_RECV_TIMEOUT) {
                    break;
                }
#if EDS_ROE_ENABLED
                doip_exec_send_event(s);   /* [EDS#828] nothing is being received */
#endif
                if (alive_check) {
                    continue;   /* the check's wait is not idleness */
                }
#if EDS_ROE_ENABLED
                /* [EDS#828] The same bounds as the poll counts below, in ms:
                 * a 10 ms slice is not a 1000 ms poll. */
                idle_ms = eds_elapsed_since(&idle_age, s_ops->uptime_ms());
                if (!s->routing_active &&
                    ((conn_idle_ms + idle_ms) >=
                     ((uint32_t)DOIP_INITIAL_INACTIVITY_POLLS * (uint32_t)DOIP_IDLE_POLL_MS))) {
                    goto connection_closed;
                }
                if (idle_ms >= ((uint32_t)DOIP_GENERAL_INACTIVITY_POLLS * (uint32_t)DOIP_IDLE_POLL_MS)) {
                    goto connection_closed;
                }
                if ((conn_idle_ms + idle_ms) >=
                    ((uint32_t)DOIP_MAX_CONNECTION_IDLE_POLLS * (uint32_t)DOIP_IDLE_POLL_MS)) {
                    goto connection_closed;
                }
#else
                idle_polls++;
                conn_idle_polls++;
                if (!s->routing_active &&
                    (conn_idle_polls >= (uint32_t)DOIP_INITIAL_INACTIVITY_POLLS)) {
                    goto connection_closed;
                }
                if (idle_polls >= (uint32_t)DOIP_GENERAL_INACTIVITY_POLLS) {
                    goto connection_closed;
                }
                if (conn_idle_polls >= (uint32_t)DOIP_MAX_CONNECTION_IDLE_POLLS) {
                    goto connection_closed;
                }
#endif
                if (doip_lifetime_spent(s, &conn_age)) {
                    goto connection_closed;
                }
                /* [EDS#409] Anyone waiting in the backlog? */
                if (doip_take_waiting(s, server_ctx, &waiting, &rapid_reconnects,
                                      &backoff_rejects_remaining)) {
                    if (!doip_start_alive_check(s, &alive_age)) {
                        goto connection_closed;
                    }
                    alive_check = true;
                }
            }
#if EDS_ROE_ENABLED
            conn_idle_ms += idle_ms;
#endif
            if (first <= 0) {
                goto connection_closed;
            }
            if (alive_check) {
                /* [EDS#409] Any frame proves the current tester alive; it is
                 * served below like any other. */
                doip_refuse_waiting(s, &waiting, &rapid_reconnects,
                                    &backoff_rejects_remaining);
                alive_check = false;
            }

            /* --- Read rest of header --- */
            uint32_t hdr_received = (uint32_t)first;
            uint32_t hdr_read_attempts = 1U;

            while (hdr_received < (uint32_t)DOIP_HEADER_LEN) {
                /* [EDS#193] Bound total partial reads, not just each read's
                 * own silence timeout. Without this, a client trickling 1
                 * byte per DOIP_TCP_RECV_TIMEOUT_MS window keeps making
                 * "progress" forever and never triggers the per-read
                 * timeout — the single connection slot never frees up for
                 * the next tester. This file cannot call an RTOS clock
                 * directly (platform interaction is ops-only, see file
                 * header), so a read-attempt bound is used in place of a
                 * true wall-clock deadline — DOIP_MAX_FRAME_READ_ATTEMPTS
                 * generously covers any legitimate fragmentation pattern
                 * while still bounding the worst case. */
                if (hdr_read_attempts >= (uint32_t)DOIP_MAX_FRAME_READ_ATTEMPTS) {
                    goto connection_closed;
                }
                hdr_read_attempts++;

                int bytes = s_ops->tcp_recv(s->conn_ctx,
                                            &hdr_buf[hdr_received],
                                            (size_t)((uint32_t)DOIP_HEADER_LEN - hdr_received),
                                            DOIP_TCP_RECV_TIMEOUT_MS);
                doip_checkin();
                if (bytes <= 0) {
                    goto connection_closed;
                }
                hdr_received += (uint32_t)bytes;
            }

            uint16_t payload_type = 0U;
            uint32_t payload_len  = 0U;
            uds_status_t parse_rc = doip_parse_header(hdr_buf, &payload_type, &payload_len);
            if (parse_rc != UDS_STATUS_OK) {
                /* [EDS#571] Incorrect pattern: generic header NACK 0x00,
                 * then close (ISO 13400-2). */
                doip_send_generic_nack(s, DOIP_HDR_NACK_INCORRECT_PATTERN);
                goto connection_closed;
            }

            /* [EDS#571] Generic header checks before reading the payload. A
             * message too large to hold is NACKed and the connection closed:
             * ISO 13400-2 says discard it, but discarding means reading up to
             * a peer-chosen 4 GiB, so the slot is released instead, as before
             * (when this sent a diagnostic NACK 0x05). */
            bool tcp_type_known = doip_tcp_type_known(payload_type);
            if (payload_len > (uint32_t)(DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN)) {
                doip_send_generic_nack(s, tcp_type_known ? DOIP_HDR_NACK_MSG_TOO_LARGE
                                                         : DOIP_HDR_NACK_UNKNOWN_TYPE);
                goto connection_closed;
            }
            if (tcp_type_known && !doip_tcp_length_valid(payload_type, payload_len)) {
                doip_send_generic_nack(s, DOIP_HDR_NACK_INVALID_LENGTH);
                goto connection_closed;
            }

            /* --- Read payload --- */
            if (payload_len > 0U) {
                uint32_t received = 0U;
                uint32_t payload_read_attempts = 0U;

                while (received < payload_len) {
                    /* [EDS#193] Same read-attempt bound as the header loop
                     * above — a large payload legitimately takes more reads
                     * than a header does, so this is tracked separately
                     * rather than sharing the header loop's budget. */
                    if (payload_read_attempts >= (uint32_t)DOIP_MAX_FRAME_READ_ATTEMPTS) {
                        goto connection_closed;
                    }
                    payload_read_attempts++;

                    int bytes = s_ops->tcp_recv(s->conn_ctx,
                                                &s->rx_buf[received],
                                                (size_t)(payload_len - received),
                                                DOIP_TCP_RECV_TIMEOUT_MS);
                    doip_checkin();
                    if (bytes <= 0) {
                        goto connection_closed;
                    }
                    received += (uint32_t)bytes;
                }
            }

            /* [EDS#571] Unknown payload type: NACK 0x01 and discard the
             * message (payload already read), keeping the connection. */
            if (!tcp_type_known) {
                doip_send_generic_nack(s, DOIP_HDR_NACK_UNKNOWN_TYPE);
                if (doip_lifetime_spent(s, &conn_age)) {
                    goto connection_closed;
                }
                continue;
            }

            /* --- Dispatch --- */
#if defined(DIAG_WCET_MEASURE)
            static wcet_stats_t s_doip_forward_wcet = WCET_STATS_INIT;
            static wcet_stats_t s_doip_post_wcet    = WCET_STATS_INIT;
            uint64_t wcet_t0 = wcet_now();

            s_wcet_fwd_t0    = wcet_t0;
            s_wcet_path_done = false;
#endif
            uds_status_t dispatch_status = doip_handle_frame(
                s, uds_ctx, payload_type,
                (payload_len > 0U) ? s->rx_buf : NULL,
                payload_len);
            doip_checkin(); /* [EDS#399] */
#if defined(DIAG_WCET_MEASURE)
            {
                uint64_t wcet_t3 = wcet_now();

                if (s_wcet_path_done) {
                    wcet_sample_deferred(&s_doip_post_wcet, "doip_post",
                                         wcet_t3 - s_wcet_path_end, 50U);
                }
                wcet_sample(&s_doip_forward_wcet, "doip_forward", wcet_t3 - wcet_t0, 50U);
            }
            wcet_flush();   /* exec_*, doip_pre, doip_post: queued */
#endif
            if (s->close_requested) {
                /* [EDS#726] [EDS#770] The response is sent; ISO 13400-2
                 * says close the socket (RA codes 0x00 to 0x03 and 0x06,
                 * diagnostic NACK 0x02). */
                s->close_requested = false;
                goto connection_closed;
            }
            if (dispatch_status != UDS_STATUS_OK) {
                /* [Issue #105 follow-up] doip_handle_frame() reports non-OK
                 * here only when a response send inside it failed (s and
                 * uds_ctx are already validated non-NULL above, so the
                 * NULL-guard paths cannot fire from this call site) —
                 * doip_send_all() gave up on a stalled peer, or a partial
                 * send left the byte stream desynced. Either way the
                 * connection is no longer trustworthy: close it via the
                 * same cleanup path used for recv failures and malformed
                 * headers, rather than keep reading frames on it. */
                goto connection_closed;
            }

            /* [EDS#412] Enforce the connection lifetime after every frame
             * too: a client that is never idle never reaches the check in
             * the idle loop above. */
            conn_did_work = true;
            if (doip_lifetime_spent(s, &conn_age)) {
                goto connection_closed;
            }

            /* [EDS#409] A busy tester never reaches an idle poll: look for a
             * waiting one after every frame too. */
            if (!alive_check &&
                doip_take_waiting(s, server_ctx, &waiting, &rapid_reconnects,
                                  &backoff_rejects_remaining)) {
                if (!doip_start_alive_check(s, &alive_age)) {
                    goto connection_closed;
                }
                alive_check = true;
            }
        }

connection_closed:
        s_ops->tcp_close(conn_ctx);
        s->conn_ctx       = NULL;
        s->routing_active = false;
        s->tester_address = 0U;

        /* [EDS#218] Rapid-reconnect tracking: a connection that never
         * dispatched a single frame (malformed header, no routing
         * activation, immediate disconnect, ...) counts toward the
         * connect/disconnect-cycling threshold; any connection that did
         * real work resets it. See DOIP_RAPID_RECONNECT_THRESHOLD /
         * DOIP_RECONNECT_BACKOFF_REJECTS in doip_server.h. */
        if (conn_did_work) {
            rapid_reconnects = 0U;
        } else {
            doip_note_idle_connection(&rapid_reconnects, &backoff_rejects_remaining);
        }

        /* [EDS#191] End the UDS session on every disconnect: only DoIP-layer
         * routing state was reset above. Without this, a new TCP connection
         * (a different tester, or the same one reconnecting) inherits the
         * previous connection's session and SecurityAccess unlock until S3
         * times it out. uds_server_end_session() is the same return to
         * DEFAULT as S3 and 10 01: security re-locked, CommunicationControl
         * and ControlDTCSetting restored, pending job and transfer aborted.
         *
         * [EDS#197] Only if DoIP owns the session: a CAN tester's extended
         * or programming session (a running download, say) survives a DoIP
         * tester dropping.
         *
         * [EDS#635] Where the server is owned, like every other UDS call
         * in this file. [EDS#197] On the executor, first tell it this
         * producer is gone: a job it started is aborted and a frame routed
         * to it is dropped, so nothing is left waiting on this connection. */
        if (s_exec != NULL) {
            uds_exec_disconnect(s_exec, DOIP_SRC);
        }
        (void)doip_on_server(uds_ctx, doip_srv_end_session, NULL);
        /* [EDS#409] A tester waiting on this connection's alive check is
         * adopted at the top of the loop, after this reset. */
    }

    /* Unreachable in normal operation */
    if (s->udp_ctx != NULL) {
        s_ops->udp_close(s->udp_ctx);
        s->udp_ctx = NULL;
    }
    s_ops->tcp_server_close(server_ctx);
    return UDS_STATUS_OK;
}

/* ---------------------------------------------------------------------------
 * Internal: send helpers — all build in s->tx_buf to avoid stack allocation
 * ------------------------------------------------------------------------ */

/* Maximum CONSECUTIVE no-progress tcp_send() calls (return == 0) that
 * doip_send_all() will tolerate before giving up. [SEC-DOIP-SEND-01] A
 * negative return (error, or the binding's send timeout) is not retried
 * at all — see doip_send_all().
 *
 * Deliberately NOT a cap on the total number of calls: a call that sends
 * at least one byte, however few, resets this counter to zero and does not
 * count against it. A merely SLOW connection — real Ethernet under
 * congestion, legitimately delivering well under the requested length per
 * call but always delivering *something* — is bounded only by the frame
 * length itself (every successful call advances by >=1 byte, so the loop
 * always terminates for a healthy link, however long it takes) and can
 * never be killed here. Only a connection that is genuinely stalled —
 * DOIP_SEND_ALL_MAX_STALLS calls in a row that accept zero bytes — hits
 * this cap, so a wedged/broken peer still cannot spin the UDS task
 * forever; an erroring call ends the send at once. (An earlier version of this fix counted every call,
 * progress or not, against one flat cap — that could drop a perfectly
 * good response under exactly the "real Ethernet under congestion"
 * scenario issue #105 was filed for; see the PR discussion.) */
#define DOIP_SEND_ALL_MAX_STALLS (128U)

/* Retry tcp_send() until len bytes of buf are on the wire, or a hard error /
 * stalled peer is detected.
 *
 * POSIX send() (and the LwIP/FreeRTOS backends behind
 * eds_doip_platform_ops_t) may legally transmit fewer bytes than requested
 * on a single call — this is not a socket error. Treating any positive
 * return as "fully sent" silently drops the remainder, producing a
 * truncated DoIP frame on the wire: the DoIP header advertises a payload
 * length the peer never fully receives. This will not reproduce on
 * loopback/native_sim, where the socket buffer virtually always accepts the
 * whole write in one call — it surfaces on real Ethernet under congestion,
 * with large diagnostic responses, or against a stricter TCP stack.
 *
 * This loop assumes tcp_send() has BLOCKING-socket semantics (each call
 * either transmits >0 bytes, blocks, or fails — it does not busy-return 0
 * to mean "would block"); every current backend (Zephyr/LwIP, FreeRTOS/
 * LwIP) is blocking. A non-blocking backend that returns 0 for "try again
 * later" would busy-spin this loop against DOIP_SEND_ALL_MAX_STALLS instead
 * of yielding — not addressed here, since no such backend exists today.
 *
 * Bounded by DOIP_SEND_ALL_MAX_STALLS consecutive no-progress calls — see
 * that macro's doc comment for why total call count is not the bound. */
static uds_status_t doip_send_all(doip_server_state_t *s, const uint8_t *buf, size_t len)
{
    size_t   sent   = 0U;
    uint32_t stalls = 0U;

    while (sent < len) {
        int n = s_ops->tcp_send(s->conn_ctx, &buf[sent], len - sent);
        if (n > 0) {
            sent  += (size_t)n;
            stalls = 0U;
            continue;
        }
        if (n < 0) {
            /* [SEC-DOIP-SEND-01] An error is final: a dead socket, or the
             * binding's DOIP_TCP_SEND_TIMEOUT_MS expiring against a peer
             * that stopped reading. Retrying would block again each time. */
            return UDS_STATUS_ERR_PLATFORM;
        }

        /* No bytes accepted this call — retry, bounded. */
        stalls++;
        if (stalls >= DOIP_SEND_ALL_MAX_STALLS) {
            return UDS_STATUS_ERR_PLATFORM;
        }
    }
    return UDS_STATUS_OK;
}

static uds_status_t doip_send_frame(doip_server_state_t *s,
                                     uint16_t payload_type,
                                     const uint8_t *payload,
                                     uint32_t payload_len)
{
    /* Caller guarantees s and s_ops are non-NULL */
    if ((size_t)(DOIP_HEADER_LEN + payload_len) > sizeof(s->tx_buf)) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }
    (void)doip_encode_header(s->tx_buf, payload_type, payload_len);
    if (payload != NULL && payload_len > 0U) {
        (void)memcpy(&s->tx_buf[DOIP_HEADER_LEN], payload, (size_t)payload_len);
    }
    uds_status_t rc = doip_send_all(s, s->tx_buf,
                                     (size_t)(DOIP_HEADER_LEN + payload_len));
    if (rc == UDS_STATUS_OK) {
        s->frames_sent++;
    }
    return rc;
}

static uds_status_t doip_send_routing_activation_response(doip_server_state_t *s,
                                                            uint8_t resp_code)
{
    /* Payload (9 bytes): tester_addr(2) + entity_addr(2) + resp_code(1) + reserved(4) */
    uint8_t payload[DOIP_RA_RESP_PAYLOAD_LEN];
    payload[0] = (uint8_t)((s->tester_address   >> 8U) & 0xFFU);
    payload[1] = (uint8_t)(s->tester_address   & 0xFFU);
    payload[2] = (uint8_t)((s->logical_address >> 8U) & 0xFFU);
    payload[3] = (uint8_t)(s->logical_address & 0xFFU);
    payload[4] = resp_code;
    payload[5] = 0x00U;
    payload[6] = 0x00U;
    payload[7] = 0x00U;
    payload[8] = 0x00U;
    return doip_send_frame(s, DOIP_PT_ROUTING_ACT_RESP, payload,
                           (uint32_t)DOIP_RA_RESP_PAYLOAD_LEN);
}

static uds_status_t doip_send_diagnostic_positive_ack(doip_server_state_t *s,
                                                        uint16_t req_src,
                                                        uint16_t req_tgt)
{
    /*
     * [EDS#369] Payload (5 bytes): SA(2) + TA(2) + ack_code(1=0x00).
     *
     * ISO 13400-2:2019 §7.8 / Table 35: a DiagnosticMessage Positive
     * Acknowledgement is itself a sent message, and like every message in
     * the DiagnosticMessage family its own SA/TA are sender/receiver of
     * THAT frame -- not a copy of the triggering request's fields. This
     * ack is sent by the ECU, to the tester that sent the request, so
     * SA = this ECU's own logical address and TA = the tester's -- the
     * swap of (req_src, req_tgt), which were the REQUEST's SA (tester) and
     * TA (ECU). Getting this backwards (emitting SA=tester, TA=ECU, as a
     * literal echo of the request) means the ack claims to be FROM the
     * tester, not from the ECU that actually answered -- wrong on every
     * single diagnostic exchange, found via EDS#361's independent DoIP
     * conformance vectors (ported from jacobschaer/python-doipclient,
     * whose own production code implements the correct swap).
     */
    uint16_t sa = req_tgt; /* the request's TA (this ECU) becomes the ack's SA */
    uint16_t ta = req_src; /* the request's SA (the tester) becomes the ack's TA */
    uint8_t payload[DOIP_DIAG_ACK_PAYLOAD_LEN];
    payload[0] = (uint8_t)((sa >> 8U) & 0xFFU);
    payload[1] = (uint8_t)(sa & 0xFFU);
    payload[2] = (uint8_t)((ta >> 8U) & 0xFFU);
    payload[3] = (uint8_t)(ta & 0xFFU);
    payload[4] = 0x00U; /* ACK code */
    return doip_send_frame(s, DOIP_PT_DIAG_POSITIVE_ACK, payload,
                           (uint32_t)DOIP_DIAG_ACK_PAYLOAD_LEN);
}

static uds_status_t doip_send_diagnostic_negative_ack(doip_server_state_t *s,
                                                        uint8_t nack_code)
{
    /*
     * [EDS#369] Payload (5 bytes): SA(2) + TA(2) + nack_code(1).
     * Same ISO 13400-2 §7.8 sender/receiver rule as the positive ack above:
     * this NACK is sent by the ECU, so SA = this ECU's own logical address
     * (s->logical_address) and TA = the tester's (s->tester_address) --
     * the reverse of the order previously used here. s->tester_address may
     * be unset (0) if routing was never activated, which is itself the
     * reason this specific NACK (DOIP_NACK_INVALID_SRC) is being sent;
     * no stronger guarantee is available at that point.
     */
    uint8_t payload[DOIP_DIAG_NACK_PAYLOAD_LEN];
    payload[0] = (uint8_t)((s->logical_address >> 8U) & 0xFFU);
    payload[1] = (uint8_t)(s->logical_address & 0xFFU);
    payload[2] = (uint8_t)((s->tester_address   >> 8U) & 0xFFU);
    payload[3] = (uint8_t)(s->tester_address   & 0xFFU);
    payload[4] = nack_code;
    return doip_send_frame(s, DOIP_PT_DIAG_NEGATIVE_ACK, payload,
                           (uint32_t)DOIP_DIAG_NACK_PAYLOAD_LEN);
}

static uds_status_t doip_send_alive_check_response(doip_server_state_t *s)
{
    /* [EDS#368] Payload (2 bytes): s->tester_address, big-endian -- see
     * DOIP_ALIVE_CHECK_RESP_PAYLOAD_LEN's doc comment for the ISO
     * 13400-2 citation. Sent unconditionally, including before routing
     * activation (Alive Check is explicitly required to work in that
     * state -- see eds_doip_server_run()'s dispatch and
     * test_doip_alive_check_no_routing_activation_needed). Before
     * activation s->tester_address is still its zero-initialised value,
     * so this sends 0x0000 -- the standard's own Table 28 field
     * description presumes a tester "currently active on this
     * TCP_DATA socket", which does not exist yet pre-activation, and
     * does not define a value for that case; 0x0000 matches what some
     * real DoIP stacks send in the same situation, flagged in EDS#368
     * rather than asserted as the one correct answer. */
    uint8_t payload[DOIP_ALIVE_CHECK_RESP_PAYLOAD_LEN];
    payload[0] = (uint8_t)((s->tester_address >> 8U) & 0xFFU);
    payload[1] = (uint8_t)(s->tester_address & 0xFFU);
    return doip_send_frame(s, DOIP_PT_ALIVE_CHECK_RESP, payload,
                           (uint32_t)DOIP_ALIVE_CHECK_RESP_PAYLOAD_LEN);
}
