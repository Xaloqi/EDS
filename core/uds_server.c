// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_server.c
 *
 * PURPOSE: UDS server — request dispatcher and response coordinator.
 *
 * PHASE-2 FIXES APPLIED:
 *   [P2-SRV-01] Session access rights validated before dispatch.
 *   [P2-SRV-02] Security access rights validated before dispatch.
 *   [P2-SRV-03] suppressPosRspMsgIndicationBit checked at dispatch level.
 *   [P2-SRV-04] Full uds_status_t → NRC mapping table.
 *   [P2-SRV-05] S3server timer reset on every request from the session's source,
 *               an unsupported service included [EDS#790].
 *
 * SAFETY  : Safety-relevant. ASIL-B candidate per ISO 26262-6.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "uds_server.h"
#include "uds_comm_control.h"
#include "uds_io_control.h"   /* [EDS#654] */
#include "services.h"   /* uds_service_0x34_abort_transfer() [EDS#442] */
#include "uds_types.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_access_table.h"
#include "uds_core_dids.h"   /* [EDS#757] UDS_CORE_DID_ACTIVE_SESSION */
#include "uds_safety.h"
#if EDS_AUTH_ENABLED
#include "eds_auth.h"       /* [EDS#52 A3] */
#endif
#if EDS_ROE_ENABLED
#include "uds_roe.h"        /* [EDS#828] */
#endif
#include "dtc_mirror.h"   /* dtc_mirror_tick_1ms() [EDS#632] */
#include "eds_race_point.h"

#include <stddef.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * Internal helper prototypes
 * -------------------------------------------------------------------------- */

static const uds_service_entry_t *srv_find_handler(
    const uds_server_ctx_t *ctx,
    uint8_t                 service_id);

static uds_status_t srv_validate_request(const uds_msg_buf_t *req);

/**
 * [P2-SRV-04] Map uds_status_t internal error code to ISO 14229-1 NRC byte.
 */
static uds_nrc_t srv_status_to_nrc(uds_status_t status);

/* Dispatch one request; the addressing-independent part of
 * uds_server_process_request_ex(). */
static uds_status_t srv_process(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp);

/* [EDS#444] True for a negative response that ISO 14229-1:2026 §7.7.1 says
 * shall not be sent to a functionally addressed request. */
static bool srv_is_functional_suppressed_nrc(const uds_msg_buf_t *resp);

/**
 * [P2-SRV-01/02] Validate session and security constraints for the service.
 *
 * Returns UDS_STATUS_OK if the current session and security context allow
 * the service to be executed. Returns an error status (which maps to a
 * specific NRC) if access is denied.
 */
static uds_status_t srv_check_access_rights(
    uds_server_ctx_t         *ctx,
    const uds_service_entry_t *entry,
    const uds_msg_buf_t       *req);

/* [EDS#282] Response-pending helpers. */
static uds_status_t srv_reject_while_pending(uds_server_ctx_t    *ctx,
                                             const uds_msg_buf_t *req,
                                             uds_msg_buf_t       *resp);
static uint32_t srv_p2_star_ms(const uds_server_ctx_t *ctx);
static bool srv_keepalive_due(const uds_server_ctx_t *ctx);
static void srv_clock_add(uint32_t *clock_ms, uint32_t add_ms);
static void srv_pending_owe_nrc(uds_server_ctx_t *ctx, uds_nrc_t nrc, bool is_final);
static void srv_pending_run_step(uds_server_ctx_t *ctx);

/* [EDS#197] Session ownership helpers. */
static bool srv_session_is_default(const uds_server_ctx_t *ctx);
static bool srv_session_held_by_other(uds_server_ctx_t *ctx);
static bool srv_is_session_poll(const uds_server_ctx_t *ctx, const uds_msg_buf_t *req);
static uds_status_t srv_build_session_poll_response(const uds_server_ctx_t *ctx,
                                                    uds_msg_buf_t *resp);
static void srv_end_session_resets(uds_server_ctx_t *ctx, bool abort_job);
static uds_nrc_t srv_auth_required_nrc(const uds_server_ctx_t *ctx,
                                       uint8_t service_id, uds_nrc_t nrc);
#if EDS_AUTH_ENABLED
static uds_nrc_t srv_auth_nrc(uds_status_t status);
#endif

/* --------------------------------------------------------------------------
 * Sub-function suppress-bit mask (ISO 14229-1:2026 §7.7.3, Tables 3–4)
 * -------------------------------------------------------------------------- */

/** Bit 7 of the sub-function byte: set → suppress positive response. */
#define UDS_SUB_FUNCTION_SUPPRESS_BIT  (0x80U)

/** Mask to extract the actual sub-function value (bits 6..0). */
#define UDS_SUB_FUNCTION_VALUE_MASK    (0x7FU)

/* --------------------------------------------------------------------------
 * Public API implementations
 * -------------------------------------------------------------------------- */

uds_status_t uds_server_init(
    uds_server_ctx_t       *ctx,
    const uds_server_cfg_t *cfg)
{
    if ((ctx == NULL) || (cfg == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (ctx->initialized) {
        return UDS_STATUS_ERR_ALREADY_INITIALIZED;
    }

    if ((cfg->session_ctx == NULL) || (cfg->security_ctx == NULL)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    if ((cfg->service_table == NULL) && (cfg->service_table_count > (uint8_t)0U)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    if (cfg->service_table_count > (uint8_t)UDS_SERVER_MAX_HANDLERS) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    (void)memcpy(&ctx->cfg, cfg, sizeof(uds_server_cfg_t));
    (void)memset(&ctx->tx_buf, 0, sizeof(uds_msg_buf_t));
    (void)memset(&ctx->rx_buf, 0, sizeof(uds_msg_buf_t));

    (void)memset(&ctx->pending, 0, sizeof(uds_pending_slot_t));

    ctx->request_count           = 0U;
    ctx->negative_response_count = 0U;
    ctx->rx_addressing           = UDS_ADDRESSING_PHYSICAL;
    ctx->rx_src                  = (uint8_t)UDS_SERVER_SRC_DEFAULT;
    ctx->session_owner           = (uint8_t)UDS_SERVER_SRC_NONE;
    ctx->pending_src             = (uint8_t)UDS_SERVER_SRC_NONE;
    ctx->initialized             = true;
    uds_io_control_init();       /* [EDS#654] nothing is under I/O control at start */
#if EDS_ROE_ENABLED
    /* [EDS#828] No event logic at start (doNotStore only); STRTs run here. */
    uds_roe_init();
    uds_roe_bind_server(ctx);
#endif

    return UDS_STATUS_OK;
}

uds_status_t uds_server_process_request(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    return uds_server_process_request_ex(ctx, req, resp, UDS_ADDRESSING_PHYSICAL);
}

uds_status_t uds_server_process_request_ex(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uds_addressing_t     addressing)
{
    return uds_server_process_request_src(ctx, req, resp, addressing,
                                          (uint8_t)UDS_SERVER_SRC_DEFAULT);
}

uds_status_t uds_server_process_request_src(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uds_addressing_t     addressing,
    uint8_t              src)
{
    uds_status_t status;

    if (src == (uint8_t)UDS_SERVER_SRC_NONE) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if (ctx != NULL) {
        ctx->rx_addressing = addressing;  /* [EDS#282] read by uds_server_defer() */
        ctx->rx_src        = src;         /* [EDS#197] read by the ownership rule */
    }
#if EDS_AUTH_ENABLED
    /* [EDS#52 A3] Every request from a source restarts its 0x29 inactivity
     * timer, and is checked with the level that source's role grants (⬥5).
     * The level applies to this request only. */
    if ((ctx != NULL) && ctx->initialized && (ctx->cfg.security_ctx != NULL)) {
        eds_auth_on_request(src);
        ctx->cfg.security_ctx->auth_level = eds_auth_level(src);
    }
#endif
    status = srv_process(ctx, req, resp);
#if EDS_AUTH_ENABLED
    if ((ctx != NULL) && (ctx->cfg.security_ctx != NULL)) {
        ctx->cfg.security_ctx->auth_level = (uint8_t)0U;
    }
#endif

    /* [EDS#444] ISO 14229-1:2026 §7.7.1, Table 4: with functional
     * addressing, NRC 0x11, 0x12, 0x31, 0x7E and 0x7F are never sent,
     * whatever the suppress bit. Other NRCs (0x13, 0x22, 0x78, ...) are. */
    if ((status == UDS_STATUS_OK) &&
        (addressing == UDS_ADDRESSING_FUNCTIONAL) &&
        srv_is_functional_suppressed_nrc(resp)) {
        resp->length = (uint16_t)0U;
    }

    return status;
}

static uds_status_t srv_process(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t                status;
    uint8_t                     service_id;
    const uds_service_entry_t  *entry;
    uds_nrc_t                   nrc;
    bool                        suppress;
    uint8_t                     raw_sub_fn;
    bool                        was_default;

    if ((ctx == NULL) || (req == NULL) || (resp == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (!ctx->initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    status = srv_validate_request(req);
    if (status != UDS_STATUS_OK) {
        return status;
    }

    /* [EDS#282] A step calling back into the server fails its job. */
    if (ctx->pending.in_step) {
        ctx->pending.reentered = true;
        return UDS_STATUS_ERR_BUSY;
    }

    ctx->request_count++;

    service_id = req->data[0];

    /* [EDS#197] Another source owns the session: no state change, no S3
     * restart. Physical: NRC 0x21; functional: no response. */
    if (srv_session_held_by_other(ctx)) {
        if (ctx->rx_addressing == UDS_ADDRESSING_FUNCTIONAL) {
            resp->length = (uint16_t)0U;
            return UDS_STATUS_OK;
        }
        /* [EDS#757] The one exception: a physical request that is exactly
         * `22 F1 86` is answered with the active session. It changes no
         * state and restarts no S3 (the restart is below this block). */
        if (srv_is_session_poll(ctx, req)) {
            return srv_build_session_poll_response(ctx, resp);
        }
        ctx->negative_response_count++;
        return uds_server_build_negative_response(
            service_id, UDS_NRC_BUSY_REPEAT_REQUEST, resp);
    }

    /* [EDS#282] One job at a time: nothing else runs while one is pending. */
    if (ctx->pending.active) {
        return srv_reject_while_pending(ctx, req, resp);
    }

    /* [P2-SRV-05] [EDS#790] Restart S3 for every request the owner (or, with
     * no owner, any source) sends, a service the server does not support
     * included (ISO 14229-2 Table 6). The non-owner branch above returned
     * before this point. */
    (void)uds_session_reset_s3_timer(ctx->cfg.session_ctx);

    /* Locate registered handler. */
    entry = srv_find_handler(ctx, service_id);
    if (entry == NULL) {
        ctx->negative_response_count++;
        nrc = UDS_NRC_SERVICE_NOT_SUPPORTED;
        return uds_server_build_negative_response(service_id, nrc, resp);
    }

    /* [P2-SRV-03] Extract suppressPosRspMsgIndicationBit before dispatch. */
    suppress = false;
    if (entry->suppress_pos_response_supported && (req->length >= (uint16_t)2U)) {
        raw_sub_fn = req->data[1];
        suppress   = ((raw_sub_fn & (uint8_t)UDS_SUB_FUNCTION_SUPPRESS_BIT) != (uint8_t)0U);
    }

    /* [P2-SRV-01/02] Validate session + security access rights.           */
    status = srv_check_access_rights(ctx, entry, req);
    if (status != UDS_STATUS_OK) {
        ctx->negative_response_count++;
        nrc = srv_auth_required_nrc(ctx, service_id, srv_status_to_nrc(status));
        return uds_server_build_negative_response(service_id, nrc, resp);
    }

    /* Dispatch to handler. */
    was_default = srv_session_is_default(ctx);
    status = entry->handler(ctx, req, resp);

    if (status != UDS_STATUS_OK) {
        ctx->negative_response_count++;
        nrc = srv_auth_required_nrc(ctx, service_id, srv_status_to_nrc(status));
        return uds_server_build_negative_response(service_id, nrc, resp);
    }

    /* [EDS#197] This request left DEFAULT: its source owns the session. */
    if (was_default && !srv_session_is_default(ctx)) {
        ctx->session_owner = ctx->rx_src;
    }

#if EDS_ROE_ENABLED
    /* [EDS#828] ISO 14229-1:2026 §9.9.1 rule e, NOTE 3: a DiagnosticSession-
     * Control into any non-default session, the active one included and from
     * any client, stops every started ResponseOnEvent. */
    if ((service_id == (uint8_t)UDS_SID_DIAGNOSTIC_SESSION_CONTROL) &&
        !srv_session_is_default(ctx)) {
        uds_roe_on_non_default_session();
    }
#endif

    /* [EDS#282] The handler deferred: resp is 7F sid 78. ISO 14229-1 never
     * suppresses a negative response, and the final response follows. */
    if (ctx->pending.active) {
        return UDS_STATUS_OK;
    }

    /*
     * [P2-SRV-03] Suppress positive response if bit 7 was set.
     * Signal to caller by setting resp->length to 0 — caller must
     * not transmit a zero-length response.
     */
    if (suppress) {
        resp->length = (uint16_t)0U;
    }

    return UDS_STATUS_OK;
}

uds_status_t uds_server_tick_1ms(uds_server_ctx_t *ctx)
{
    uds_status_t status;

    if (ctx == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (!ctx->initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    /* [EDS#632] Monitor-path DTC changes reach NVM within a bounded delay. */
    dtc_mirror_tick_1ms();

#if EDS_AUTH_ENABLED
    /* [EDS#52 A3] 0x29 inactivity timeouts. [EDS#739] A role that times out
     * takes the I/O control it allowed with it; the tick runs on the thread
     * that owns the server (the executor, or the caller of the lock). */
    if (eds_auth_tick_1ms()) {
        uds_server_end_io_control_after_role_end(ctx);
    }
#endif

    /* [EDS#282] Keepalive and cap clocks of a pending job. */
    if (ctx->pending.active) {
        srv_clock_add(&ctx->pending.since_frame_ms, 1U);
        srv_clock_add(&ctx->pending.total_ms, 1U);
    }

    status = uds_session_tick_1ms(ctx->cfg.session_ctx);
    if (status != UDS_STATUS_OK) {
        /*
         * [SEC-S3-RESET-01] An S3 timeout forces the session back to
         * DEFAULT exactly like an explicit 0x10 DiagnosticSessionControl
         * (default) request does — and that explicit path always resets
         * SecurityAccess (see uds_services/service_0x10.c). This path must
         * do the same. Without it, SecurityAccess stayed unlocked across
         * the forced return to DEFAULT: a tester that went silent long
         * enough for S3 to expire, followed by ANY tester (not necessarily
         * the same one) re-entering a non-default session with a bare
         * DiagnosticSessionControl request, inherited the previous
         * unlock — no seed/key exchange required.
         *
         * Session timeout is still meaningful to the caller — propagate it.
         * The caller (integration task) uses ERR_SESSION_TIMEOUT to know
         * that any in-progress operation must be aborted cleanly.
         * Security tick still runs even on timeout (lockout must expire).
         */
        if (status == UDS_STATUS_ERR_SESSION_TIMEOUT) {
            /* [EDS#197] The session module already moved to DEFAULT (and
             * told the application); the rest is every return's reset. A
             * pending job is only dropped here when nothing polls it,
             * since every frame restarts S3. */
            srv_end_session_resets(ctx, true);
        }
        (void)uds_security_tick_1ms(ctx->cfg.security_ctx);
        return status;
    }

    status = uds_security_tick_1ms(ctx->cfg.security_ctx);
    if (status != UDS_STATUS_OK) {
        return status;
    }

    return UDS_STATUS_OK;
}

uds_status_t uds_server_build_negative_response(
    uint8_t        service_id,
    uds_nrc_t      nrc,
    uds_msg_buf_t *resp)
{
    if (resp == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    resp->data[0] = (uint8_t)UDS_SID_NEGATIVE_RESPONSE;
    resp->data[1] = service_id;
    resp->data[2] = (uint8_t)nrc;
    resp->length  = (uint16_t)3U;

    return UDS_STATUS_OK;
}

#if defined(EDS_TEST_HOOKS)
uds_status_t uds_server_get_counters(
    const uds_server_ctx_t *ctx,
    uint32_t               *out_request_count,
    uint32_t               *out_neg_response_count)
{
    if ((ctx == NULL) || (out_request_count == NULL) || (out_neg_response_count == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (!ctx->initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    *out_request_count      = ctx->request_count;
    *out_neg_response_count = ctx->negative_response_count;

    return UDS_STATUS_OK;
}
#endif /* EDS_TEST_HOOKS */

uds_status_t uds_server_take_pending_reset(uds_server_ctx_t *ctx,
                                           uint8_t          *out_reset_type)
{
    if ((ctx == NULL) || (out_reset_type == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (!ctx->initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    *out_reset_type         = ctx->pending_reset_type;
    ctx->pending_reset_type = (uint8_t)0U;
#if EDS_AUTH_ENABLED
    /* [EDS#52 A3] ECUReset ends every 0x29 state, also where the platform
     * reset does not clear RAM (native_sim, a soft reset that returns). */
    if (*out_reset_type != (uint8_t)0U) {
        (void)eds_auth_end_all();   /* ECUReset hands back I/O control itself (0x11) */
    }
#endif

    return UDS_STATUS_OK;
}

/* --------------------------------------------------------------------------
 * [EDS#282] Response-pending jobs
 * -------------------------------------------------------------------------- */

uds_status_t uds_server_defer(uds_server_ctx_t        *ctx,
                              const uds_pending_job_t *job,
                              uds_msg_buf_t           *resp)
{
    if ((ctx == NULL) || (job == NULL) || (resp == NULL) ||
        (job->step == NULL) || (job->abort == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    /* A frame cannot go out in the middle of a step, so one step has to
     * fit inside P2*server_max. */
    if (job->step_max_ms >= srv_p2_star_ms(ctx)) {
        return UDS_STATUS_ERR_GENERIC;   /* NRC 0x22, not 0x13: a server fault */
    }

    /* No functional deferral in v1: N ECUs answering 0x78 to a broadcast. */
    if (ctx->rx_addressing == UDS_ADDRESSING_FUNCTIONAL) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    if (ctx->pending.active) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    (void)memset(&ctx->pending, 0, sizeof(uds_pending_slot_t));
    ctx->pending.job             = *job;
    ctx->pending.keepalive_count = 1U;   /* the one in resp */
    ctx->pending.active          = true;
    ctx->pending_src             = ctx->rx_src;   /* [EDS#664] */

    return uds_server_build_negative_response(
        job->sid, UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING, resp);
}

uds_poll_result_t uds_server_poll(uds_server_ctx_t *ctx,
                                  uds_msg_buf_t    *out_frame)
{
    uds_poll_result_t result = UDS_POLL_IDLE;

    if ((ctx == NULL) || (out_frame == NULL) || !ctx->pending.active) {
        return UDS_POLL_IDLE;
    }

    if (ctx->pending.in_step) {
        ctx->pending.reentered = true;
        return UDS_POLL_NOTHING_NOW;
    }

    if (!ctx->pending.owed) {
        if (ctx->pending.total_ms >= (uint32_t)UDS_SERVER_MAX_PENDING_MS) {
            /* Cap: abort once, answer generalReject. */
            ctx->pending.job.abort();
            srv_pending_owe_nrc(ctx, UDS_NRC_GENERAL_REJECT, true);
        } else if (srv_keepalive_due(ctx)) {
            srv_pending_owe_nrc(ctx, UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING, false);
        } else {
            srv_pending_run_step(ctx);
        }

        /* [EDS#435] S3 restarted per frame, never held. */
        if (ctx->pending.owed && (ctx->cfg.session_ctx != NULL)) {
            (void)uds_session_reset_s3_timer(ctx->cfg.session_ctx);
        }
    }

    if (ctx->pending.owed) {
        if (out_frame != &ctx->tx_buf) {
            (void)memcpy(out_frame->data, ctx->tx_buf.data, (size_t)ctx->tx_buf.length);
            out_frame->length = ctx->tx_buf.length;
        }
        result = UDS_POLL_FRAME;
    } else {
        result = UDS_POLL_NOTHING_NOW;
    }

    return result;
}

void uds_server_frame_sent(uds_server_ctx_t *ctx)
{
    if ((ctx == NULL) || !ctx->pending.active || !ctx->pending.owed) {
        return;
    }

    if (ctx->pending.owed_is_final) {
        (void)memset(&ctx->pending, 0, sizeof(uds_pending_slot_t));
    } else {
        ctx->pending.owed           = false;
        ctx->pending.since_frame_ms = 0U;
    }
}

#if defined(EDS_TEST_HOOKS)
bool uds_server_pending_active(const uds_server_ctx_t *ctx)
{
    return (ctx != NULL) && ctx->pending.active;
}
#endif /* EDS_TEST_HOOKS */

void uds_server_pending_abort(uds_server_ctx_t *ctx)
{
    if ((ctx == NULL) || !ctx->pending.active) {
        return;
    }

    /* A final frame owed means the job already ended: nothing to abort. */
    if (!ctx->pending.owed_is_final) {
        ctx->pending.job.abort();
    }
    (void)memset(&ctx->pending, 0, sizeof(uds_pending_slot_t));
}

void uds_server_pending_release(uds_server_ctx_t *ctx)
{
    if (ctx != NULL) {
        (void)memset(&ctx->pending, 0, sizeof(uds_pending_slot_t));
    }
}

#if EDS_AUTH_ENABLED
void uds_server_source_disconnected(uds_server_ctx_t *ctx, uint8_t src)
{
    /* [EDS#52 A3] The 0x29 state belongs to the channel: it ends with it.
     * [EDS#739] So does the I/O control the role allowed. */
    if (eds_auth_end(src)) {
        uds_server_end_io_control_after_role_end(ctx);
    }
}
#endif

#if EDS_ROE_ENABLED
uds_status_t uds_server_run_event_strt(uds_server_ctx_t    *ctx,
                                       const uds_msg_buf_t *req,
                                       uds_msg_buf_t       *resp,
                                       uint8_t              src)
{
    uds_status_t               status = UDS_STATUS_OK;
    const uds_service_entry_t *entry;
    uint8_t                    saved_src;
    uds_status_t               handler_status;

    if ((ctx == NULL) || (req == NULL) || (resp == NULL)) {
        status = UDS_STATUS_ERR_NULL_PTR;
    } else if (!ctx->initialized) {
        status = UDS_STATUS_ERR_NOT_INITIALIZED;
    } else if (req->length == (uint16_t)0U) {
        status = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        entry = srv_find_handler(ctx, req->data[0]);
        if (entry == NULL) {
            (void)uds_server_build_negative_response(req->data[0],
                                                     UDS_NRC_SERVICE_NOT_SUPPORTED, resp);
        } else {
            /* The handler sees the event's client as the request source. */
            saved_src   = ctx->rx_src;
            ctx->rx_src = src;
            resp->length = (uint16_t)0U;
            handler_status = entry->handler(ctx, req, resp);
            if (handler_status != UDS_STATUS_OK) {
                (void)uds_server_build_negative_response(req->data[0],
                    srv_status_to_nrc(handler_status), resp);
            }
            ctx->rx_src = saved_src;
        }
    }
    return status;
}
#endif /* EDS_ROE_ENABLED */

uint8_t uds_server_request_src(const uds_server_ctx_t *ctx)
{
    return (ctx != NULL) ? ctx->rx_src : (uint8_t)UDS_SERVER_SRC_DEFAULT;
}

bool uds_server_end_session(uds_server_ctx_t *ctx, uint8_t src)
{
    if ((ctx == NULL) || !ctx->initialized) {
        return false;
    }

    /* [EDS#197] Only the owner, or anyone when no request opened it. */
    if ((ctx->session_owner != (uint8_t)UDS_SERVER_SRC_NONE) &&
        (ctx->session_owner != src)) {
        return false;
    }

    /* Valid from every session (session_validate_transition()). Already
     * DEFAULT (S3 ended it first): nothing changes, so the application is
     * not told of a DEFAULT -> DEFAULT change; the resets still run. */
    if (!srv_session_is_default(ctx)) {
        (void)uds_session_transition(ctx->cfg.session_ctx, UDS_SESSION_DEFAULT);
    }

    /* [EDS#664] A session nobody owns (DEFAULT, no request opened it) is
     * ended by any source's disconnect, but a job another source deferred
     * is not that source's to abort. A job the caller deferred still is
     * (the lock path, where uds_exec_disconnect() does not exist). */
    srv_end_session_resets(ctx, (!ctx->pending.active) || (ctx->pending_src == src));
    return true;
}

/* --------------------------------------------------------------------------
 * [EDS#197] Session ownership helpers
 * -------------------------------------------------------------------------- */

static bool srv_session_is_default(const uds_server_ctx_t *ctx)
{
    uds_session_type_t active = UDS_SESSION_DEFAULT;

    (void)uds_session_get_active(ctx->cfg.session_ctx, &active);
    return (active == UDS_SESSION_DEFAULT);
}

static bool srv_session_held_by_other(uds_server_ctx_t *ctx)
{
    if (ctx->session_owner == (uint8_t)UDS_SERVER_SRC_NONE) {
        return false;
    }
    /* Back in DEFAULT by a path that does not end it (the application
     * called uds_session_transition()): nothing is owned any more. */
    if (srv_session_is_default(ctx)) {
        ctx->session_owner = (uint8_t)UDS_SERVER_SRC_NONE;
        return false;
    }
    return (ctx->session_owner != ctx->rx_src);
}

/* [EDS#757] Exactly 22 F1 86, with 0x22 registered: what a second tester
 * sends to learn which session is active without disturbing it. Anything
 * else from a non-owner stays NRC 0x21. */
static bool srv_is_session_poll(const uds_server_ctx_t *ctx, const uds_msg_buf_t *req)
{
    return (req->length == (uint16_t)3U) &&
           (req->data[1] == (uint8_t)(UDS_CORE_DID_ACTIVE_SESSION >> 8U)) &&
           (req->data[2] == (uint8_t)(UDS_CORE_DID_ACTIVE_SESSION & 0xFFU)) &&
           (srv_find_handler(ctx, (uint8_t)UDS_SID_READ_DATA_BY_ID) != NULL);
}

static uds_status_t srv_build_session_poll_response(const uds_server_ctx_t *ctx,
                                                    uds_msg_buf_t *resp)
{
    uint16_t     len = (uint16_t)0U;
    uds_status_t status;

    resp->data[0] = (uint8_t)((uint8_t)UDS_SID_READ_DATA_BY_ID +
                              (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
    resp->data[1] = (uint8_t)(UDS_CORE_DID_ACTIVE_SESSION >> 8U);
    resp->data[2] = (uint8_t)(UDS_CORE_DID_ACTIVE_SESSION & 0xFFU);
    status = uds_core_did_read(ctx->cfg.session_ctx, (uint16_t)UDS_CORE_DID_ACTIVE_SESSION,
                               &resp->data[3], (uint16_t)1U, &len);
    if (status != UDS_STATUS_OK) {
        return status;
    }
    resp->length = (uint16_t)(3U + len);
    return UDS_STATUS_OK;
}

#if defined(UNIT_TEST) || defined(EDS_RACE_POINTS)
/* [EDS#197] The one definition of the race-point hook (eds_race_point.h). */
void (*eds_race_point_hook)(uint32_t id) = NULL;
#endif

/*
 * Every return to DEFAULT: S3 timeout, 10 01, a transport's disconnect.
 *
 * [SEC-S3-RESET-01] [EDS#191] SecurityAccess re-locks, or an unlock outlives
 * the session; uds_security_reset() keeps the failed-attempt and lockout
 * counters. [SEC-SESS-COMMRESTORE-01] ISO 14229-1:2026 §9.2.1 d) resets
 * CommunicationControl and ControlDTCSetting on the return to the default
 * session. [EDS#282] A pending job ends with its session. [EDS#442] So does
 * a transfer.
 */
static void srv_end_session_resets(uds_server_ctx_t *ctx, bool abort_job)
{
    EDS_RACE_POINT(EDS_RACE_SESSION_END);
    (void)uds_security_reset(ctx->cfg.security_ctx);
    (void)uds_comm_control_restore_defaults();
    /* [EDS#654] ISO 14229-1:2026 clause 9.2.1: the server itself hands back
     * every output under I/O control on a return to the default session. */
    uds_io_control_end(false);
    if (abort_job) {
        uds_server_pending_abort(ctx);
    }
    uds_service_0x34_abort_transfer();
#if EDS_ROE_ENABLED
    /* [EDS#828] Rule e: the events started in the default session start
     * again; those started in a non-default session stay stopped. */
    uds_roe_on_default_session();
#endif
    ctx->session_owner = (uint8_t)UDS_SERVER_SRC_NONE;
}

/* --------------------------------------------------------------------------
 * Internal helper implementations
 * -------------------------------------------------------------------------- */

/* [EDS#282] While a job is pending (AUTOSAR Dcm's default): 3E 80 is
 * accepted silently in any addressing, a functional request is dropped,
 * and any other physical request, 0x10 and 0x11 included, gets NRC 0x21
 * with no state touched. */
static uds_status_t srv_reject_while_pending(uds_server_ctx_t    *ctx,
                                             const uds_msg_buf_t *req,
                                             uds_msg_buf_t       *resp)
{
    if ((req->length == (uint16_t)2U) &&
        (req->data[0] == (uint8_t)UDS_SID_TESTER_PRESENT) &&
        (req->data[1] == (uint8_t)0x80U)) {
        (void)uds_session_reset_s3_timer(ctx->cfg.session_ctx);
        resp->length = (uint16_t)0U;
        return UDS_STATUS_OK;
    }

    if (ctx->rx_addressing == UDS_ADDRESSING_FUNCTIONAL) {
        resp->length = (uint16_t)0U;
        return UDS_STATUS_OK;
    }

    ctx->negative_response_count++;
    return uds_server_build_negative_response(
        req->data[0], UDS_NRC_BUSY_REPEAT_REQUEST, resp);
}

static uint32_t srv_p2_star_ms(const uds_server_ctx_t *ctx)
{
    uint32_t p2_star = ctx->cfg.p2_star_server_max_ms;

    if (p2_star == 0U) {
        p2_star = (uint32_t)UDS_SERVER_DEFAULT_P2_STAR_MS;
    }
    return p2_star;
}

static bool srv_keepalive_due(const uds_server_ctx_t *ctx)
{
    uint32_t interval_ms = (uint32_t)UDS_SERVER_PENDING_KEEPALIVE_MS;

    if (interval_ms == 0U) {
        interval_ms = srv_p2_star_ms(ctx) / 2U;
    }
    /* Each 0x78 restarts S3, so the keepalive must also beat S3. Clamped
     * rather than refused at init: a short S3 is a valid configuration. */
    if ((ctx->cfg.session_ctx != NULL) &&
        (ctx->cfg.session_ctx->s3_timeout_cfg_ms > 0U) &&
        (interval_ms > (ctx->cfg.session_ctx->s3_timeout_cfg_ms / 2U))) {
        interval_ms = ctx->cfg.session_ctx->s3_timeout_cfg_ms / 2U;
    }
    return ctx->pending.since_frame_ms >= interval_ms;
}

static void srv_clock_add(uint32_t *clock_ms, uint32_t add_ms)
{
    if (*clock_ms > (UINT32_MAX - add_ms)) {
        *clock_ms = UINT32_MAX;
    } else {
        *clock_ms += add_ms;
    }
}

/* Put 7F sid nrc in tx_buf and owe it. */
static void srv_pending_owe_nrc(uds_server_ctx_t *ctx, uds_nrc_t nrc, bool is_final)
{
    (void)uds_server_build_negative_response(ctx->pending.job.sid, nrc, &ctx->tx_buf);
    ctx->pending.owed          = true;
    ctx->pending.owed_is_final = is_final;
    if (!is_final) {
        ctx->pending.keepalive_count++;
    }
}

static void srv_pending_run_step(uds_server_ctx_t *ctx)
{
    uds_step_result_t step_rc;
    uds_nrc_t         nrc = UDS_NRC_GENERAL_REJECT;

    ctx->tx_buf.length    = (uint16_t)0U;
    ctx->pending.in_step  = true;
    step_rc = ctx->pending.job.step(&ctx->tx_buf, &nrc);
    ctx->pending.in_step  = false;

    /* The tick may not have run while the step blocked the loop: credit
     * the step's declared worst case to both clocks. */
    srv_clock_add(&ctx->pending.since_frame_ms, ctx->pending.job.step_max_ms);
    srv_clock_add(&ctx->pending.total_ms, ctx->pending.job.step_max_ms);

    if (ctx->pending.reentered) {
        ctx->pending.job.abort();
        srv_pending_owe_nrc(ctx, UDS_NRC_GENERAL_REJECT, true);
        return;
    }

    switch (step_rc) {
        case UDS_STEP_IN_PROGRESS:
            if (srv_keepalive_due(ctx)) {
                srv_pending_owe_nrc(ctx, UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING, false);
            }
            break;

        case UDS_STEP_DONE:
            /* Sent even if SPRMIB was set: a 0x78 went out already. */
            if ((ctx->tx_buf.length == (uint16_t)0U) ||
                (ctx->tx_buf.length > (uint16_t)UDS_MAX_PAYLOAD_LEN)) {
                srv_pending_owe_nrc(ctx, UDS_NRC_GENERAL_REJECT, true);
            } else {
                ctx->pending.owed          = true;
                ctx->pending.owed_is_final = true;
            }
            break;

        case UDS_STEP_FAILED:
            if (nrc == UDS_NRC_REQUEST_CORRECTLY_RECEIVED_RESP_PENDING) {
                nrc = UDS_NRC_GENERAL_REJECT;
            }
            ctx->negative_response_count++;
            srv_pending_owe_nrc(ctx, nrc, true);
            break;

        default:
            ctx->pending.job.abort();
            srv_pending_owe_nrc(ctx, UDS_NRC_GENERAL_REJECT, true);
            break;
    }
}

static const uds_service_entry_t *srv_find_handler(
    const uds_server_ctx_t *ctx,
    uint8_t                 service_id)
{
    uint8_t i;

    for (i = (uint8_t)0U; i < ctx->cfg.service_table_count; i++) {
        if (ctx->cfg.service_table[i].service_id == service_id) {
            return &ctx->cfg.service_table[i];
        }
    }

    return NULL;
}

static uds_status_t srv_validate_request(const uds_msg_buf_t *req)
{
    if (req == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    if (req->length == (uint16_t)0U) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    if (req->length > (uint16_t)UDS_MAX_PAYLOAD_LEN) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }

    return UDS_STATUS_OK;
}

/* [P2-SRV-04] Complete status → NRC mapping per ISO 14229-1:2026 Annex A.1. */
static bool srv_is_functional_suppressed_nrc(const uds_msg_buf_t *resp)
{
    bool suppressed = false;

    if ((resp->length == (uint16_t)3U) &&
        (resp->data[0] == (uint8_t)UDS_SID_NEGATIVE_RESPONSE)) {
        switch (resp->data[2]) {
            case (uint8_t)UDS_NRC_SERVICE_NOT_SUPPORTED:
            case (uint8_t)UDS_NRC_SUBFUNCTION_NOT_SUPPORTED:
            case (uint8_t)UDS_NRC_REQUEST_OUT_OF_RANGE:
            case (uint8_t)UDS_NRC_SUBFUNCTION_NOT_SUPPORTED_IN_ACTIVE_SESSION:
            case (uint8_t)UDS_NRC_SERVICE_NOT_SUPPORTED_IN_ACTIVE_SESSION:
                suppressed = true;
                break;
            default:
                suppressed = false;
                break;
        }
    }
    return suppressed;
}

static uds_nrc_t srv_status_to_nrc(uds_status_t status)
{
    switch (status) {
        case UDS_STATUS_ERR_INVALID_PARAM:
            return UDS_NRC_INCORRECT_MSG_LEN_OR_FORMAT;

        case UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED:
            return UDS_NRC_SERVICE_NOT_SUPPORTED;

        case UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP:
            return UDS_NRC_SUBFUNCTION_NOT_SUPPORTED;

        case UDS_STATUS_ERR_SESSION_INVALID:
        case UDS_STATUS_ERR_SESSION_TRANSITION:
            return UDS_NRC_CONDITIONS_NOT_CORRECT;

        case UDS_STATUS_ERR_SESSION_TIMEOUT:
            return UDS_NRC_SERVICE_NOT_SUPPORTED_IN_ACTIVE_SESSION;

        case UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED_IN_SESSION:
            return UDS_NRC_SERVICE_NOT_SUPPORTED_IN_ACTIVE_SESSION;

        case UDS_STATUS_ERR_SEC_ACCESS_DENIED:
        case UDS_STATUS_ERR_SEC_NOT_UNLOCKED:
            return UDS_NRC_SECURITY_ACCESS_DENIED;

        case UDS_STATUS_ERR_SEC_INVALID_KEY:
            return UDS_NRC_INVALID_KEY;

        case UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED:
            return UDS_NRC_EXCEEDED_NUM_OF_ATTEMPTS;

        case UDS_STATUS_ERR_SEC_DELAY_ACTIVE:
            return UDS_NRC_REQUIRED_TIME_DELAY_NOT_EXPIRED; /* 0x37 [EDS#446] */

#if EDS_AUTH_ENABLED
        /* [EDS#52 A3] SID 0x29 (§5.1 NRC table). EDS_AUTH_NRC_GENERAL_REJECT
         * collapses the detailed codes to 0x10, which ISO 14229-1 allows. */
        case UDS_STATUS_ERR_AUTH_CERT_SIGNATURE:
        case UDS_STATUS_ERR_AUTH_CERT_ISSUER:
        case UDS_STATUS_ERR_AUTH_CERT_FORMAT:
        case UDS_STATUS_ERR_AUTH_CERT_ROLE:
        case UDS_STATUS_ERR_AUTH_PROOF:
        case UDS_STATUS_ERR_AUTH_CHALLENGE:
        case UDS_STATUS_ERR_AUTH_CONFIG:
            return srv_auth_nrc(status);

        case UDS_STATUS_ERR_BUSY:                 /* [EDS#708] 0x29 verification */
            return UDS_NRC_BUSY_REPEAT_REQUEST;
#endif

        case UDS_STATUS_ERR_RESPONSE_TOO_LONG:
            return UDS_NRC_RESPONSE_TOO_LONG;               /* 0x14 [EDS#465] */

        case UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE:
        case UDS_STATUS_ERR_REQUEST_SEQUENCE:     /* 0x24 [EDS#484] */
            return UDS_NRC_REQUEST_SEQUENCE_ERROR;     /* 0x24: sendKey without requestSeed (ISO 14229-1:2026 Table 45) */

        case UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE:
            return UDS_NRC_REQUEST_OUT_OF_RANGE;

        case UDS_STATUS_ERR_BUFFER_OVERFLOW:
        case UDS_STATUS_ERR_TP_OVERFLOW:
            return UDS_NRC_INCORRECT_MSG_LEN_OR_FORMAT;

        case UDS_STATUS_ERR_DID_NOT_FOUND:
        case UDS_STATUS_ERR_DID_READ_FAILED:
        case UDS_STATUS_ERR_DID_WRITE_FAILED:
            return UDS_NRC_REQUEST_OUT_OF_RANGE;

        case UDS_STATUS_ERR_ROUTINE_NOT_FOUND:
            return UDS_NRC_REQUEST_OUT_OF_RANGE;         /* NRC 0x31 */

        case UDS_STATUS_ERR_ROUTINE_FAILED:
            return UDS_NRC_CONDITIONS_NOT_CORRECT;       /* NRC 0x22 */

        case UDS_STATUS_ERR_ROUTINE_NOT_SUPPORTED_IN_SESSION:
            return UDS_NRC_SERVICE_NOT_SUPPORTED_IN_ACTIVE_SESSION; /* NRC 0x7F */

        /* --- Download / Transfer service mappings (0x34/0x36/0x37) --- */

        case UDS_STATUS_ERR_TRANSFER_WRONG_SEQ:
            return UDS_NRC_WRONG_BLOCK_SEQUENCE_COUNTER;  /* NRC 0x73 */

        case UDS_STATUS_ERR_TRANSFER_ABORTED:
            return UDS_NRC_GENERAL_PROG_FAILURE;           /* NRC 0x72 */

        case UDS_STATUS_ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED:
            return UDS_NRC_UPLOAD_DOWNLOAD_NOT_ACCEPTED;   /* NRC 0x70 */

        case UDS_STATUS_ERR_TRANSFER_SUSPENDED:
            return UDS_NRC_TRANSFER_DATA_SUSPENDED;        /* NRC 0x71 [EDS#441] */

        /*
         * [#232] DFU image policy gate.  Both map to NRC 0x22
         * (conditionsNotCorrect) — the same NRC the `default:` arm would
         * produce, but listed explicitly so the mapping is a reviewed
         * decision rather than a fall-through, and so a future change to
         * the default arm cannot silently move them.
         *
         *   ERR_IMAGE_POLICY_ABSENT   — no policy registered on a
         *                               production build (0x34 gate, and
         *                               the 0x37 defence-in-depth re-check)
         *   ERR_IMAGE_POLICY_REJECTED — finalise_cb returned
         *                               UDS_IMAGE_REJECT_POLICY
         */
        case UDS_STATUS_ERR_IMAGE_POLICY_ABSENT:
        case UDS_STATUS_ERR_IMAGE_POLICY_REJECTED:
            return UDS_NRC_CONDITIONS_NOT_CORRECT;         /* NRC 0x22 */

        /*
         * UDS_STATUS_ERR_PLATFORM is reused for flash write/verify failures
         * in the download services (0x34 erase failure does NOT use it: it
         * returns ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED, NRC 0x70 [EDS#529]):
         *   service_0x36: write failure         → NRC 0x72
         *   service_0x37: write/verify failure  → NRC 0x72
         *
         * Map to NRC 0x72 (generalProgrammingFailure) as the most descriptive
         * catch-all for flash driver errors.
         */
        case UDS_STATUS_ERR_PLATFORM:
            return UDS_NRC_GENERAL_PROG_FAILURE;           /* NRC 0x72 */

        /*
         * UDS_STATUS_ERR_TP_UNEXPECTED_PDU is reused for wrong block sequence
         * counter in service_0x36 to avoid adding a new status code.
         */
        case UDS_STATUS_ERR_TP_UNEXPECTED_PDU:
            return UDS_NRC_WRONG_BLOCK_SEQUENCE_COUNTER;  /* NRC 0x73 */

        default:
            return UDS_NRC_CONDITIONS_NOT_CORRECT;
    }
}

/*
 * [EDS#52 A3] §5.1 ⚠e: a server that supports authentication answers a
 * refused secured request from a client that is not authenticated with
 * 0x34 authenticationRequired. Here: 0x33 becomes 0x34 when the request's
 * source holds no 0x29 role AND 0x27 has nothing unlocked. A source that is
 * authenticated (or unlocked) but lacks the level keeps 0x33. 0x27's own
 * refusals stay 0x27's. Builds without 0x29: 0x33, unchanged.
 */
static uds_nrc_t srv_auth_required_nrc(const uds_server_ctx_t *ctx,
                                       uint8_t service_id, uds_nrc_t nrc)
{
#if EDS_AUTH_ENABLED
    if ((nrc == UDS_NRC_SECURITY_ACCESS_DENIED) &&
        (service_id != (uint8_t)UDS_SID_SECURITY_ACCESS) &&
        (service_id != (uint8_t)UDS_SID_AUTHENTICATION) &&
        !eds_auth_is_authenticated(ctx->rx_src) &&
        (ctx->cfg.security_ctx->active_level == (uint8_t)UDS_SEC_LEVEL_UNLOCKED)) {
        return UDS_NRC_AUTHENTICATION_REQUIRED;
    }
#else
    (void)ctx;
    (void)service_id;
#endif
    return nrc;
}

#if EDS_AUTH_ENABLED
uds_nrc_t uds_server_nrc_for_status(uds_status_t status)
{
    return srv_status_to_nrc(status);
}

static uds_nrc_t srv_auth_nrc(uds_status_t status)
{
#if EDS_AUTH_NRC_GENERAL_REJECT
    (void)status;
    return UDS_NRC_GENERAL_REJECT;
#else
    switch (status) {
        case UDS_STATUS_ERR_AUTH_CERT_SIGNATURE: return UDS_NRC_CERTIFICATE_VERIFICATION_FAILED_INVALID_SIGNATURE;
        case UDS_STATUS_ERR_AUTH_CERT_ISSUER:    return UDS_NRC_CERTIFICATE_VERIFICATION_FAILED_INVALID_CHAIN_OF_TRUST;
        case UDS_STATUS_ERR_AUTH_CERT_FORMAT:    return UDS_NRC_CERTIFICATE_VERIFICATION_FAILED_INVALID_FORMAT;
        case UDS_STATUS_ERR_AUTH_CERT_ROLE:      return UDS_NRC_CERTIFICATE_VERIFICATION_FAILED_INVALID_CONTENT;
        case UDS_STATUS_ERR_AUTH_PROOF:          return UDS_NRC_OWNERSHIP_VERIFICATION_FAILED;
        case UDS_STATUS_ERR_AUTH_CHALLENGE:      return UDS_NRC_CHALLENGE_CALCULATION_FAILED;
        default:                                 return UDS_NRC_CONFIGURATION_DATA_USAGE_FAILED;
    }
#endif
}
#endif /* EDS_AUTH_ENABLED */

/*
 * [P5-ACL-01] Data-driven access rights check.
 *
 * Replaces the hardcoded switch introduced in Phase 2. The server now
 * consults an access rights table — either the caller-supplied custom table
 * (cfg.access_table / cfg.access_table_count) or the built-in ISO 14229-1
 * default table (uds_access_table_get_default()).
 *
 * Flow:
 *   1. Select table: use cfg.access_table if provided, else default.
 *   2. Look up (service_id, active_session) in the table.
 *   3. No entry found → uds_access_table_enforce(NULL, ...) decides: DENIED
 *      by default (NRC 0x7F serviceNotSupportedInActiveSession) as of
 *      [#113], unless UDS_ACL_ALLOW_UNLISTED_SERVICES=1 opts back into the
 *      pre-#113 permissive behaviour. See uds_access_table.h/.c.
 *   4. Entry found, session_mask does NOT cover active session
 *      → NRC 0x7F serviceNotSupportedInActiveSession.
 *   5. require_unlocked=true and required security level is not active
 *      → NRC 0x33 securityAccessDenied.
 *   6. All checks pass → dispatch handler.
 *
 * OEM CUSTOMISATION:
 *   Pass a custom uds_access_entry_t[] via uds_server_cfg_t.access_table.
 *   The stack never needs to be recompiled to change access policy.
 *   [#113] Remember: with the fail-closed default, any service_id NOT
 *   covered by your custom table is now DENIED rather than silently
 *   allowed — audit your table's SID coverage.
 */
/* [EDS#731] What srv_io_control_still_allowed() needs. */
struct uds_io_control_check {
    uds_server_ctx_t   *ctx;
    uds_session_type_t  active;
    bool                relocked;
    bool                role_ended;   /* [EDS#739] ask what the remaining authority allows */
};

/* The security half: the access table's level for 0x2F, then the DID's own.
 * What is unlocked is the 0x27 level plus the auth_level now set (SID 0x29). */
static bool srv_io_control_level_allows(const did_entry_t        *entry,
                                        const uds_server_ctx_t   *ctx,
                                        const uds_access_entry_t *rule)
{
    bool allowed = (uds_access_table_enforce(rule, ctx->cfg.security_ctx) == UDS_STATUS_OK);

#if UDS_SAFETY_ENABLE_SECURITY_CHECKS
    if (allowed && (entry->write_access_level > (uint8_t)0U)) {
        bool unlocked = false;

        allowed = (uds_security_is_unlocked(ctx->cfg.security_ctx,
                                            entry->write_access_level,
                                            &unlocked) == UDS_STATUS_OK) && unlocked;
    }
#else
    (void)entry;
#endif
    return allowed;
}

#if EDS_AUTH_ENABLED
/*
 * [EDS#739] After a 0x29 role ended: does what remains allow the DID? What
 * remains is the 0x27 level alone, or with the role of any source still
 * holding one: control belongs to the server, not to the source that took it.
 * The ending role is already gone from eds_auth_level(). auth_level is set per
 * request, so it is set aside, tried per remaining role, and put back.
 */
static bool srv_io_control_remaining_allows(const did_entry_t        *entry,
                                            const uds_server_ctx_t   *ctx,
                                            const uds_access_entry_t *rule)
{
    uds_security_ctx_t *sec   = ctx->cfg.security_ctx;
    uint8_t             saved = sec->auth_level;
    bool                ok;
    uint8_t             src;

    sec->auth_level = (uint8_t)0U;
    ok = srv_io_control_level_allows(entry, ctx, rule);
    for (src = (uint8_t)0U; (!ok) && (src < (uint8_t)EDS_AUTH_MAX_SOURCES); src++) {
        sec->auth_level = eds_auth_level(src);
        if (sec->auth_level != (uint8_t)0U) {
            ok = srv_io_control_level_allows(entry, ctx, rule);
        }
    }
    sec->auth_level = saved;
    return ok;
}
#endif

/*
 * [EDS#731] Would a 0x2F still be allowed to hold this DID? The session half is
 * always asked: the access table's session mask for 0x2F and the DID's minimum
 * session. The security half depends on the event. After a session change
 * (relocked) everything has just been locked, so only control of a DID with a
 * security level of its own ends (ISO 14229-1:2026 clause 9.2.1). After an
 * unlock, the table's level for 0x2F and the DID's level are both asked.
 */
static bool srv_io_control_still_allowed(const did_entry_t                 *entry,
                                         const struct uds_io_control_check *check)
{
    const uds_server_ctx_t   *ctx   = check->ctx;
    const uds_access_entry_t *table;
    const uds_access_entry_t *rule = NULL;
    uint8_t                   count;
    uint8_t                   session_bit;

    if ((ctx->cfg.access_table != NULL) && (ctx->cfg.access_table_count > (uint8_t)0U)) {
        table = ctx->cfg.access_table;
        count = ctx->cfg.access_table_count;
    } else {
        table = uds_access_table_get_default();
        count = (uint8_t)UDS_ACCESS_TABLE_DEFAULT_COUNT;
    }
    if (uds_access_table_lookup(table, count, (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL,
                                check->active, &rule) != UDS_STATUS_OK) {
        return false;
    }
    session_bit = (uint8_t)((uint8_t)1U << ((uint8_t)check->active - (uint8_t)1U));
    if ((rule != NULL) && ((rule->session_mask & session_bit) == (uint8_t)0U)) {
        return false;
    }
    if (!uds_safety_session_satisfies(check->active,
                                      (uds_session_type_t)entry->min_session)) {
        return false;
    }
    if (check->relocked) {
        return (entry->write_access_level == (uint8_t)0U);
    }
#if EDS_AUTH_ENABLED
    if (check->role_ended) {
        return srv_io_control_remaining_allows(entry, ctx, rule);
    }
#endif
    return srv_io_control_level_allows(entry, ctx, rule);
}

static void srv_end_disallowed_io_control(uds_server_ctx_t *ctx, bool relocked,
                                          bool role_ended)
{
    struct uds_io_control_check check;

    check.ctx        = ctx;
    check.relocked   = relocked;
    check.role_ended = role_ended;
    if (uds_session_get_active(ctx->cfg.session_ctx, &check.active) != UDS_STATUS_OK) {
        uds_io_control_end(false);
        return;
    }
    uds_io_control_end_unless(srv_io_control_still_allowed, &check);
}

void uds_server_end_disallowed_io_control(uds_server_ctx_t *ctx, bool relocked)
{
    srv_end_disallowed_io_control(ctx, relocked, false);
}

#if EDS_AUTH_ENABLED
void uds_server_end_io_control_after_role_end(uds_server_ctx_t *ctx)
{
    if ((ctx != NULL) && ctx->initialized) {
        srv_end_disallowed_io_control(ctx, false, true);
    }
}
#endif

static uds_status_t srv_check_access_rights(
    uds_server_ctx_t          *ctx,
    const uds_service_entry_t *entry,
    const uds_msg_buf_t       *req)
{
    uds_session_type_t         active_session;
    uds_status_t               rc;
    const uds_access_entry_t  *acl_entry;
    const uds_access_entry_t  *acl_table;
    uint8_t                    acl_count;
    uint8_t                    session_bit;

    (void)req; /* reserved for future per-DID gating */

    rc = uds_session_get_active(ctx->cfg.session_ctx, &active_session);
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    /* [P5-ACL-01] Select table: custom (if provided) else built-in default. */
    if ((ctx->cfg.access_table != NULL) && (ctx->cfg.access_table_count > (uint8_t)0U)) {
        acl_table = ctx->cfg.access_table;
        acl_count = ctx->cfg.access_table_count;
    } else {
        acl_table = uds_access_table_get_default();
        acl_count = (uint8_t)UDS_ACCESS_TABLE_DEFAULT_COUNT;
    }

    /* Look up (service_id, active_session) in the table. */
    rc = uds_access_table_lookup(acl_table, acl_count,
                                  entry->service_id, active_session,
                                  &acl_entry);
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    /*
     * [#113 FIX] acl_entry == NULL ("not in table") used to short-circuit
     * straight to UDS_STATUS_OK right here — a second, independent copy of
     * the fail-open "no restriction" decision that uds_access_table.c's own
     * enforce() also made. That duplication was the actual production bug:
     * even after making uds_access_table_enforce() fail-closed, THIS
     * function never called it for the acl_entry == NULL case, so real
     * dispatch (every request that reaches here) stayed permissive
     * regardless of what enforce() decided.
     *
     * Fix: only run the session_mask check when there IS a matching entry
     * (unchanged from before), then ALWAYS fall through to
     * uds_access_table_enforce() — including with acl_entry == NULL — so
     * there is exactly one place (uds_access_table_enforce(), gated by
     * UDS_ACL_ALLOW_UNLISTED_SERVICES) that decides what "not in table"
     * means. See core/uds_access_table.c / uds_access_table.h for the
     * rationale.
     */
    if (acl_entry != NULL) {
        /*
         * Entry found. Verify that the active session is covered by the
         * entry's session_mask. The lookup populates acl_entry on any
         * service_id match, even when the session bit is missing — that
         * signals "wrong session".
         */
        session_bit = (uint8_t)((uint8_t)1U << ((uint8_t)active_session - (uint8_t)1U));
        if ((acl_entry->session_mask & session_bit) == (uint8_t)0U) {
            return UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED_IN_SESSION;
        }
    }

    /*
     * Enforce security level requirement — or, if acl_entry is NULL, the
     * fail-closed-by-default "not in table" decision itself (see comment
     * above and uds_access_table_enforce()'s own doc comment).
     */
    rc = uds_access_table_enforce(acl_entry, ctx->cfg.security_ctx);
    if (rc != UDS_STATUS_OK) {
        if (rc == UDS_STATUS_ERR_SEC_NOT_UNLOCKED) {
            return UDS_STATUS_ERR_SEC_ACCESS_DENIED;
        }
        return rc;
    }

    return UDS_STATUS_OK;
}
