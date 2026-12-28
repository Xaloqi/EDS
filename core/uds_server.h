// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_server.h
 *
 * PURPOSE: Public API for the UDS server — the central dispatcher that
 *          receives assembled PDUs from the transport layer, routes them
 *          to the appropriate service handler, and returns the response.
 *
 * SAFETY  : Safety-relevant interface. Changes require safety review.
 *           ASIL-B candidate per ISO 26262-6.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef UDS_SERVER_H
#define UDS_SERVER_H

#include "uds_types.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_access_table.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Configuration constants (override via prj.conf / Kconfig)
 * -------------------------------------------------------------------------- */

/** Maximum number of registered service handlers. */
#ifndef UDS_SERVER_MAX_HANDLERS
#if EDS_AUTH_ENABLED && EDS_ROE_ENABLED
#define UDS_SERVER_MAX_HANDLERS (21U)   /* + SID 0x29 and SID 0x86 */
#elif EDS_AUTH_ENABLED
#define UDS_SERVER_MAX_HANDLERS (20U)   /* [EDS#52 A3] + SID 0x29 */
#elif EDS_ROE_ENABLED
#define UDS_SERVER_MAX_HANDLERS (20U)   /* [EDS#828] + SID 0x86 */
#else
#define UDS_SERVER_MAX_HANDLERS (19U)
#endif
#endif

/**
 * [EDS#282] Longest one response-pending job may run, in ms, counted from
 * its deferral. When it is exceeded the server calls the job's abort once
 * and answers NRC 0x10 (generalReject). The default is the DoIP server's
 * DOIP_MAX_PENDING_MS, which stays as a backstop.
 */
#ifndef UDS_SERVER_MAX_PENDING_MS
#define UDS_SERVER_MAX_PENDING_MS (120000U)
#endif

#if (UDS_SERVER_MAX_PENDING_MS == 0U)
#error "UDS_SERVER_MAX_PENDING_MS must be non-zero (EDS#282)"
#endif

/**
 * [EDS#282] Interval between repeated NRC 0x78 frames while a job is
 * pending, in ms. 0 (the default) means P2*server_max / 2.
 */
#ifndef UDS_SERVER_PENDING_KEEPALIVE_MS
#define UDS_SERVER_PENDING_KEEPALIVE_MS (0U)
#endif

/**
 * [EDS#282] P2*server_max used for the keepalive when the configuration
 * leaves p2_star_server_max_ms at 0 (ISO 14229-2 default).
 */
#define UDS_SERVER_DEFAULT_P2_STAR_MS (5000U)

/* --------------------------------------------------------------------------
 * Forward declarations
 * -------------------------------------------------------------------------- */

/** Opaque server context. Callers must not access members directly. */
typedef struct uds_server_ctx uds_server_ctx_t;

/* --------------------------------------------------------------------------
 * Service handler callback signature
 *
 * SAFETY: Timing-critical — must complete within P2server timeout.
 * -------------------------------------------------------------------------- */

/**
 * @brief Prototype for a UDS service handler callback.
 *
 * @param[in]  ctx         Pointer to server context.
 * @param[in]  req         Pointer to the request message buffer (immutable).
 * @param[out] resp        Pointer to the response message buffer to populate.
 *
 * @return UDS_STATUS_OK if positive response is ready in resp.
 * @return UDS_STATUS_ERR_* if a negative response or no response should be sent.
 */
typedef uds_status_t (*uds_service_handler_fn)(
    uds_server_ctx_t       *ctx,
    const uds_msg_buf_t    *req,
    uds_msg_buf_t          *resp
);

/* --------------------------------------------------------------------------
 * Service registration descriptor
 * -------------------------------------------------------------------------- */

/**
 * @brief Descriptor binding a service ID to its handler callback.
 */
typedef struct uds_service_entry {
    uint8_t                 service_id;    /**< UDS service identifier byte. */
    uds_service_handler_fn  handler;       /**< Pointer to service handler function. */
    bool                    suppress_pos_response_supported; /**< Whether suppressPosRspMsgIndicationBit is observed. */
} uds_service_entry_t;

