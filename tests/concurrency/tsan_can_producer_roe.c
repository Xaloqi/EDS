// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — host concurrency test (ThreadSanitizer job, one thread)
 * FILE: tests/concurrency/tsan_can_producer_roe.c
 * MODULE UNDER TEST: examples/dual_transport_ecu/src/can_producer.c, with
 *   SID 0x86 ResponseOnEvent (EDS#828)
 * TSAN_CFLAGS: -DEDS_ROE_ENABLED=1
 *
 * PURPOSE: The CAN producer's side of an event, deterministically (the test
 *   steps the producer and the executor, and plays the tester):
 *     1. Rule b (ISO 14229-1:2026 §9.9.1): an event due while a multi-frame
 *        request is being received waits; the request is answered first,
 *        then the event goes out.
 *     2. An event held longer than EDS_EXEC_EVENT_TTL_MS by a reception is
 *        dropped and counted, not sent late.
 *     3. A multi-frame event (the overflow event C6 01 FF 02 01 22 F1 90 is
 *        8 bytes: FF + CF on classic CAN) is sent from the producer's copy:
 *        the CF carries the right bytes after the executor has moved on.
 *   Prints "tsan_can_producer_roe: ... ok" and exits 0, or names the check.
 *
 * CI: the concurrency-tsan job (EDS#197 J1).
 * =============================================================================
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "uds_exec.h"
#include "uds_roe.h"
#include "isotp.h"
#include "can_transport.h"
#include "services.h"
#include "dtc_database.h"
#include "did_database.h"
#include "nvm_store.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_periodic.h"
/* The example's CAN producer itself (run_tsan.sh builds one file). */
#include "../../examples/dual_transport_ecu/src/can_producer.c"

#if !EDS_ROE_ENABLED
#error "tsan_can_producer_roe needs -DEDS_ROE_ENABLED=1 (TSAN_CFLAGS)"
#endif

extern void dtc_database_test_reset(void);

#define CAN_RX_ID   (0x7E0U)
#define CAN_FUNC_ID (0x7DFU)
#define CAN_TX_ID   (0x7E8U)
#define CAN_PER_ID  (0x5E8U)
#define SRC_CAN     (0U)
#define N_DTC       (10U)

static int g_fail;
#define CHECK(c, what) \
    do { if (!(c)) { printf("FAIL: %s (line %d)\n", (what), __LINE__); g_fail = 1; } } while (0)

static uint32_t g_now = 1000U;
static uint32_t f_now(void)   { return g_now; }
static void     f_enter(void) { }
static void     f_exit(void)  { }

/* ---- mock CAN bus ------------------------------------------------------- */

static uds_can_frame_t s_rxq[8];
static uint32_t        s_rxq_n;
static uds_can_frame_t s_tx[64];
static uint32_t        s_tx_n;

static void bus_send(uint32_t id, const uint8_t *d, uint8_t n)
{
    uds_can_frame_t *f = &s_rxq[s_rxq_n++];

    (void)memset(f, 0, sizeof(*f));
    f->id  = id;
    f->dlc = 8U;
    (void)memcpy(f->data, d, n);
}

static uds_status_t m_tx(can_transport_t *self, const uds_can_frame_t *f)
{
    (void)self;
    if (s_tx_n < 64U) {
        s_tx[s_tx_n++] = *f;
    }
    return UDS_STATUS_OK;
}

static uds_status_t m_rx(can_transport_t *self, uds_can_frame_t *out, bool *ready)
{
    uint32_t i;

    (void)self;
    *ready = (s_rxq_n > 0U);
    if (*ready) {
        *out = s_rxq[0];
        for (i = 1U; i < s_rxq_n; i++) {
            s_rxq[i - 1U] = s_rxq[i];
        }
        s_rxq_n--;
    }
    return UDS_STATUS_OK;
}

static uds_status_t m_status(can_transport_t *self, bool *bus_off)
{
    (void)self;
    *bus_off = false;
    return UDS_STATUS_OK;
}

static const can_transport_ops_t k_ops = { .transmit = m_tx, .receive = m_rx, .get_status = m_status };
static can_transport_t g_can = { .ops = &k_ops, .platform = NULL, .ready = true };

/* ---- server: real 0x10/0x19/0x22/0x3E/0x86 ------------------------------ */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uds_exec_t         g_ex;
static isotp_ctx_t        g_tp;
static can_producer_t     g_p;

/* 0xF190: 22 F1 90 -> 62 F1 90 41 42 43 44 (7 bytes, at the STRT cap). */
static uds_status_t read_f190(uint8_t *buf, uint16_t len, uint16_t *out)
{
    (void)len;
    buf[0] = 0x41U; buf[1] = 0x42U; buf[2] = 0x43U; buf[3] = 0x44U;
    *out = 4U;
    return UDS_STATUS_OK;
}

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l; (void)b; (void)n; *o = 0U; return UDS_STATUS_OK;
}
static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl; return false;
}

