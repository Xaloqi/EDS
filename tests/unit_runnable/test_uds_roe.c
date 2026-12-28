// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — unit tests
 * FILE: tests/unit_runnable/test_uds_roe.c
 * MODULE UNDER TEST: core/uds_roe.c (EDS#828), through the real server and
 *   DTC database. Built with EDS_ROE_ENABLED=1, EDS_DTC_OPERATION_CYCLE=1
 *   and the snapshot pools (build_tests.sh), so the operation-cycle write
 *   path, aging and the cycle start are all present.
 *
 *   Trigger (ISO 14229-1:2026 §9.9.1, Table 139 0x01):
 *     - a masked change queues one event; an unmasked change none
 *     - one event per DTC, in the order of the changes, one per tick
 *     - a change that comes back within one tick gives none
 *     - FIFO overflow -> C6 01 FF 02 <mask> <STRT>, FIFO emptied
 *     - 0x14, aging, the cycle start, the restore give none
 *     - ControlDTCSetting off gives none
 *   Event frames (§9.9.2.2.2, §4.3):
 *     - 19 0E (mask 0x08) names the changed DTC, not the most recent one
 *     - 19 0D (mask 0x01) the same
 *     - a 0x22 STRT runs its handler; its negative response is sent as it is
 *     - over EDS_ROE_MAX_STRT_RESPONSE -> 7F 19 14
 *     - an event restarts no S3 and counts no request
 *   Sessions (rule e, NOTE 3):
 *     - DSC into extended stops, the return to default restarts
 *     - logic started in extended stays stopped after the return
 *     - a DSC into the active non-default session stops too
 *     - S3 expires while events flow; the logic started in default restarts
 *   Clients (rule d): each client gets only its own events.
 * =============================================================================
 */

#include "unity.h"
#include "uds_roe.h"
#include "dtc_database.h"
#include "dtc_mirror.h"
#include "nvm_store.h"
#include "uds_comm_control.h"
#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_types.h"
#include "dtc_data_store.h"

#include <string.h>
#include <stdint.h>

#if !EDS_ROE_ENABLED || !EDS_DTC_OPERATION_CYCLE
#error "test_uds_roe needs -DEDS_ROE_ENABLED=1 -DEDS_DTC_OPERATION_CYCLE=1 (build_tests.sh)"
#endif

extern void nvm_mock_reset(void);
extern void dtc_database_test_reset(void);
extern void dtc_mirror_test_reset(void);
extern void uds_comm_control_test_reset(void);

#define DTC_A  (0xC00100UL)   /* aging threshold 2 */
#define DTC_B  (0xC00200UL)
#define DTC_C  (0xC00300UL)

#define TF     (0x01U)
#define PEND   (0x04U)
#define CONF   (0x08U)

#define SRC0   (0U)
#define SRC1   (1U)

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uds_msg_buf_t      g_resp;
static uds_msg_buf_t      g_ev;
static uint8_t            g_ev_src;

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l; (void)b;
    *o = (n < 4U) ? n : 4U;
    return UDS_STATUS_OK;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl;
    return true;
}

static void server_init(void)
{
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 100U,
        .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_uds_service_table,
        .service_table_count   = (uint8_t)UDS_SERVICE_TABLE_COUNT,
    };

    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec,  0, sizeof(g_sec));
    memset(&g_srv,  0, sizeof(g_srv));
    uds_session_init(&g_sess, 5000U);
    uds_security_init(&g_sec, &sc);
    uds_server_init(&g_srv, &svc);   /* also uds_roe_init() + bind */
}

void setUp(void)
{
    dtc_data_store_test_reset();
    nvm_mock_reset();
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    (void)nvm_store_init(NULL);
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_init());
    dtc_mirror_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_init());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_A, 0x00U, "A"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_B, 0x00U, "B"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_C, 0x00U, "C"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(DTC_A, 2U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());
    server_init();
    memset(&g_ev, 0, sizeof(g_ev));
}

void tearDown(void) {}

/* -------------------------------------------------------------------------- */