/* --------------------------------------------------------------------------
 * [EDS#282] Response-pending jobs (NRC 0x78)
 *
 * A handler that cannot answer within P2server_max validates the request
 * synchronously (every NRC except 0x78 is decided first), then hands the
 * remaining work to the server with uds_server_defer(). The server answers
 * 7F sid 78 at once, then the integration drives the job with
 * uds_server_poll() from the thread that owns the server, under the same
 * lock as uds_server_process_request(). The job runs in bounded steps;
 * every UDS state change happens inside step, on that thread.
 * -------------------------------------------------------------------------- */

/**
 * @brief Run one bounded step of a pending job.
 *
 * Must not call uds_server_poll() or uds_server_process_request() (the
 * server fails the job if it does). An asynchronous job (DMA, a crypto
 * peripheral, flash with a completion IRQ) polls its completion flag here
 * and returns UDS_STEP_IN_PROGRESS.
 *
 * @param[out] final_resp  On UDS_STEP_DONE: the positive response.
 * @param[out] nrc         On UDS_STEP_FAILED: the NRC to send.
 */
typedef uds_step_result_t (*uds_pending_step_fn)(uds_msg_buf_t *final_resp,
                                                 uds_nrc_t     *nrc);

/** @brief Drop the job's state without finishing it (cap, S3, disconnect). */
typedef void (*uds_pending_abort_fn)(void);

/** A deferred job. Each service keeps its own job state, statically. */
typedef struct uds_pending_job {
    uint8_t              sid;          /**< Request SID; frames are 7F sid xx. */
    uint32_t             step_max_ms;  /**< ASSUMPTION: worst-case duration of
                                        *   one step. Credited to the keepalive
                                        *   and cap clocks after every step, so
                                        *   ticks lost while a step blocks the
                                        *   loop cannot delay a 0x78. Must be
                                        *   below P2*server_max. */
    uds_pending_step_fn  step;         /**< Required. */
    uds_pending_abort_fn abort;        /**< Required. */
} uds_pending_job_t;

/** Result of uds_server_poll(). */
typedef enum {
    UDS_POLL_IDLE        = 0, /**< No job pending.                           */
    UDS_POLL_NOTHING_NOW = 1, /**< A job is pending; nothing to send now.    */
    UDS_POLL_FRAME       = 2  /**< out_frame holds a frame to send.          */
} uds_poll_result_t;

/** [EDS#282] The one pending slot. Internal; use the API. */
typedef struct uds_pending_slot {
    bool              active;          /**< A job is deferred.                 */
    bool              owed;            /**< tx_buf holds a frame not yet sent. */
    bool              owed_is_final;   /**< The owed frame ends the job.       */
    bool              in_step;         /**< Re-entrancy guard.                 */
    bool              reentered;       /**< step called back into the server.  */
    uds_pending_job_t job;             /**< Copy of the deferred job.          */
    uint32_t          since_frame_ms;  /**< Since the last frame was sent.     */
    uint32_t          total_ms;        /**< Since deferral (cap clock).        */
    uint32_t          keepalive_count; /**< 0x78 frames sent, the first incl.  */
} uds_pending_slot_t;

/* --------------------------------------------------------------------------
 * Server configuration structure
 * -------------------------------------------------------------------------- */

/**
 * @brief Static configuration block for the UDS server.
 *
 * Must be populated by the application prior to calling uds_server_init().
 * All pointer fields must remain valid for the lifetime of the server instance.
 */