static const uds_service_entry_t k_table[] = {
    { 0x10U, uds_service_0x10_handler, true  },
    { 0x19U, uds_service_0x19_handler, true  },
    { 0x22U, uds_service_0x22_handler, true  },
    { 0x3EU, uds_service_0x3E_handler, true  },
    { 0x86U, uds_service_0x86_handler, true  },
};
static const uds_access_entry_t k_acl[] = {
    { 0x10U, UDS_ACL_SESSION_ALL, 0U, false },
    { 0x19U, UDS_ACL_SESSION_ALL, 0U, false },
    { 0x22U, UDS_ACL_SESSION_ALL, 0U, false },
    { 0x3EU, UDS_ACL_SESSION_ALL, 0U, false },
    { 0x86U, UDS_ACL_SESSION_ALL, 0U, false },
};

static void setup(void)
{
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 100U, .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms = 50U, .p2_star_server_max_ms = 5000U,
        .session_ctx = &g_sess, .security_ctx = &g_sec,
        .service_table = k_table, .service_table_count = 5U,
        .access_table = k_acl, .access_table_count = 5U,
    };
    static const uds_exec_producer_cfg_t prod = { .src = SRC_CAN, .periodic_tx = true };
    const uds_exec_cfg_t ec = {
        .srv = &g_srv, .now_ms = f_now, .enter = f_enter, .exit = f_exit,
        .producers = &prod, .producer_count = 1U,
    };
    const isotp_cfg_t tc = {
        .rx_can_id = CAN_RX_ID, .tx_can_id = CAN_TX_ID, .functional_rx_can_id = CAN_FUNC_ID,
        .periodic_tx_can_id = CAN_PER_ID, .block_size = 0U, .stmin_ms = 0U, .can = &g_can,
    };
    static const did_entry_t f190 = {
        .did_id = 0xF190U, .access_flags = (uint8_t)DID_ACCESS_READ,
        .min_session = (uint8_t)UDS_SESSION_DEFAULT, .data_length = 4U,
        .read_cb = read_f190, .description = "test F190",
    };
    uint32_t i;

    nvm_mock_reset();
    (void)did_database_init();
    (void)did_database_register(&f190);
    dtc_database_test_reset();
    (void)dtc_database_init();
    for (i = 0U; i < N_DTC; i++) {
        (void)dtc_database_register(0xC00100UL + (i << 8), 0x00U, "D");
    }
    (void)uds_session_init(&g_sess, 5000U);
    (void)uds_security_init(&g_sec, &sc);
    (void)uds_server_init(&g_srv, &svc);
    (void)uds_periodic_init();
    uds_periodic_set_tx_can_id(CAN_PER_ID);
    (void)isotp_init(&g_tp, &tc);
    (void)uds_exec_init(&g_ex, &ec);
    can_producer_init(&g_p, &g_ex, SRC_CAN, &g_tp, &g_can);
}