/* A request from src through the server; the response is in g_resp. */
static void req_src(uint8_t src, const uint8_t *b, uint16_t n)
{
    uds_msg_buf_t r;

    memset(&r, 0, sizeof(r));
    memcpy(r.data, b, n);
    r.length = n;
    memset(&g_resp, 0, sizeof(g_resp));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK,
        uds_server_process_request_src(&g_srv, &r, &g_resp, UDS_ADDRESSING_PHYSICAL, src));
}

static bool resp_is(const uint8_t *b, uint16_t n)
{
    return (g_resp.length == n) && (memcmp(g_resp.data, b, n) == 0);
}

static bool ev_is(const uint8_t *b, uint16_t n)
{
    return (g_ev.length == n) && (memcmp(g_ev.data, b, n) == 0);
}

/* Arm src: setup with mask and STRT, then start. */
static void arm(uint8_t src, uint8_t mask, uint8_t s0, uint8_t s1)
{
    const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, mask, s0, s1 };
    const uint8_t start[] = { 0x86U, 0x05U, 0x02U };
    const uint8_t pos[]   = { 0xC6U, 0x05U, 0x00U, 0x02U };

    req_src(src, setup, sizeof(setup));
    TEST_ASSERT_EQUAL_HEX8(0xC6U, g_resp.data[0]);
    req_src(src, start, sizeof(start));
    TEST_ASSERT_TRUE(resp_is(pos, sizeof(pos)));
}

/* One scheduler tick, then the frame due, if any (into g_ev). */
static bool tick_pop(void)
{
    uds_roe_tick();
    memset(&g_ev, 0, sizeof(g_ev));
    return uds_roe_pop_due_src(&g_ev, &g_ev_src) == UDS_STATUS_OK;
}

/* Ticks until nothing more comes; the number of frames. */
static uint32_t drain_events(void)
{
    uint32_t n = 0U;
    uint32_t guard;

    for (guard = 0U; guard < 20U; guard++) {
        if (tick_pop()) {
            n++;
        }
    }
    return n;
}

static void set_status(uint32_t code, uint8_t status)
{
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(code, status));
}

static uint8_t status_of(uint32_t code)
{
    dtc_entry_t e;
    if (dtc_database_get_entry(code, &e) != UDS_STATUS_OK) {
        return 0xEEU;
    }
    return e.status_byte;
}

static uds_session_type_t session(void)
{
    uds_session_type_t s = UDS_SESSION_PROGRAMMING;
    (void)uds_session_get_active(&g_sess, &s);
    return s;
}

static const uint8_t k_10_01[] = { 0x10U, 0x01U };
static const uint8_t k_10_03[] = { 0x10U, 0x03U };
static const uint8_t k_86_04[] = { 0x86U, 0x04U, 0x02U };
static const uint8_t k_86_05[] = { 0x86U, 0x05U, 0x02U };

/* --------------------------------------------------------------------------
 * Trigger
 * -------------------------------------------------------------------------- */

void test_masked_change_sends_one_event_naming_the_dtc(void)
{
    uint8_t expect[] = { 0x59U, 0x0DU, 0xFFU, 0xC0U, 0x01U, 0x00U, 0x00U };

    arm(SRC0, TF, 0x19U, 0x0DU);
    TEST_ASSERT_FALSE(tick_pop());
    set_status(DTC_A, TF);
    TEST_ASSERT_TRUE(tick_pop());
    expect[6] = status_of(DTC_A);
    TEST_ASSERT_TRUE(ev_is(expect, sizeof(expect)));
    TEST_ASSERT_EQUAL_UINT8(SRC0, g_ev_src);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());   /* exactly one */
}

void test_unmasked_change_sends_nothing(void)
{
    arm(SRC0, CONF, 0x19U, 0x0EU);
    set_status(DTC_A, TF);          /* bits 0, 1, 5 change: none is 0x08 */
    TEST_ASSERT_NOT_EQUAL(0U, status_of(DTC_A));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_one_event_per_dtc_in_order_one_per_tick(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_C, TF);
    set_status(DTC_A, TF);
    set_status(DTC_B, TF);
    uds_roe_tick();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_src(&g_ev, &g_ev_src));
    TEST_ASSERT_EQUAL_HEX8(0x03U, g_ev.data[4]);    /* C first */
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_src(&g_ev, &g_ev_src));
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_HEX8(0x01U, g_ev.data[4]);    /* then A */
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_HEX8(0x02U, g_ev.data[4]);    /* then B */
    TEST_ASSERT_FALSE(tick_pop());
}