typedef struct uds_server_cfg {
    uint32_t                    p2_server_max_ms;     /**< P2Server_max timeout (ms). */
    uint32_t                    p2_star_server_max_ms;/**< P2*Server_max timeout (ms). */
    uds_session_ctx_t          *session_ctx;          /**< Pointer to session context (required). */
    uds_security_ctx_t         *security_ctx;         /**< Pointer to security context (required). */
    const uds_service_entry_t  *service_table;        /**< Pointer to service registration table. */
    uint8_t                     service_table_count;  /**< Number of entries in service_table[]. */

    /**
     * @brief [P5-ACL-01] Optional data-driven access rights table.
     *
     * When non-NULL, the server dispatcher uses this table to check session
     * and security constraints before dispatching any service. When NULL,
     * the built-in default table (uds_access_table_get_default()) is used.
     *
     * OEMs supply a custom table to restrict or relax access on any SID
     * without modifying stack source files.
     *
     * Must remain valid for the lifetime of the server context.
     */
    const uds_access_entry_t   *access_table;         /**< [P5-ACL-01] Access rights table. NULL = use default. */
    uint8_t                     access_table_count;   /**< [P5-ACL-01] Number of entries in access_table[]. 0 = use default. */
} uds_server_cfg_t;

/* --------------------------------------------------------------------------
 * Opaque server context (definition is internal to uds_server.c)
 * -------------------------------------------------------------------------- */

/**
 * @brief UDS server context — full definition exposed for static allocation.
 *
 * SAFETY: Members must not be accessed directly by external modules.
 *         All interaction must occur through the public API.
 */
struct uds_server_ctx {
    bool                initialized;                            /**< Initialization guard. */
    uds_server_cfg_t    cfg;                                    /**< Cached configuration copy. */
    uds_msg_buf_t       tx_buf;                                 /**< [EDS#282] Pending job's owed frame. */
    uds_msg_buf_t       rx_buf;                                 /**< Static RX request buffer. */
    uint32_t            request_count;                          /**< Total processed request counter. */
    uint32_t            negative_response_count;                /**< Negative response counter. */
    uint8_t             pending_reset_type;                     /**< [P2-0x11-01] Non-zero after 0x11; deferred reset type. */
    uds_addressing_t    rx_addressing;                          /**< [EDS#282] Addressing of the request being dispatched. */
    uds_pending_slot_t  pending;                                /**< [EDS#282] Response-pending job. */
    /* [EDS#197] Appended after `pending` so no earlier member moves. */
    uint8_t             rx_src;                                 /**< [EDS#197] Source of the request being dispatched. */
    uint8_t             session_owner;                          /**< [EDS#197] Source that left DEFAULT, or UDS_SERVER_SRC_NONE. */
    uint8_t             pending_src;                            /**< [EDS#664] Source whose request deferred the pending job. */
};

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L) && !defined(MISRA_ANALYSIS)
/* [EDS#197] Generated code reads ctx->cfg.* directly (gen_doip_vin() in
 * uds_init.c), so cfg stays the member right after `initialized`. The
 * MISRA_ANALYSIS guard is the one uds_types.h uses for its _Static_assert. */
_Static_assert(offsetof(uds_server_ctx_t, cfg) == _Alignof(uds_server_cfg_t),
               "uds_server_ctx_t.cfg moved: generated code reads it directly");
#endif

/* --------------------------------------------------------------------------
 * [EDS#197] Request sources
 *
 * A source (src) names the producer a request came from: one transport, or
 * one connection of it. uds_server_process_request() and _ex() are src
 * UDS_SERVER_SRC_DEFAULT. A single-transport build never needs another one.
 *
 * Session ownership: the source whose request leaves the default session
 * owns the session until it returns to DEFAULT (S3 timeout, 10 01 or
 * uds_server_end_session() from that source). While it is owned, a request
 * from any other source changes no state and does not restart S3: a
 * physically addressed one is answered NRC 0x21 (busyRepeatRequest), a
 * functionally addressed one gets no response. One exception [EDS#757]: a
 * physical request that is exactly `22 F1 86` is answered 62 F1 86 <session>,
 * with no state change and no S3 restart. A non-default session that
 * no request opened (the application called uds_session_transition()) has
 * no owner and serves every source, as before.
 *
 * On CAN: an 11-bit request/response pair carries no tester identity, so
 * every CAN tester is source 0 and there is one session per ECU; the rule
 * above never separates two CAN testers [EDS#757]. ISO 14229-2 §9.5 gives
 * the session and S3 to the client that opened it; EDS knows a client by
 * transport and address, so testers sharing one CAN ID pair are one client
 * to it. EDS hosts one CAN tester channel (one request/response ID pair), so
 * this cannot be removed inside EDS today: keep one active tester per ID
 * pair, or use a monitor that pauses while another tester works (Safety
 * Manual AoU-13). A separate ID pair per tester would let EDS tell testers
 * apart; EDS does not support that yet. Every request restarts S3,
 * whichever of those testers sent it: negatively answered, unsupported and
 * functionally addressed ones too [EDS#790] (docs/INTEGRATION_GUIDE.md §1.5).
 * -------------------------------------------------------------------------- */