/* One ms: the executor, then the producer. */
static void step_ms(uint32_t n)
{
    while (n > 0U) {
        g_now++;
        (void)uds_exec_run_once(&g_ex);
        can_producer_step(&g_p);
        n--;
    }
}

static bool tx_is(uint32_t i, uint32_t id, const uint8_t *d, uint8_t n)
{
    return (i < s_tx_n) && (s_tx[i].id == id) && (memcmp(s_tx[i].data, d, n) == 0);
}

/* Index of the first frame from `from` whose first two bytes are b0 b1, or s_tx_n. */
static uint32_t find_tx(uint32_t from, uint8_t b0, uint8_t b1)
{
    uint32_t i;

    for (i = from; i < s_tx_n; i++) {
        if ((s_tx[i].id == CAN_TX_ID) && (s_tx[i].data[0] == b0) && (s_tx[i].data[1] == b1)) {
            return i;
        }
    }
    return s_tx_n;
}

static void tester_sf(const uint8_t *sf, uint8_t n)
{
    bus_send(CAN_RX_ID, sf, n);
    step_ms(3U);
}

/* 1 + 2: rule b on the CAN producer, and the TTL behind it. */
static void test_event_waits_for_reception(void)
{
    static const uint8_t sf_setup[] = { 0x06U, 0x86U, 0x01U, 0x02U, 0x01U, 0x19U, 0x0DU };
    static const uint8_t sf_start[] = { 0x03U, 0x86U, 0x05U, 0x02U };
    static const uint8_t ff_22[]    = { 0x10U, 0x09U, 0x22U, 0xF1U, 0xA0U, 0xF1U, 0xA1U, 0xF1U };
    static const uint8_t cf_22[]    = { 0x21U, 0xA2U, 0xF1U, 0xA3U };
    static const uint8_t pos_setup[] = { 0x07U, 0xC6U, 0x01U, 0x00U, 0x02U, 0x01U, 0x19U, 0x0DU };
    uds_exec_stats_t st;
    uint32_t base;
    uint32_t resp;
    uint32_t ev;

    tester_sf(sf_setup, 7U);
    CHECK(tx_is(0U, CAN_TX_ID, pos_setup, 8U), "86 01 answered C6 01 00 02 01 19 0D");
    tester_sf(sf_start, 4U);
    base = s_tx_n;

    /* A multi-frame request starts; the event falls due during it. */
    bus_send(CAN_RX_ID, ff_22, 8U);
    step_ms(1U);
    CHECK((s_tx_n == base + 1U) && ((s_tx[base].data[0] & 0xF0U) == 0x30U), "FC for the FF");
    (void)dtc_database_set_status(0xC00100UL, 0x01U);
    step_ms(25U);
    CHECK(s_tx_n == base + 1U, "no event while the request is being received");
    CHECK(uds_exec_push_is_event(&g_ex, SRC_CAN), "the event waits in the mailbox");
    bus_send(CAN_RX_ID, cf_22, 4U);
    step_ms(5U);
    resp = find_tx(base, 0x03U, 0x7FU);
    ev   = find_tx(base, 0x07U, 0x59U);
    CHECK(resp < s_tx_n, "the request answered (7F 22 31)");
    CHECK((ev < s_tx_n) && (ev > resp), "then the event 59 0D");

    /* Held past the TTL: dropped, not sent late. */
    base = s_tx_n;
    bus_send(CAN_RX_ID, ff_22, 8U);
    step_ms(1U);
    (void)dtc_database_set_status(0xC00100UL, 0x00U);
    step_ms((uint32_t)EDS_ROE_SCHEDULER_RATE_MS + (uint32_t)EDS_EXEC_EVENT_TTL_MS + 5U);
    CHECK(!uds_exec_push_is_event(&g_ex, SRC_CAN), "dropped at the TTL");
    bus_send(CAN_RX_ID, cf_22, 4U);
    step_ms(20U);
    CHECK(find_tx(base, 0x07U, 0x59U) == s_tx_n, "never sent late");
    (void)uds_exec_get_stats(&g_ex, &st);
    CHECK((st.event_sent == 1U) && (st.event_dropped == 1U), "1 sent, 1 dropped");

    tester_sf((const uint8_t[]){ 0x03U, 0x86U, 0x06U, 0x02U }, 4U);   /* clear */
}