void test_change_back_within_a_tick_sends_nothing(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);
    set_status(DTC_A, 0U);          /* back before the scheduler sampled it */
    TEST_ASSERT_EQUAL_UINT8(1U, uds_roe_test_fifo_count(SRC0));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    TEST_ASSERT_EQUAL_UINT8(0U, uds_roe_test_fifo_count(SRC0));
    /* A change that stays is seen: set, tick, clear, tick = two events. */
    set_status(DTC_A, TF);
    TEST_ASSERT_TRUE(tick_pop());
    set_status(DTC_A, 0U);
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_HEX8(0x00U, (uint8_t)(g_ev.data[6] & TF));
}

void test_same_dtc_is_queued_once(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);
    set_status(DTC_A, 0U);
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT8(1U, uds_roe_test_fifo_count(SRC0));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_fifo_overflow_sends_the_intermediate_response(void)
{
    static const uint8_t overflow[] = { 0xC6U, 0x01U, 0xFFU, 0x02U, 0x01U, 0x19U, 0x0DU };
    uint32_t i;

    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(0xD00000UL + i, 0U, "x"));
    }
    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);                              /* 1 */
    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {
        set_status(0xD00000UL + i, TF);                 /* 8 more: one too many */
    }
    TEST_ASSERT_EQUAL_UINT8((uint8_t)EDS_ROE_FIFO_DEPTH, uds_roe_test_fifo_count(SRC0));
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_TRUE(ev_is(overflow, sizeof(overflow)));
    TEST_ASSERT_EQUAL_UINT8(0U, uds_roe_test_fifo_count(SRC0));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());       /* the FIFO was emptied */
    set_status(DTC_B, TF);                              /* and works again */
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_0x14_sends_nothing(void)
{
    static const uint8_t clear_all[] = { 0x14U, 0xFFU, 0xFFU, 0xFFU };

    arm(SRC0, 0xFFU, 0x19U, 0x0EU);
    set_status(DTC_A, (uint8_t)(TF | PEND | CONF));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    req_src(SRC0, clear_all, sizeof(clear_all));
    TEST_ASSERT_EQUAL_HEX8(0x54U, g_resp.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x50U, status_of(DTC_A));    /* the masked bits changed */
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());

    /* One DTC (14 C0 01 00: dtc_database_clear_one()) */
    {
        static const uint8_t clear_one[] = { 0x14U, 0xC0U, 0x01U, 0x00U };

        set_status(DTC_A, (uint8_t)(TF | PEND | CONF));
        TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
        req_src(SRC0, clear_one, sizeof(clear_one));
        TEST_ASSERT_EQUAL_HEX8(0x54U, g_resp.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0x50U, status_of(DTC_A));
        TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    }
    /* The application's own clear (dtc_database_clear_all()) */
    set_status(DTC_A, (uint8_t)(TF | PEND | CONF));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_clear_all());
    TEST_ASSERT_EQUAL_HEX8(0x50U, status_of(DTC_A));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_aging_and_the_cycle_start_send_nothing(void)
{
    uint8_t before;
    uint8_t i;

    arm(SRC0, 0xFFU, 0x19U, 0x0EU);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, (uint8_t)(TF | PEND | CONF), 0U));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    for (i = 0U; i < 3U; i++) {
        before = status_of(DTC_A);
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_operation_cycle_start());
        TEST_ASSERT_NOT_EQUAL(before, status_of(DTC_A));   /* the cycle start changed it */
        TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
        before = status_of(DTC_A);
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, 0U, TF));
        if (before != status_of(DTC_A)) {
            TEST_ASSERT_EQUAL_UINT32(1U, drain_events());  /* an application write is one */
        }
    }
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_operation_cycle_start());
    TEST_ASSERT_EQUAL_HEX8(0x00U, (uint8_t)(status_of(DTC_A) & CONF));   /* aged */
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_restore_sends_nothing(void)
{
    arm(SRC0, 0xFFU, 0x19U, 0x0EU);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_restore_status(DTC_B, (uint8_t)(TF | CONF)));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_dtc_setting_off_sends_nothing(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_set_dtc_setting(0x02U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_CONDITIONS_NOT_MET, dtc_database_set_status(DTC_A, TF));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                      dtc_database_update_status(DTC_A, TF, 0U));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_stopped_or_cleared_logic_sends_nothing(void)
{
    static const uint8_t stop[]  = { 0x86U, 0x00U, 0x02U };
    static const uint8_t clear[] = { 0x86U, 0x06U, 0x02U };

    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, stop, sizeof(stop));
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, clear, sizeof(clear));
    set_status(DTC_A, 0U);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