/** The source of uds_server_process_request() and _ex(). */
#define UDS_SERVER_SRC_DEFAULT  (0U)

/** No source: the session has no owner. Not a valid src argument. */
#define UDS_SERVER_SRC_NONE     (0xFFU)

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

/**
 * @brief Initialize the UDS server module.
 *
 * Must be called exactly once before any other uds_server_* API.
 * Idempotent initialization is rejected with UDS_STATUS_ERR_ALREADY_INITIALIZED.
 *
 * @param[out] ctx  Pointer to caller-allocated server context.
 * @param[in]  cfg  Pointer to server configuration structure.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR if ctx or cfg is NULL.
 * @return UDS_STATUS_ERR_INVALID_PARAM if cfg fields are invalid.
 * @return UDS_STATUS_ERR_ALREADY_INITIALIZED if already initialized.
 *
 * @note SAFETY: Must be called from initialization context, not from ISR.
 */
uds_status_t uds_server_init(
    uds_server_ctx_t       *ctx,
    const uds_server_cfg_t *cfg
);

/**
 * @brief Process a single incoming UDS request PDU.
 *
 * Dispatches the assembled request to the appropriate service handler.
 * Populates resp with the response PDU. Caller is responsible for
 * transmitting resp via the transport layer.
 *
 * @param[in]  ctx   Pointer to initialized server context.
 * @param[in]  req   Pointer to the assembled request PDU buffer.
 * @param[out] resp  Pointer to the response buffer to populate.
 *
 * @return UDS_STATUS_OK if resp contains a valid response to transmit.
 * @return UDS_STATUS_ERR_NULL_PTR if any pointer argument is NULL.
 * @return UDS_STATUS_ERR_NOT_INITIALIZED if ctx is not initialized.
 * @return UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED if no handler is registered.
 *
 * @note TIMING: Must complete within P2server_max. Caller enforces timer.
 * @note SAFETY: Timing-critical interface — ASIL-B relevant.
 */