/* 3: the overflow event is 8 bytes; its CF comes from the producer's copy. */
static void test_multi_frame_event_from_copy(void)
{
    static const uint8_t sf_setup[] = { 0x07U, 0x86U, 0x01U, 0x02U, 0x01U, 0x22U, 0xF1U, 0x90U };
    static const uint8_t ff_pos[]   = { 0x10U, 0x08U, 0xC6U, 0x01U, 0x00U, 0x02U, 0x01U, 0x22U };
    static const uint8_t sf_start[] = { 0x03U, 0x86U, 0x05U, 0x02U };
    static const uint8_t fc_cts[]   = { 0x30U, 0x00U, 0x00U };
    static const uint8_t ff_ovf[]   = { 0x10U, 0x08U, 0xC6U, 0x01U, 0xFFU, 0x02U, 0x01U, 0x22U };
    static const uint8_t cf_ovf[]   = { 0x21U, 0xF1U, 0x90U };
    uint32_t i;
    uint32_t ff;
    uint32_t base;

    base = s_tx_n;
    bus_send(CAN_RX_ID, sf_setup, 8U);
    step_ms(3U);
    ff = find_tx(base, 0x10U, 0x08U);
    CHECK(tx_is(ff, CAN_TX_ID, ff_pos, 8U), "C6 01 00 02 01 22 F1 90: a FF");
    bus_send(CAN_RX_ID, fc_cts, 3U);
    step_ms(3U);
    tester_sf(sf_start, 4U);

    /* Ten DTCs change within one tick: the FIFO (8) overflows. */
    for (i = 0U; i < N_DTC; i++) {
        (void)dtc_database_set_status(0xC00100UL + (i << 8), 0x01U);
    }
    base = s_tx_n;
    for (i = 0U; (i < 40U) && (find_tx(base, 0x10U, 0x08U) == s_tx_n); i++) {
        step_ms(1U);
    }
    ff = find_tx(base, 0x10U, 0x08U);
    CHECK(tx_is(ff, CAN_TX_ID, ff_ovf, 8U), "overflow FF: 10 08 C6 01 FF 02 01 22");
    /* The producer reported the event once ISO-TP had it: the executor
     * moves on, and the next event (62 F1 90 41 42 43 44) is built in the
     * same push buffer while the overflow event's CF still waits for FC. */
    (void)dtc_database_set_status(0xC00100UL, 0x00U);
    step_ms((uint32_t)EDS_ROE_SCHEDULER_RATE_MS + 5U);
    CHECK(uds_exec_push_is_event(&g_ex, SRC_CAN), "the next event waits for ISO-TP");
    bus_send(CAN_RX_ID, fc_cts, 3U);
    step_ms(2U);
    CHECK(tx_is(ff + 1U, CAN_TX_ID, cf_ovf, 3U), "its CF: 21 F1 90, from the copy");
    step_ms(3U);
    CHECK(find_tx(ff + 2U, 0x07U, 0x62U) < s_tx_n, "then 62 F1 90 41 42 43 44");
}

int main(void)
{
    setup();
    test_event_waits_for_reception();
    test_multi_frame_event_from_copy();
    printf("tsan_can_producer_roe: %u frames sent, pushed=%u %s\n",
           (unsigned)s_tx_n, (unsigned)g_p.stats.pushed, g_fail ? "FAILED" : "ok");
    return g_fail;
}