/* --------------------------------------------------------------------------
 * Event frames
 * -------------------------------------------------------------------------- */

void test_0x0e_names_the_changed_dtc_not_the_most_recent(void)
{
    arm(SRC0, CONF, 0x19U, 0x0EU);
    set_status(DTC_A, (uint8_t)(TF | CONF));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    set_status(DTC_B, (uint8_t)(TF | CONF));            /* B is now most recent */
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    set_status(DTC_A, 0U);                               /* A heals */
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_HEX8(0x59U, g_ev.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x0EU, g_ev.data[1]);
    TEST_ASSERT_EQUAL_HEX8(0x01U, g_ev.data[4]);         /* A, not B */
    TEST_ASSERT_EQUAL_HEX8(0x00U, (uint8_t)(g_ev.data[6] & CONF));
    TEST_ASSERT_EQUAL_UINT16(7U, g_ev.length);
}

void test_0x22_strt_runs_its_handler(void)
{
    static const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, TF, 0x22U, 0xF1U, 0x86U };
    static const uint8_t start[] = { 0x86U, 0x05U, 0x02U };
    static const uint8_t expect[] = { 0x62U, 0xF1U, 0x86U, 0x01U };

    req_src(SRC0, setup, sizeof(setup));
    req_src(SRC0, start, sizeof(start));
    set_status(DTC_A, TF);
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_TRUE(ev_is(expect, sizeof(expect)));
}

void test_strt_negative_response_is_sent_as_it_is(void)
{
    static const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, TF, 0x22U, 0x12U, 0x34U };
    static const uint8_t start[] = { 0x86U, 0x05U, 0x02U };
    static const uint8_t expect[] = { 0x7FU, 0x22U, 0x31U };

    req_src(SRC0, setup, sizeof(setup));
    req_src(SRC0, start, sizeof(start));
    set_status(DTC_A, TF);
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_TRUE(ev_is(expect, sizeof(expect)));
}

void test_strt_response_over_the_cap_is_0x14(void)
{
    static const uint8_t expect[] = { 0x7FU, 0x19U, 0x14U };

    arm(SRC0, TF, 0x19U, 0x0AU);    /* reportSupportedDTCs: 3 + 4 x 3 = 15 B */
    set_status(DTC_A, TF);
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_TRUE(ev_is(expect, sizeof(expect)));
}

void test_strt_under_the_cap_by_its_handler(void)
{
    static const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, CONF, 0x19U, 0x01U, CONF };
    static const uint8_t start[] = { 0x86U, 0x05U, 0x02U };

    req_src(SRC0, setup, sizeof(setup));            /* 19 01 08: 6 B */
    req_src(SRC0, start, sizeof(start));
    set_status(DTC_A, (uint8_t)(TF | CONF));
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_UINT16(6U, g_ev.length);
    TEST_ASSERT_EQUAL_HEX8(0x59U, g_ev.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x01U, g_ev.data[1]);
}

void test_an_event_restarts_no_s3_and_counts_no_request(void)
{
    uint32_t requests;
    uint32_t ms;

    req_src(SRC0, k_10_03, sizeof(k_10_03));
    arm(SRC0, TF, 0x22U, 0xF1U);    /* 22 F1: its handler answers 7F 22 13 */
    requests = g_srv.request_count;
    for (ms = 0U; ms < 4990U; ms++) {
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_server_tick_1ms(&g_srv));
        if ((ms % 50U) == 0U) {
            set_status(DTC_A, (uint8_t)(((ms / 50U) % 2U == 0U) ? TF : 0U));
            TEST_ASSERT_TRUE(tick_pop());
        }
    }
    TEST_ASSERT_EQUAL_UINT32(requests, g_srv.request_count);
    TEST_ASSERT_EQUAL(UDS_SESSION_EXTENDED, session());
    for (ms = 0U; ms < 20U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
    }
    TEST_ASSERT_EQUAL(UDS_SESSION_DEFAULT, session());  /* S3 ran out on time */
}

