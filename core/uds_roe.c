// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_roe.c
 *
 * PURPOSE: [EDS#828] SID 0x86 ResponseOnEvent (onDTCStatusChange): event
 *          logics, trigger, scheduler and event frames. See uds_roe.h.
 *          Empty unless EDS_ROE_ENABLED (CONFIG_EDS_ROE).
 *
 * SAFETY  : No malloc. No recursion. Every loop is bounded by
 *           EDS_ROE_MAX_CLIENTS or EDS_ROE_FIFO_DEPTH. State shared with the
 *           trigger is changed only inside the DTC lock.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "uds_roe.h"

#if EDS_ROE_ENABLED

#include "dtc_database.h"

#include <stddef.h>
#include <string.h>

/* The status bits this ECU maintains, as 0x19 reports them (service_0x19.c). */
#if !defined(UDS_DTC_STATUS_AVAILABILITY_MASK) && defined(CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK)
#define UDS_DTC_STATUS_AVAILABILITY_MASK  (CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK)
#endif
#ifndef UDS_DTC_STATUS_AVAILABILITY_MASK
#define UDS_DTC_STATUS_AVAILABILITY_MASK  (0xFFU)
#endif

/* 19 0D / 19 0E and the masks that make them name the DTC that changed
 * (ISO 14229-1:2026 §9.9.2.2.2). */
#define ROE_SUBFN_MOST_RECENT_TEST_FAILED  (0x0DU)
#define ROE_SUBFN_MOST_RECENT_CONFIRMED    (0x0EU)
#define ROE_MASK_TEST_FAILED               (0x01U)
#define ROE_MASK_CONFIRMED                 (0x08U)
#define ROE_DTC_EVENT_LEN                  (7U)    /* 59 sub avail DTC(3) status */

/* What a logic owes the scheduler's next frame. */
#define ROE_DUE_NONE      (0U)
#define ROE_DUE_EVENT     (1U)
#define ROE_DUE_OVERFLOW  (2U)

/* One queued DTC change: table index (2 B) and old masked status (1 B). */
typedef struct roe_entry {
    uint8_t index_hi;
    uint8_t index_lo;
    uint8_t old_masked;
} roe_entry_t;

/* One client's event logic (Figures 12, 13). */
typedef struct roe_logic {
    bool        setup;                  /* the logic exists (setup, not clear) */
    bool        active;                 /* the state: started                  */
    bool        was_active_in_default;  /* rule e: restart on return to default */
    bool        overflow;               /* the FIFO was full                   */
    uint8_t     mask;                   /* DTCStatusMask                       */
    uint8_t     strt_len;
    uint8_t     strt[EDS_ROE_STRT_MAX_LEN];
    uint8_t     head;
    uint8_t     count;
    roe_entry_t fifo[EDS_ROE_FIFO_DEPTH];
    uint8_t     due;                    /* ROE_DUE_*                           */
    uint8_t     due_status;             /* the sampled status (ROE_DUE_EVENT)  */
    uint32_t    due_code;               /* the DTC (ROE_DUE_EVENT)             */
} roe_logic_t;

/* A due frame, copied out of the lock. */
typedef struct roe_due_copy {
    uint8_t  src;
    uint8_t  kind;
    uint8_t  mask;
    uint8_t  strt_len;
    uint8_t  strt[EDS_ROE_STRT_MAX_LEN];
    uint8_t  status;
    uint32_t code;
} roe_due_copy_t;

static roe_logic_t       s_logic[EDS_ROE_MAX_CLIENTS];
static uds_server_ctx_t *s_srv;
static bool              s_paused;    /* a DSC into non-default stopped the logics */
static uint32_t          s_tick_ms;
static uint8_t           s_rr;        /* next client pop_due looks at first        */

/* --------------------------------------------------------------------------
 * Internal helpers (the caller holds the DTC lock where it says so)
 * -------------------------------------------------------------------------- */

static void s_fifo_reset(roe_logic_t *l)
{
    l->head     = (uint8_t)0U;
    l->count    = (uint8_t)0U;
    l->overflow = false;
    l->due      = (uint8_t)ROE_DUE_NONE;
}

static uint16_t s_entry_index(const roe_entry_t *e)
{
    return (uint16_t)(((uint16_t)e->index_hi << 8U) | (uint16_t)e->index_lo);
}

/* True if `index` is already queued in l (lock held). */
static bool s_fifo_has(const roe_logic_t *l, uint16_t index)
{
    uint8_t k;
    uint8_t pos;
    bool    found = false;

    for (k = (uint8_t)0U; (k < l->count) && !found; k++) {
        pos = (uint8_t)((uint8_t)(l->head + k) % (uint8_t)EDS_ROE_FIFO_DEPTH);
        found = (s_entry_index(&l->fifo[pos]) == index);
    }
    return found;
}

/* Queue one change, or set the overflow flag (lock held). */
static void s_fifo_push(roe_logic_t *l, uint16_t index, uint8_t old_masked)
{
    uint8_t pos;

    if (!s_fifo_has(l, index)) {
        if (l->count < (uint8_t)EDS_ROE_FIFO_DEPTH) {
            pos = (uint8_t)((uint8_t)(l->head + l->count) % (uint8_t)EDS_ROE_FIFO_DEPTH);
            l->fifo[pos].index_hi   = (uint8_t)(index >> 8U);
            l->fifo[pos].index_lo   = (uint8_t)(index & 0xFFU);
            l->fifo[pos].old_masked = old_masked;
            l->count++;
        } else {
            l->overflow = true;
        }
    }
}

/* One client's scheduler pass (lock held). */
static void s_tick_one(roe_logic_t *l)
{
    roe_entry_t  e;
    uint32_t     code = 0U;
    uint8_t      status = (uint8_t)0U;
    uds_status_t rc;

    if (l->overflow) {
        /* Rule j: the intermediate response, then nothing else this tick. */
        s_fifo_reset(l);
        l->due = (uint8_t)ROE_DUE_OVERFLOW;
    } else {
        while ((l->count > (uint8_t)0U) && (l->due == (uint8_t)ROE_DUE_NONE)) {
            e       = l->fifo[l->head];
            l->head = (uint8_t)((uint8_t)(l->head + 1U) % (uint8_t)EDS_ROE_FIFO_DEPTH);
            l->count--;
            rc = dtc_database_get_by_index_locked(s_entry_index(&e), &code, &status);
            if ((rc == UDS_STATUS_OK) &&
                ((uint8_t)(status & l->mask) != e.old_masked)) {
                l->due        = (uint8_t)ROE_DUE_EVENT;
                l->due_code   = code;
                l->due_status = status;
            }
            /* else: gone, or back to its old masked status: not an event. */
        }
    }
}

/* Take the next due frame's data out of the lock. */
static bool s_take_due(roe_due_copy_t *out)
{
    uint8_t      k;
    uint8_t      i;
    bool         found = false;
    roe_logic_t *l;

    dtc_database_lock();
    for (k = (uint8_t)0U; (k < (uint8_t)EDS_ROE_MAX_CLIENTS) && !found; k++) {
        i = (uint8_t)((uint8_t)(s_rr + k) % (uint8_t)EDS_ROE_MAX_CLIENTS);
        l = &s_logic[i];
        if (l->due != (uint8_t)ROE_DUE_NONE) {
            out->src      = i;
            out->kind     = l->due;
            out->mask     = l->mask;
            out->strt_len = l->strt_len;
            (void)memcpy(out->strt, l->strt, (size_t)EDS_ROE_STRT_MAX_LEN);
            out->status   = l->due_status;
            out->code     = l->due_code;
            l->due = (uint8_t)ROE_DUE_NONE;
            s_rr   = (uint8_t)((uint8_t)(i + 1U) % (uint8_t)EDS_ROE_MAX_CLIENTS);
            found  = true;
        }
    }
    dtc_database_unlock();
    return found;
}

/* C6 01 FF 02 <mask> <STRT> (§9.9.1 rule j, Table 145). */
static void s_build_overflow(const roe_due_copy_t *d, uds_msg_buf_t *out)
{
    out->data[0] = (uint8_t)((uint8_t)UDS_SID_RESPONSE_ON_EVENT + (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
    out->data[1] = (uint8_t)UDS_ROE_EVENT_ON_DTC_CHANGE;
    out->data[2] = (uint8_t)UDS_ROE_OVERFLOW_EVENTS;
    out->data[3] = (uint8_t)UDS_ROE_WINDOW_INFINITE;
    out->data[4] = d->mask;
    (void)memcpy(&out->data[5], d->strt, (size_t)d->strt_len);
    out->length  = (uint16_t)(5U + (uint16_t)d->strt_len);
}

/* True for 19 0D with mask 0x01 or 19 0E with mask 0x08. */
static bool s_names_changed_dtc(const roe_due_copy_t *d)
{
    bool names = false;

    if ((d->strt_len == (uint8_t)2U) && (d->strt[0] == (uint8_t)UDS_SID_READ_DTC_INFO)) {
        names = ((d->strt[1] == (uint8_t)ROE_SUBFN_MOST_RECENT_TEST_FAILED) &&
                 (d->mask == (uint8_t)ROE_MASK_TEST_FAILED)) ||
                ((d->strt[1] == (uint8_t)ROE_SUBFN_MOST_RECENT_CONFIRMED) &&
                 (d->mask == (uint8_t)ROE_MASK_CONFIRMED));
    }
    return names;
}

/* 59 0D|0E <availability mask> <DTC 3 B> <status> for the DTC that changed. */
static void s_build_dtc_event(const roe_due_copy_t *d, uds_msg_buf_t *out)
{
    out->data[0] = (uint8_t)((uint8_t)UDS_SID_READ_DTC_INFO +
                             (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
    out->data[1] = d->strt[1];
    out->data[2] = (uint8_t)UDS_DTC_STATUS_AVAILABILITY_MASK;
    out->data[3] = (uint8_t)((d->code >> 16U) & 0xFFU);
    out->data[4] = (uint8_t)((d->code >> 8U) & 0xFFU);
    out->data[5] = (uint8_t)(d->code & 0xFFU);
    out->data[6] = d->status;
    out->length  = (uint16_t)ROE_DTC_EVENT_LEN;
}

/* Any other STRT, by its own handler; the request goes in the server's
 * rx_buf, which nothing else uses. False if nothing can be sent. */
static bool s_build_strt(const roe_due_copy_t *d, uds_msg_buf_t *out)
{
    bool ok = false;

    if (s_srv != NULL) {
        (void)memcpy(s_srv->rx_buf.data, d->strt, (size_t)d->strt_len);
        s_srv->rx_buf.length = (uint16_t)d->strt_len;
        out->length = (uint16_t)0U;
        ok = (uds_server_run_event_strt(s_srv, &s_srv->rx_buf, out, d->src) == UDS_STATUS_OK) &&
             (out->length > (uint16_t)0U);
    }
    return ok;
}

/* The event's STRT response, capped at EDS_ROE_MAX_STRT_RESPONSE. */
static bool s_build_event(const roe_due_copy_t *d, uds_msg_buf_t *out)
{
    bool ok = true;

    if (s_names_changed_dtc(d)) {
        s_build_dtc_event(d, out);
    } else {
        ok = s_build_strt(d, out);
    }
    if (ok && (out->data[0] != (uint8_t)UDS_SID_NEGATIVE_RESPONSE) &&
        (out->length > (uint16_t)EDS_ROE_MAX_STRT_RESPONSE)) {
        out->data[0] = (uint8_t)UDS_SID_NEGATIVE_RESPONSE;
        out->data[1] = d->strt[0];
        out->data[2] = (uint8_t)UDS_NRC_RESPONSE_TOO_LONG;
        out->length  = (uint16_t)3U;
    }
    return ok;
}

static roe_logic_t *s_logic_of(uint8_t src)
{
    return uds_roe_client_supported(src) ? &s_logic[src] : NULL;
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

void uds_roe_init(void)
{
    dtc_database_lock();
    (void)memset(s_logic, 0, sizeof(s_logic));
    s_paused  = false;
    s_tick_ms = 0U;
    s_rr      = (uint8_t)0U;
    dtc_database_unlock();
}

void uds_roe_bind_server(uds_server_ctx_t *srv)
{
    s_srv = srv;
}

bool uds_roe_client_supported(uint8_t src)
{
    return (src < (uint8_t)EDS_ROE_MAX_CLIENTS) &&
           (((uint32_t)EDS_ROE_CLIENT_MASK & ((uint32_t)1U << src)) != 0U);
}

uds_status_t uds_roe_setup(uint8_t src, uint8_t mask, const uint8_t *strt, uint8_t strt_len)
{
    uds_status_t status = UDS_STATUS_OK;
    roe_logic_t *l = s_logic_of(src);

    if ((l == NULL) || (strt == NULL) || (strt_len == (uint8_t)0U) ||
        (strt_len > (uint8_t)EDS_ROE_STRT_MAX_LEN)) {
        status = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        dtc_database_lock();
        l->setup    = true;
        l->mask     = mask;
        l->strt_len = strt_len;
        (void)memset(l->strt, 0, sizeof(l->strt));
        (void)memcpy(l->strt, strt, (size_t)strt_len);
        s_fifo_reset(l);
        dtc_database_unlock();
    }
    return status;
}

void uds_roe_start(uint8_t src)
{
    roe_logic_t *l = s_logic_of(src);

    if (l != NULL) {
        dtc_database_lock();
        l->active = true;
        s_fifo_reset(l);
        dtc_database_unlock();
    }
}

void uds_roe_stop(uint8_t src)
{
    roe_logic_t *l = s_logic_of(src);

    if (l != NULL) {
        dtc_database_lock();
        l->active                = false;
        l->was_active_in_default = false;   /* stopped by its client: stays stopped */
        s_fifo_reset(l);
        dtc_database_unlock();
    }
}

void uds_roe_clear(uint8_t src)
{
    roe_logic_t *l = s_logic_of(src);

    if (l != NULL) {
        dtc_database_lock();
        l->setup = false;
        s_fifo_reset(l);
        dtc_database_unlock();
    }
}

bool uds_roe_get_activated(uint8_t src, uint8_t *out_mask, uint8_t *out_strt,
                           uint8_t *out_len)
{
    bool         found = false;
    roe_logic_t *l = s_logic_of(src);

    if ((l != NULL) && (out_mask != NULL) && (out_strt != NULL) && (out_len != NULL)) {
        dtc_database_lock();
        if (l->setup && l->active) {
            *out_mask = l->mask;
            *out_len  = l->strt_len;
            (void)memcpy(out_strt, l->strt, (size_t)l->strt_len);
            found = true;
        }
        dtc_database_unlock();
    }
    return found;
}

bool uds_roe_is_started(uint8_t src)
{
    bool         started = false;
    roe_logic_t *l       = s_logic_of(src);

    if (l != NULL) {
        dtc_database_lock();
        started = l->setup && l->active;
        dtc_database_unlock();
    }
    return started;
}

void uds_roe_on_non_default_session(void)
{
    uint8_t i;

    dtc_database_lock();
    for (i = (uint8_t)0U; i < (uint8_t)EDS_ROE_MAX_CLIENTS; i++) {
        if (s_logic[i].active) {
            if (!s_paused) {
                s_logic[i].was_active_in_default = true;   /* left default started */
            }
            s_logic[i].active = false;
            s_fifo_reset(&s_logic[i]);
        }
    }
    s_paused = true;
    dtc_database_unlock();
}

void uds_roe_on_default_session(void)
{
    uint8_t i;

    dtc_database_lock();
    if (s_paused) {
        for (i = (uint8_t)0U; i < (uint8_t)EDS_ROE_MAX_CLIENTS; i++) {
            s_logic[i].active                = s_logic[i].was_active_in_default;
            s_logic[i].was_active_in_default = false;
            s_fifo_reset(&s_logic[i]);
        }
        s_paused = false;
    }
    dtc_database_unlock();
}

void uds_roe_note_dtc(uint16_t index, uint8_t old_status, uint8_t new_status)
{
    uint8_t      i;
    roe_logic_t *l;

    for (i = (uint8_t)0U; i < (uint8_t)EDS_ROE_MAX_CLIENTS; i++) {
        l = &s_logic[i];
        if (l->setup && l->active &&
            ((uint8_t)((uint8_t)(old_status ^ new_status) & l->mask) != (uint8_t)0U)) {
            s_fifo_push(l, index, (uint8_t)(old_status & l->mask));
        }
    }
}

void uds_roe_tick_1ms(void)
{
    s_tick_ms++;
    if (s_tick_ms >= (uint32_t)EDS_ROE_SCHEDULER_RATE_MS) {
        s_tick_ms = 0U;
        uds_roe_tick();
    }
}

void uds_roe_tick(void)
{
    uint8_t i;

    dtc_database_lock();
    for (i = (uint8_t)0U; i < (uint8_t)EDS_ROE_MAX_CLIENTS; i++) {
        if (s_logic[i].setup && s_logic[i].active &&
            (s_logic[i].due == (uint8_t)ROE_DUE_NONE)) {
            s_tick_one(&s_logic[i]);
        }
    }
    dtc_database_unlock();
}

uds_status_t uds_roe_pop_due_src(uds_msg_buf_t *out_frame, uint8_t *out_src)
{
    uds_status_t   status = UDS_STATUS_ERR_NOT_FOUND;
    roe_due_copy_t d;
    bool           built;

    if ((out_frame == NULL) || (out_src == NULL)) {
        status = UDS_STATUS_ERR_NULL_PTR;
    } else if ((s_srv != NULL) && s_srv->pending.active) {
        /* Rule b: a response-pending job is still in progress. */
    } else if (s_take_due(&d)) {
        if (d.kind == (uint8_t)ROE_DUE_OVERFLOW) {
            s_build_overflow(&d, out_frame);
            built = true;
        } else {
            built = s_build_event(&d, out_frame);
        }
        if (built) {
            *out_src = d.src;
            status   = UDS_STATUS_OK;
        }
    } else {
        /* nothing due */
    }
    return status;
}

uds_status_t uds_roe_pop_due(uds_msg_buf_t *out_frame)
{
    uint8_t src = (uint8_t)0U;

    return uds_roe_pop_due_src(out_frame, &src);
}

uds_status_t uds_roe_pop_due_copy(uint8_t *out, uint16_t cap, uint16_t *out_len)
{
    uds_status_t   status;
    uds_msg_buf_t *scratch;

    if ((out == NULL) || (out_len == NULL)) {
        status = UDS_STATUS_ERR_NULL_PTR;
    } else if (s_srv == NULL) {
        status = UDS_STATUS_ERR_NOT_INITIALIZED;
    } else {
        /* tx_buf is free: uds_roe_pop_due_src() builds nothing while
         * pending.active, the only time the server writes it. */
        scratch = &s_srv->tx_buf;
        status  = uds_roe_pop_due(scratch);
        if (status == UDS_STATUS_OK) {
            if (scratch->length > cap) {
                status = UDS_STATUS_ERR_BUFFER_OVERFLOW;
            } else {
                (void)memcpy(out, scratch->data, (size_t)scratch->length);
                *out_len = scratch->length;
            }
            scratch->length = (uint16_t)0U;
        }
    }
    return status;
}

#if defined(EDS_TEST_HOOKS)
uint8_t uds_roe_test_fifo_count(uint8_t src)
{
    uint8_t      n = (uint8_t)0U;
    roe_logic_t *l = s_logic_of(src);

    if (l != NULL) {
        dtc_database_lock();
        n = l->count;
        dtc_database_unlock();
    }
    return n;
}
#endif

#endif /* EDS_ROE_ENABLED */