uds_status_t uds_server_process_request(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief [EDS#444] Process a request whose addressing type is known.
 *
 * Identical to uds_server_process_request() (which is this function with
 * UDS_ADDRESSING_PHYSICAL), except that for UDS_ADDRESSING_FUNCTIONAL a
 * negative response with NRC 0x11, 0x12, 0x31, 0x7E or 0x7F is not sent
 * (resp->length = 0, as for a suppressed positive response), per
 * ISO 14229-1:2026 §7.7.1 and Table 4. The NRC still counts in
 * negative_response_count.
 *
 * On CAN, take the addressing from isotp_get_rx_addressing() inside the
 * ISO-TP rx callback.
 *
 * @param[in]  ctx         Pointer to initialized server context.
 * @param[in]  req         Pointer to the assembled request PDU buffer.
 * @param[out] resp        Pointer to the response buffer to populate.
 * @param[in]  addressing  How the request was addressed.
 *
 * @return As uds_server_process_request().
 */
uds_status_t uds_server_process_request_ex(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uds_addressing_t     addressing
);

/**
 * @brief [EDS#197] Process a request from a named source.
 *
 * Identical to uds_server_process_request_ex(), which is this function with
 * UDS_SERVER_SRC_DEFAULT, plus the session-ownership rule above.
 *
 * @param[in]  ctx         Pointer to initialized server context.
 * @param[in]  req         Pointer to the assembled request PDU buffer.
 * @param[out] resp        Pointer to the response buffer to populate.
 * @param[in]  addressing  How the request was addressed.
 * @param[in]  src         The producer it came from (not UDS_SERVER_SRC_NONE).
 *
 * @return As uds_server_process_request(); UDS_STATUS_ERR_INVALID_PARAM
 *         for src == UDS_SERVER_SRC_NONE.
 */
uds_status_t uds_server_process_request_src(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uds_addressing_t     addressing,
    uint8_t              src
);

/**
 * @brief [EDS#197] The source of the request being dispatched.
 *
 * For service handlers. Outside a dispatch: the last request's source.
 */
uint8_t uds_server_request_src(const uds_server_ctx_t *ctx);

/**
 * @brief [EDS#197] End the session for a source: the one return to DEFAULT.
 *
 * Returns the session to DEFAULT (no transition, so no session-change
 * notification, when it is DEFAULT already) and does what every return to
 * DEFAULT does: re-locks SecurityAccess (failed-attempt and lockout counters kept),
 * restores CommunicationControl and ControlDTCSetting, aborts a pending
 * job and an active transfer, and clears the owner. 10 01 and a transport's
 * disconnect call this; the S3 timeout in uds_server_tick_1ms() runs the
 * same resets.
 *
 * Does nothing when another source owns the session, so a transport's
 * disconnect cannot end a session another transport opened. A pending job
 * another source deferred is left running even when no one owns the session
 * (EDS#664).
 *
 * Same lock as uds_server_process_request().
 *
 * @param[in] ctx  Pointer to initialized server context.
 * @param[in] src  The source ending it.
 *
 * @return true if the session was ended; false if another source owns it,
 *         or ctx is NULL or not initialized.
 */
bool uds_server_end_session(uds_server_ctx_t *ctx, uint8_t src);

/**
 * @brief [EDS#731] End the I/O control that the active session and security
 *        level no longer allow (see core/uds_io_control.h). Called by 0x10
 *        after a change between non-default sessions and by 0x27 after an
 *        unlock.
 *
 * @param relocked  true after a session change, which locks security: control
 *                  of a DID with a security level of its own ends, and only the
 *                  session rules are asked for the others.
 */
void uds_server_end_disallowed_io_control(uds_server_ctx_t *ctx, bool relocked);

/**
 * @brief [EDS#739] A SID 0x29 role ended (deAuthenticate, inactivity timeout,
 *        a disconnect): end the I/O control that what remains no longer
 *        allows. What remains is the active session, the 0x27 level, and the
 *        role of any other source still holding one. Same hand-back as
 *        uds_server_end_disallowed_io_control(). Call it on the thread that
 *        owns the server, after eds_auth_end() / eds_auth_tick_1ms() returned
 *        true. No-op without 0x29.
 */
#if EDS_AUTH_ENABLED
void uds_server_end_io_control_after_role_end(uds_server_ctx_t *ctx);
#else
static inline void uds_server_end_io_control_after_role_end(uds_server_ctx_t *ctx)
{
    (void)ctx;
}
#endif

/**
 * @brief [EDS#52 A3] A source's channel closed (a DoIP disconnect).
 *
 * Ends that source's SID 0x29 authentication (§5.1: the state belongs to the
 * channel). Call it where uds_server_end_session() is called for the
 * disconnect, on the thread that owns the server. No-op without 0x29.
 */
#if EDS_AUTH_ENABLED
void uds_server_source_disconnected(uds_server_ctx_t *ctx, uint8_t src);
#else
static inline void uds_server_source_disconnected(uds_server_ctx_t *ctx, uint8_t src)
{
    (void)ctx;
    (void)src;
}
#endif

#if EDS_ROE_ENABLED
/**
 * @brief [EDS#828] Run a ResponseOnEvent serviceToRespondToRecord (an
 *        event's STRT) with its own handler, for source src.
 *
 * Not a request: S3 is not restarted (ISO 14229-3 REQ 7.16, 14229-5 REQ
 * 7.20), the session owner is not touched, nothing is counted, and the access
 * table is not consulted (the STRT services, 0x19 and 0x22, are allowed in
 * every session; 0x22 applies its per-DID gates as usual). A status other
 * than OK from the handler becomes its negative response in resp, as
 * srv_process() would build it (§9.9.1: the event sends it as it is). A SID
 * with no handler in this server's table gets 7F <sid> 11.
 *
 * @return UDS_STATUS_OK with resp filled; ERR_NULL_PTR / ERR_NOT_INITIALIZED.
 */
uds_status_t uds_server_run_event_strt(uds_server_ctx_t    *ctx,
                                       const uds_msg_buf_t *req,
                                       uds_msg_buf_t       *resp,
                                       uint8_t              src);
#endif

/**
 * @brief Periodic tick function — must be called at 1 ms resolution.
 *
 * Drives session timeout and security delay timers.
 *
 * @param[in] ctx  Pointer to initialized server context.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR if ctx is NULL.
 *
 * @note TIMING: Timing-critical — must be called at consistent 1 ms intervals.
 * @note SAFETY: ASIL-B relevant — drives S3server session timeout.
 */
uds_status_t uds_server_tick_1ms(uds_server_ctx_t *ctx);

/**
 * @brief Build a standard negative response PDU.
 *
 * Populates resp with a UDS 0x7F negative response message.
 *
 * @param[in]  service_id  SID of the request being rejected.
 * @param[in]  nrc         Negative response code to transmit.
 * @param[out] resp        Pointer to the response buffer to populate.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR if resp is NULL.
 */
uds_status_t uds_server_build_negative_response(
    uint8_t        service_id,
    uds_nrc_t      nrc,
    uds_msg_buf_t *resp
);

#if defined(EDS_TEST_HOOKS)   /* EDS#599: test-only, absent from a production build */
/**
 * @brief Return current server diagnostic counters.
 *
 * @param[in]  ctx                     Initialized server context.
 * @param[out] out_request_count        Total requests processed.
 * @param[out] out_neg_response_count   Total negative responses issued.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR if any pointer is NULL.
 */
uds_status_t uds_server_get_counters(
    const uds_server_ctx_t *ctx,
    uint32_t               *out_request_count,
    uint32_t               *out_neg_response_count
);
#endif /* EDS_TEST_HOOKS */

/**
 * @brief [EDS#434] Take the reset a 0x11 ECUReset left pending, and clear it.
 *
 * service_0x11 only records the reset, so the positive response can go out
 * first (ISO 14229-1). The integration layer performs it once that response
 * is on its way, or straight away when it was suppressed: CAN poll loops
 * after transmitting, and the DoIP server after sending (doip_server.c,
 * through the ecu_reset platform op). Call under the same lock as
 * uds_server_process_request().
 *
 * @param[in,out] ctx             Initialized server context.
 * @param[out]    out_reset_type  ECUReset sub-function (0x01 hard, 0x02
 *                                key off/on, 0x03 soft), or 0 if none is
 *                                pending.
 *
 * @return UDS_STATUS_OK on success, with or without a pending reset.
 * @return UDS_STATUS_ERR_NULL_PTR if any pointer is NULL.
 * @return UDS_STATUS_ERR_NOT_INITIALIZED if ctx is not initialized.
 */
uds_status_t uds_server_take_pending_reset(uds_server_ctx_t *ctx,
                                           uint8_t          *out_reset_type);

/**
 * @brief [EDS#282] Defer the rest of the current request to a pending job.
 *
 * Call from a service handler, after every check that can answer an NRC
 * other than 0x78, and return its result. On success resp holds 7F sid 78
 * and the call returns UDS_STATUS_OK, so the dispatcher sends that frame
 * as the first response (never suppressed, whatever SPRMIB says).
 *
 * @param[in,out] ctx   The server context passed to the handler.
 * @param[in]     job   The job; copied. step and abort are required.
 * @param[out]    resp  The handler's response buffer.
 *
 * @return UDS_STATUS_OK, resp = 7F sid 78.
 * @return UDS_STATUS_ERR_NULL_PTR if an argument or callback is NULL.
 * @return UDS_STATUS_ERR_GENERIC (NRC 0x22) if job->step_max_ms is not
 *         below P2*server_max.
 * @return UDS_STATUS_ERR_CONDITIONS_NOT_MET (NRC 0x22) for a functionally
 *         addressed request (no functional deferral in v1), or if a job is
 *         already pending.
 */
uds_status_t uds_server_defer(uds_server_ctx_t        *ctx,
                              const uds_pending_job_t *job,
                              uds_msg_buf_t           *resp);

/**
 * @brief [EDS#282] Drive the pending job; get the next frame to send.
 *
 * Call often (every loop iteration, at least every few ms) on the thread
 * that owns the server, under the same lock as
 * uds_server_process_request() and uds_server_tick_1ms(). Runs at most one
 * step per call. Returns UDS_POLL_FRAME for the final response, the
 * failure NRC, a keepalive 7F sid 78 (every UDS_SERVER_PENDING_KEEPALIVE_MS,
 * default P2*server_max / 2), or 7F sid 10 once UDS_SERVER_MAX_PENDING_MS
 * is exceeded. The same frame is returned again until
 * uds_server_frame_sent() is called, so a transport that is busy just
 * retries next call. Restarts S3 on every frame it produces.
 *
 * While a job is pending, uds_server_process_request() answers every other
 * physical request with NRC 0x21, drops functional ones, and accepts 3E 80.
 *
 * @param[in,out] ctx        Initialized server context.
 * @param[out]    out_frame  Filled when UDS_POLL_FRAME is returned.
 *
 * @return UDS_POLL_IDLE, UDS_POLL_NOTHING_NOW or UDS_POLL_FRAME.
 */
uds_poll_result_t uds_server_poll(uds_server_ctx_t *ctx,
                                  uds_msg_buf_t    *out_frame);

/**
 * @brief [EDS#282] Report that the frame from uds_server_poll() was sent.
 *
 * Releases the slot after the final frame. No-op when nothing is owed.
 */
void uds_server_frame_sent(uds_server_ctx_t *ctx);

#if EDS_AUTH_ENABLED
/**
 * @brief [EDS#708] The NRC the server sends for a handler status, for a
 *        pending job that ends with a refusal.
 */
uds_nrc_t uds_server_nrc_for_status(uds_status_t status);
#endif

#if defined(EDS_TEST_HOOKS)   /* EDS#599: test-only, absent from a production build */
/** @brief [EDS#282] True while a job is pending (or its final frame owed). */
bool uds_server_pending_active(const uds_server_ctx_t *ctx);
#endif /* EDS_TEST_HOOKS */

/**
 * @brief [EDS#282] Abort the pending job, if any: call its abort once and
 *        free the slot without sending anything.
 *
 * For a session that ends underneath the job: a DoIP disconnect or
 * alive-check failure. uds_server_tick_1ms() does it itself on S3 expiry.
 */
void uds_server_pending_abort(uds_server_ctx_t *ctx);

/**
 * @brief [EDS#282] Free the slot of a job the service finished on its own.
 *
 * Only for the deprecated uds_service_0x34_pending_tick() shim, which
 * drives its job without uds_server_poll(). Does not call abort.
 *
 * @deprecated Goes with uds_service_0x34_pending_tick().
 */
void uds_server_pending_release(uds_server_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* UDS_SERVER_H */