/* --------------------------------------------------------------------------
 * Sessions (rule e)
 * -------------------------------------------------------------------------- */

void test_dsc_into_extended_stops_and_default_restarts(void)
{
    static const uint8_t none[] = { 0xC6U, 0x04U, 0x00U };
    static const uint8_t one[]  = { 0xC6U, 0x04U, 0x01U, 0x01U, 0x02U, TF, 0x19U, 0x0DU };

    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, k_10_03, sizeof(k_10_03));
    req_src(SRC0, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_TRUE(resp_is(none, sizeof(none)));
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    req_src(SRC0, k_10_01, sizeof(k_10_01));
    req_src(SRC0, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_TRUE(resp_is(one, sizeof(one)));
    set_status(DTC_A, 0U);
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_logic_started_in_extended_stays_stopped_after_the_return(void)
{
    static const uint8_t none[] = { 0xC6U, 0x04U, 0x00U };

    req_src(SRC0, k_10_03, sizeof(k_10_03));
    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());       /* it runs in extended */
    req_src(SRC0, k_10_01, sizeof(k_10_01));
    set_status(DTC_A, 0U);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    req_src(SRC0, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_TRUE(resp_is(none, sizeof(none)));

    /* Started in extended, stopped there by a second DSC: the return to
     * default does not start it either. */
    req_src(SRC0, k_10_03, sizeof(k_10_03));
    req_src(SRC0, k_86_05, sizeof(k_86_05));
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    req_src(SRC0, k_10_03, sizeof(k_10_03));            /* stops it */
    req_src(SRC0, k_10_01, sizeof(k_10_01));
    set_status(DTC_A, 0U);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    req_src(SRC0, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_TRUE(resp_is(none, sizeof(none)));
}

void test_dsc_into_the_active_extended_session_stops(void)
{
    req_src(SRC0, k_10_03, sizeof(k_10_03));
    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, k_10_03, sizeof(k_10_03));
    TEST_ASSERT_EQUAL_HEX8(0x50U, g_resp.data[0]);
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_explicit_stop_in_extended_is_not_undone_by_the_return(void)
{
    static const uint8_t stop[] = { 0x86U, 0x00U, 0x02U };

    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, k_10_03, sizeof(k_10_03));
    req_src(SRC0, stop, sizeof(stop));
    req_src(SRC0, k_10_01, sizeof(k_10_01));
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void test_10_01_in_default_does_not_stop(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    req_src(SRC0, k_10_01, sizeof(k_10_01));
    TEST_ASSERT_TRUE(uds_server_end_session(&g_srv, SRC1));   /* a disconnect in default */
    set_status(DTC_A, TF);
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_s3_expires_while_events_flow_and_default_logic_restarts(void)
{
    uint32_t ms;
    uint32_t events = 0U;

    arm(SRC1, TF, 0x19U, 0x0DU);                        /* client 1, in default */
    req_src(SRC0, k_10_03, sizeof(k_10_03));            /* client 0 leaves default */
    arm(SRC0, TF, 0x19U, 0x0DU);                        /* client 0, in extended */
    for (ms = 0U; ms < 5100U; ms++) {
        (void)uds_server_tick_1ms(&g_srv);
        uds_roe_tick_1ms();
        if ((ms % 100U) == 0U) {
            set_status(DTC_A, (uint8_t)(((ms / 100U) % 2U == 0U) ? TF : 0U));
        }
        if (uds_roe_pop_due_src(&g_ev, &g_ev_src) == UDS_STATUS_OK) {
            if (session() == UDS_SESSION_EXTENDED) {
                TEST_ASSERT_EQUAL_UINT8(SRC0, g_ev_src);  /* client 1 is paused */
                events++;
            } else {
                TEST_ASSERT_EQUAL_UINT8(SRC1, g_ev_src);  /* client 0 stays stopped */
            }
        }
    }
    TEST_ASSERT_TRUE(events >= 45U);
    TEST_ASSERT_EQUAL(UDS_SESSION_DEFAULT, session());
    req_src(SRC1, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_EQUAL_HEX8(0x01U, g_resp.data[2]);      /* restarted */
    req_src(SRC0, k_86_04, sizeof(k_86_04));
    TEST_ASSERT_EQUAL_HEX8(0x00U, g_resp.data[2]);
}

/* --------------------------------------------------------------------------
 * Clients (rule d)
 * -------------------------------------------------------------------------- */

void test_each_client_gets_only_its_own_events(void)
{
    arm(SRC0, TF, 0x19U, 0x0DU);
    arm(SRC1, CONF, 0x19U, 0x0EU);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, TF, 0U));   /* bit 0 only */
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_UINT8(SRC0, g_ev_src);
    TEST_ASSERT_EQUAL_HEX8(0x0DU, g_ev.data[1]);
    TEST_ASSERT_FALSE(tick_pop());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_B, CONF, 0U)); /* bit 3 only */
    TEST_ASSERT_TRUE(tick_pop());
    TEST_ASSERT_EQUAL_UINT8(SRC1, g_ev_src);
    TEST_ASSERT_EQUAL_HEX8(0x0EU, g_ev.data[1]);
    TEST_ASSERT_FALSE(tick_pop());
    /* Both at once: one each, in the same tick. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_C, (uint8_t)(TF | CONF), 0U));
    uds_roe_tick();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_src(&g_ev, &g_ev_src));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_src(&g_ev, &g_ev_src));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_src(&g_ev, &g_ev_src));
}

void test_scheduler_runs_every_rate_ms(void)
{
    uint32_t ms;

    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);
    for (ms = 1U; ms < (uint32_t)EDS_ROE_SCHEDULER_RATE_MS; ms++) {
        uds_roe_tick_1ms();
        TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due(&g_ev));
    }
    uds_roe_tick_1ms();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due(&g_ev));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, uds_roe_pop_due(NULL));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, uds_roe_pop_due_src(&g_ev, NULL));
}

void test_bad_arguments_are_refused(void)
{
    static const uint8_t strt[7] = { 0x22U, 0xF1U, 0x90U, 0xF1U, 0x91U, 0xF1U, 0x92U };
    uds_msg_buf_t req;
    uint32_t      code = 0U;
    uint8_t       st   = 0U;

    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_INVALID_PARAM, uds_roe_setup(SRC0, TF, NULL, 2U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_INVALID_PARAM, uds_roe_setup(SRC0, TF, strt, 0U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_INVALID_PARAM, uds_roe_setup(SRC0, TF, strt, 7U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_INVALID_PARAM,
                      uds_roe_setup((uint8_t)EDS_ROE_MAX_CLIENTS, TF, strt, 3U));
    memset(&req, 0, sizeof(req));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, uds_service_0x86_handler(NULL, &req, &g_resp));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, dtc_database_get_by_index_locked(0U, NULL, &st));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, dtc_database_get_by_index_locked(0U, &code, NULL));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_NOT_FOUND, dtc_database_get_by_index_locked(99U, &code, &st));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_get_by_index_locked(0U, &code, &st));
    TEST_ASSERT_EQUAL(DTC_A, code);
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_INITIALIZED, dtc_database_get_by_index_locked(0U, &code, &st));
}

/* [EDS#828 part 2] uds_roe_pop_due_copy(): the single-loop entry point, built
 * in the server's tx_buf and copied into the caller's small buffer. */
void test_pop_due_copy_fills_the_callers_buffer(void)
{
    uint8_t  ev[] = { 0x59U, 0x0DU, 0xFFU, 0xC0U, 0x01U, 0x00U, 0x00U };
    uint8_t  out[UDS_ROE_EVENT_MAX_LEN];
    uint16_t len = 0U;

    TEST_ASSERT_EQUAL_UINT32(11U, (uint32_t)UDS_ROE_EVENT_MAX_LEN);
    arm(SRC0, TF, 0x19U, 0x0DU);
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_copy(out, sizeof(out), &len));
    set_status(DTC_A, TF);
    ev[6] = status_of(DTC_A);
    uds_roe_tick();
    memset(out, 0, sizeof(out));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_copy(out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_UINT16(sizeof(ev), len);
    TEST_ASSERT_EQUAL_MEMORY(ev, out, sizeof(ev));
    TEST_ASSERT_EQUAL_UINT16(0U, g_srv.tx_buf.length);    /* the scratch is left empty */
    uds_roe_tick();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_copy(out, sizeof(out), &len));
}

/* The longest frame, the overflow response with a 6 B STRT, is 11 B: it fits
 * UDS_ROE_EVENT_MAX_LEN, and a smaller buffer drops it. */
void test_pop_due_copy_takes_the_11_byte_overflow_and_refuses_a_short_buffer(void)
{
    static const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, TF, 0x19U, 0x06U, 0xC0U, 0x01U, 0x00U, 0xFFU };
    static const uint8_t over[]  = { 0xC6U, 0x01U, 0xFFU, 0x02U, TF, 0x19U, 0x06U, 0xC0U, 0x01U, 0x00U, 0xFFU };
    uint8_t  out[UDS_ROE_EVENT_MAX_LEN];
    uint16_t len = 0U;
    uint32_t i;

    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(0xD00000UL + i, 0U, "x"));
    }
    req_src(SRC0, setup, sizeof(setup));
    TEST_ASSERT_EQUAL_HEX8(0xC6U, g_resp.data[0]);
    req_src(SRC0, k_86_05, sizeof(k_86_05));
    set_status(DTC_A, TF);
    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {
        set_status(0xD00000UL + i, TF);
    }
    uds_roe_tick();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_copy(out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_UINT16(sizeof(over), len);
    TEST_ASSERT_EQUAL_MEMORY(over, out, sizeof(over));

    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {     /* again: back and set */
        set_status(0xD00000UL + i, 0x00U);
    }
    set_status(DTC_A, 0x00U);
    (void)drain_events();
    set_status(DTC_A, TF);
    for (i = 0U; i < (uint32_t)EDS_ROE_FIFO_DEPTH; i++) {
        set_status(0xD00000UL + i, TF);
    }
    uds_roe_tick();
    len = 0x5AU;
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_BUFFER_OVERFLOW,
                      uds_roe_pop_due_copy(out, (uint16_t)(sizeof(over) - 1U), &len));
    TEST_ASSERT_EQUAL_UINT16(0x5AU, len);                     /* nothing written */
    uds_roe_tick();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_copy(out, sizeof(out), &len));
}

