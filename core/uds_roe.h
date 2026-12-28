// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_roe.h
 *
 * PURPOSE: [EDS#828] SID 0x86 ResponseOnEvent, onDTCStatusChange only: the
 *          event logic of each client, its trigger, its scheduler and the
 *          event frames. The request side is core/uds_services/service_0x86.c.
 *          Compiled in only with EDS_ROE_ENABLED (CONFIG_EDS_ROE); a build
 *          without it has none of this code or state.
 *
 *  One event logic per client (a request source, uds_server.h), ISO
 *  14229-1:2026 §9.9.1 rule d. Each holds: the state (started or not), a
 *  setup (DTCStatusMask and serviceToRespondToRecord, the STRT), whether it
 *  was started in the default session, a FIFO of changed DTCs and an
 *  overflow flag. Setup and clear change the logic, start and stop change
 *  the state (Figure 13).
 *
 *  Trigger (§9.9.1, Table 139 0x01):
 *    uds_roe_note_dtc() is called by config/dtc_database.c on the
 *    application's status writes, inside the DTC lock. For each client whose
 *    logic is set up and started, and for which (old ^ new) & mask != 0, the
 *    DTC is queued once with its old masked status. A full FIFO sets the
 *    overflow flag. 0x14, aging, the operation cycle start and the restore at
 *    boot never call it.
 *
 *  Scheduler (every EDS_ROE_SCHEDULER_RATE_MS, uds_roe_tick_1ms()), per
 *  started client with no event still waiting to be sent:
 *    - overflow: the intermediate response C6 01 FF 02 <mask> <STRT> is due,
 *      the FIFO is emptied, and nothing else for this client this tick;
 *    - else head entries whose DTC is back to its old masked status are
 *      dropped (a change that came back within one interval is not seen);
 *    - then one event is due for the first entry left (rule l: one response
 *      per scheduler cycle).
 *
 *  Event frames (uds_roe_pop_due*(), on the server's thread):
 *    - STRT 19 0D with mask 0x01, or 19 0E with mask 0x08: 59 0D|0E
 *      <availability mask> <DTC 3 B> <status> for the DTC that changed;
 *    - any other STRT (0x19 or 0x22): run by its own handler
 *      (uds_server_run_event_strt()), its negative response sent as it is;
 *    - a response longer than EDS_ROE_MAX_STRT_RESPONSE: 7F <sid> 14.
 *    None of it goes through uds_server_process_request*(): no S3 restart, no
 *    session owner change, no request counted. No event is built while a
 *    response-pending job runs (rule b).
 *
 *  Sessions (rule e, NOTE 3): a DiagnosticSessionControl into any non-default
 *  session, from any client, stops every started logic; the ones started in
 *  the default session start again on the return to the default session (10
 *  01, S3 timeout, a disconnect). Logic started in a non-default session
 *  stays stopped after that return. uds_server.c calls the two hooks.
 *
 * THREADS : uds_roe_note_dtc() runs on the application's thread, inside the
 *           DTC lock. Every other function runs on the server's thread and
 *           takes the DTC lock (dtc_database_lock()) around the state it
 *           shares with the trigger. No callback runs under the lock.
 * SAFETY  : No malloc. No recursion. Bounded: at most one frame per
 *           scheduler tick per client, EDS_ROE_FIFO_DEPTH entries per client.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef UDS_ROE_H
#define UDS_ROE_H

#include "uds_types.h"

#include <stdbool.h>
#include <stdint.h>

#if EDS_ROE_ENABLED

#include "uds_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Settings (compile-time; Zephyr: the CONFIG_ options of the same name,
 * set from the YAML's uds_settings.roe block, which codegen checks)
 * -------------------------------------------------------------------------- */

/** Event logics, one per request source 0..EDS_ROE_MAX_CLIENTS-1. Default 2
 *  (the executor's default producers), at most 8. */
#ifndef EDS_ROE_MAX_CLIENTS
#define EDS_ROE_MAX_CLIENTS        (2U)
#endif

/** The clients that support ROE, by source bit (roe.clients). Default: all.
 *  Another source gets NRC 0x11 (§9.9.1). */
#if !defined(EDS_ROE_CLIENT_MASK) && defined(CONFIG_EDS_ROE_CLIENT_MASK)
#define EDS_ROE_CLIENT_MASK  (CONFIG_EDS_ROE_CLIENT_MASK)
#endif
#ifndef EDS_ROE_CLIENT_MASK
#define EDS_ROE_CLIENT_MASK        (0xFFU)
#endif

/** ResponseOnEventSchedulerRate in ms (roe.scheduler_rate_ms). */
#if !defined(EDS_ROE_SCHEDULER_RATE_MS) && defined(CONFIG_EDS_ROE_SCHEDULER_RATE_MS)
#define EDS_ROE_SCHEDULER_RATE_MS  (CONFIG_EDS_ROE_SCHEDULER_RATE_MS)
#endif
#ifndef EDS_ROE_SCHEDULER_RATE_MS
#define EDS_ROE_SCHEDULER_RATE_MS  (10U)
#endif

/** Longest STRT positive response sent (roe.max_strt_response): one
 *  classic CAN single frame. A longer one is sent as 7F <sid> 14. */
#if !defined(EDS_ROE_MAX_STRT_RESPONSE) && defined(CONFIG_EDS_ROE_MAX_STRT_RESPONSE)
#define EDS_ROE_MAX_STRT_RESPONSE  (CONFIG_EDS_ROE_MAX_STRT_RESPONSE)
#endif
#ifndef EDS_ROE_MAX_STRT_RESPONSE
#define EDS_ROE_MAX_STRT_RESPONSE  (7U)
#endif

/** MaxNumberOfStoredDTCStatusChangedEvents per client (roe.fifo_depth). */
#if !defined(EDS_ROE_FIFO_DEPTH) && defined(CONFIG_EDS_ROE_FIFO_DEPTH)
#define EDS_ROE_FIFO_DEPTH  (CONFIG_EDS_ROE_FIFO_DEPTH)
#endif
#ifndef EDS_ROE_FIFO_DEPTH
#define EDS_ROE_FIFO_DEPTH         (8U)
#endif

/** Longest STRT the server stores; a longer one is refused with NRC 0x31. */
#define EDS_ROE_STRT_MAX_LEN       (6U)

#if (EDS_ROE_MAX_CLIENTS < 1U) || (EDS_ROE_MAX_CLIENTS > 8U)
#error "EDS_ROE_MAX_CLIENTS must be 1..8"
#endif
#if (EDS_ROE_FIFO_DEPTH < 1U) || (EDS_ROE_FIFO_DEPTH > 255U)
#error "EDS_ROE_FIFO_DEPTH must be 1..255"
#endif
#if (EDS_ROE_SCHEDULER_RATE_MS < 1U)
#error "EDS_ROE_SCHEDULER_RATE_MS must be at least 1"
#endif
#if (EDS_ROE_MAX_STRT_RESPONSE < 3U) || (EDS_ROE_MAX_STRT_RESPONSE > 16U)
#error "EDS_ROE_MAX_STRT_RESPONSE must be 3..16"
#endif

/* --------------------------------------------------------------------------
 * Protocol values (ISO 14229-1:2026 §9.9, Tables 138, 139, 144)
 * -------------------------------------------------------------------------- */

#define UDS_ROE_EVENT_STOP              (0x00U)
#define UDS_ROE_EVENT_ON_DTC_CHANGE     (0x01U)
#define UDS_ROE_EVENT_REPORT_ACTIVATED  (0x04U)
#define UDS_ROE_EVENT_START             (0x05U)
#define UDS_ROE_EVENT_CLEAR             (0x06U)
#define UDS_ROE_EVENT_TYPE_MASK         (0x3FU)  /* bits 0-5                 */
#define UDS_ROE_STORE_EVENT_BIT         (0x40U)  /* bit 6, storageState      */
#define UDS_ROE_WINDOW_INFINITE         (0x02U)  /* eventWindowTime          */
#define UDS_ROE_OVERFLOW_EVENTS         (0xFFU)  /* numberOfIdentifiedEvents */

/* --------------------------------------------------------------------------
 * API: server side (service_0x86.c, uds_server.c)
 * -------------------------------------------------------------------------- */

/** @brief Every logic removed, every state stopped. uds_server_init() calls it. */
void uds_roe_init(void);

/** @brief The server STRTs run on (uds_server_init() binds it). */
void uds_roe_bind_server(uds_server_ctx_t *srv);

/** @brief True if source src supports ROE (EDS_ROE_CLIENT_MASK, a logic slot). */
bool uds_roe_client_supported(uint8_t src);

/**
 * @brief setupResponseOnEvent for onDTCStatusChange: replaces src's logic.
 *        The state is left as it is (Figure 13 key a). The FIFO is emptied.
 * @return UDS_STATUS_OK; ERR_INVALID_PARAM for an unsupported source, a NULL
 *         or too long STRT (the service has checked these already).
 */
uds_status_t uds_roe_setup(uint8_t src, uint8_t mask, const uint8_t *strt, uint8_t strt_len);

/** @brief startResponseOnEvent: src's state started, set up or not (Table 139 0x05). */
void uds_roe_start(uint8_t src);

/** @brief stopResponseOnEvent: src's state stopped, its logic kept. */
void uds_roe_stop(uint8_t src);

/** @brief clearResponseOnEvent: src's logic removed, its state left as it is. */
void uds_roe_clear(uint8_t src);

/**
 * @brief reportActivatedEvents: src's logic, if it is set up and started.
 * @param[out] out_mask, out_strt (EDS_ROE_STRT_MAX_LEN bytes), out_len.
 * @return true if there is one (numberOfActivatedEvents 1), false if none.
 */
bool uds_roe_get_activated(uint8_t src, uint8_t *out_mask, uint8_t *out_strt,
                           uint8_t *out_len);

/**
 * @brief [EDS#828] True if src's logic is set up and started: an event can
 *        become due for it. Takes the DTC lock, so a producer's thread may
 *        call it (doip_server.c shortens its idle wait while it is true).
 */
bool uds_roe_is_started(uint8_t src);

/** @brief Rule e: a DiagnosticSessionControl into a non-default session. */
void uds_roe_on_non_default_session(void);

/** @brief Rule e: the session is back to default (10 01, S3, a disconnect). */
void uds_roe_on_default_session(void);

/* --------------------------------------------------------------------------
 * API: trigger (config/dtc_database.c)
 * -------------------------------------------------------------------------- */

/**
 * @brief A status write on DTC table index `index`, old -> new. Call inside
 *        the DTC lock, from the application's status writes only.
 */
void uds_roe_note_dtc(uint16_t index, uint8_t old_status, uint8_t new_status);

/* --------------------------------------------------------------------------
 * API: scheduler and frames (the server's thread)
 * -------------------------------------------------------------------------- */

/** @brief One millisecond: runs uds_roe_tick() every EDS_ROE_SCHEDULER_RATE_MS. */
void uds_roe_tick_1ms(void);

/** @brief One scheduler pass (see the file header). */
void uds_roe_tick(void);

/**
 * @brief The next due event frame, of any client, built into out_frame.
 * @return UDS_STATUS_OK with out_frame filled; ERR_NOT_FOUND if none is due
 *         (or a response-pending job is running); ERR_NULL_PTR.
 */
uds_status_t uds_roe_pop_due(uds_msg_buf_t *out_frame);

/**
 * @brief uds_roe_pop_due(), and the source whose logic the frame is for: the
 *        caller sends it only to that client.
 */
uds_status_t uds_roe_pop_due_src(uds_msg_buf_t *out_frame, uint8_t *out_src);

/** Longest event frame: the overflow response C6 01 FF 02 <mask> <STRT>
 *  (11 B), or a handler STRT's positive response, capped at
 *  EDS_ROE_MAX_STRT_RESPONSE, if that is longer. 19 0D / 19 0E are 7 B. */
#if (EDS_ROE_MAX_STRT_RESPONSE > (5U + EDS_ROE_STRT_MAX_LEN))
#define UDS_ROE_EVENT_MAX_LEN      (EDS_ROE_MAX_STRT_RESPONSE)
#else
#define UDS_ROE_EVENT_MAX_LEN      (5U + EDS_ROE_STRT_MAX_LEN)
#endif

/**
 * @brief [EDS#828] uds_roe_pop_due() for a single-loop integration, into a
 *        small buffer of the caller's: the frame is built in the bound
 *        server's tx_buf, which the server writes only while a
 *        response-pending job runs (and no event is built then), and copied
 *        out. The caller sends from its copy, so ISO-TP may keep the pointer
 *        for a multi-frame event (up to UDS_ROE_EVENT_MAX_LEN bytes).
 *        Not for the executor: it routes events with uds_roe_pop_due_src().
 * @param[out] out     at least `cap` bytes.
 * @param[in]  cap     size of out; UDS_ROE_EVENT_MAX_LEN always fits.
 * @param[out] out_len the frame's length.
 * @return UDS_STATUS_OK; ERR_NOT_FOUND if none is due; ERR_NULL_PTR;
 *         ERR_NOT_INITIALIZED with no bound server; ERR_BUFFER_OVERFLOW if
 *         the frame is longer than cap (it is dropped).
 */
uds_status_t uds_roe_pop_due_copy(uint8_t *out, uint16_t cap, uint16_t *out_len);

#if defined(EDS_TEST_HOOKS)   /* test-only, absent from a production build */
/** Test only: the FIFO length of src's logic. */
uint8_t uds_roe_test_fifo_count(uint8_t src);
#endif

#ifdef __cplusplus
}
#endif

#endif /* EDS_ROE_ENABLED */

#endif /* UDS_ROE_H */