/* No frame, and tx_buf untouched, while a response-pending job owns it. */
void test_pop_due_copy_leaves_a_pending_jobs_tx_buf_alone(void)
{
    uint8_t  out[UDS_ROE_EVENT_MAX_LEN];
    uint16_t len = 0U;

    arm(SRC0, TF, 0x19U, 0x0DU);
    set_status(DTC_A, TF);
    uds_roe_tick();
    g_srv.pending.active   = true;
    g_srv.tx_buf.data[0]   = 0x71U;
    g_srv.tx_buf.length    = 1U;
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_FOUND, uds_roe_pop_due_copy(out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_UINT16(1U, g_srv.tx_buf.length);
    TEST_ASSERT_EQUAL_HEX8(0x71U, g_srv.tx_buf.data[0]);
    g_srv.pending.active = false;
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_roe_pop_due_copy(out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_HEX8(0x59U, out[0]);
}

void test_pop_due_copy_refuses_bad_arguments(void)
{
    uint8_t  out[UDS_ROE_EVENT_MAX_LEN];
    uint16_t len = 0U;

    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, uds_roe_pop_due_copy(NULL, sizeof(out), &len));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, uds_roe_pop_due_copy(out, sizeof(out), NULL));
    uds_roe_bind_server(NULL);
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_INITIALIZED, uds_roe_pop_due_copy(out, sizeof(out), &len));
    uds_roe_bind_server(&g_srv);
}

/* -- Survivor tests (weekly Mull run 52364303182): the handler's view of an event -- */

static uint8_t  g_seen_src;
static uint16_t g_seen_len;

static uds_status_t spy_handler(uds_server_ctx_t *ctx, const uds_msg_buf_t *req,
                                uds_msg_buf_t *resp)
{
    (void)req;
    g_seen_src = ctx->rx_src;
    g_seen_len = resp->length;
    resp->data[0] = 0x62U;
    resp->length  = (uint16_t)1U;
    return UDS_STATUS_OK;
}

/* The handler sees the event's client as the request source and an empty
 * response; the request source in force before is put back afterwards. */
void test_event_handler_sees_the_client_and_an_empty_response(void)
{
    static const uds_service_entry_t spy_table[1] = {
        { .service_id = 0x22U, .handler = spy_handler, .suppress_pos_response_supported = false },
    };
    const uds_service_entry_t *saved_table = g_srv.cfg.service_table;
    uint8_t                    saved_count = g_srv.cfg.service_table_count;
    uds_msg_buf_t              req;
    uds_msg_buf_t              resp;

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.data[0] = 0x22U;
    req.length  = (uint16_t)1U;
    resp.length = (uint16_t)5U;          /* stale content the handler must not see */
    g_srv.cfg.service_table       = spy_table;
    g_srv.cfg.service_table_count = 1U;
    g_srv.rx_src                  = 7U;
    g_seen_src = 0xFFU;
    g_seen_len = 0xFFFFU;

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_server_run_event_strt(&g_srv, &req, &resp, 3U));

    g_srv.cfg.service_table       = saved_table;
    g_srv.cfg.service_table_count = saved_count;
    TEST_ASSERT_EQUAL_UINT8(3U, g_seen_src);
    TEST_ASSERT_EQUAL_UINT16(0U, g_seen_len);
    TEST_ASSERT_EQUAL_UINT8(7U, g_srv.rx_src);
    TEST_ASSERT_EQUAL_UINT16(1U, resp.length);
    g_srv.rx_src = 0U;
}

void run_all_tests(void)
{
    RUN_TEST(test_masked_change_sends_one_event_naming_the_dtc);
    RUN_TEST(test_unmasked_change_sends_nothing);
    RUN_TEST(test_one_event_per_dtc_in_order_one_per_tick);
    RUN_TEST(test_change_back_within_a_tick_sends_nothing);
    RUN_TEST(test_same_dtc_is_queued_once);
    RUN_TEST(test_fifo_overflow_sends_the_intermediate_response);
    RUN_TEST(test_0x14_sends_nothing);
    RUN_TEST(test_aging_and_the_cycle_start_send_nothing);
    RUN_TEST(test_restore_sends_nothing);
    RUN_TEST(test_dtc_setting_off_sends_nothing);
    RUN_TEST(test_stopped_or_cleared_logic_sends_nothing);
    RUN_TEST(test_0x0e_names_the_changed_dtc_not_the_most_recent);
    RUN_TEST(test_0x22_strt_runs_its_handler);
    RUN_TEST(test_strt_negative_response_is_sent_as_it_is);
    RUN_TEST(test_strt_response_over_the_cap_is_0x14);
    RUN_TEST(test_strt_under_the_cap_by_its_handler);
    RUN_TEST(test_an_event_restarts_no_s3_and_counts_no_request);
    RUN_TEST(test_dsc_into_extended_stops_and_default_restarts);
    RUN_TEST(test_logic_started_in_extended_stays_stopped_after_the_return);
    RUN_TEST(test_dsc_into_the_active_extended_session_stops);
    RUN_TEST(test_explicit_stop_in_extended_is_not_undone_by_the_return);
    RUN_TEST(test_10_01_in_default_does_not_stop);
    RUN_TEST(test_s3_expires_while_events_flow_and_default_logic_restarts);
    RUN_TEST(test_each_client_gets_only_its_own_events);
    RUN_TEST(test_scheduler_runs_every_rate_ms);
    RUN_TEST(test_bad_arguments_are_refused);
    RUN_TEST(test_pop_due_copy_fills_the_callers_buffer);
    RUN_TEST(test_pop_due_copy_takes_the_11_byte_overflow_and_refuses_a_short_buffer);
    RUN_TEST(test_pop_due_copy_leaves_a_pending_jobs_tx_buf_alone);
    RUN_TEST(test_pop_due_copy_refuses_bad_arguments);
    RUN_TEST(test_event_handler_sees_the_client_and_an_empty_response);
}
