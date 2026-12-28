// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — unit tests
 * FILE: tests/unit_runnable/test_service_0x86.c
 * MODULE UNDER TEST: core/uds_services/service_0x86.c (EDS#828), through
 *   the real server. Built with EDS_ROE_ENABLED=1, EDS_ROE_CLIENT_MASK=0x01
 *   (source 0 is the only client) and the snapshot pools, without operation
 *   cycles: the plain set_status() path and its capture variant.
 *
 *   The request table (ISO 14229-1:2026 §9.9, Tables 137, 145-148), byte
 *   for byte:
 *     - setup, start, stop, clear and report, positive responses
 *     - NRC 0x11 (not a client), 0x12 (eventType), 0x13 (length),
 *       0x31 (storeEvent, eventWindowTime, STRT)
 *     - the suppress bit, every session
 *   Figure 13: setup while started, clear while started, start before setup.
 *   The trigger on the plain and the capture write paths.
 * =============================================================================
 */

#include "unity.h"
#include "uds_roe.h"
#include "dtc_database.h"
#include "dtc_data_store.h"
#include "nvm_store.h"
#include "uds_comm_control.h"
#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_types.h"

#include <string.h>
#include <stdint.h>

#if !EDS_ROE_ENABLED || (EDS_ROE_CLIENT_MASK != 0x01U) || EDS_DTC_OPERATION_CYCLE
#error "test_service_0x86 needs -DEDS_ROE_ENABLED=1 -DEDS_ROE_CLIENT_MASK=0x01U (build_tests.sh)"
#endif

extern void nvm_mock_reset(void);
extern void dtc_database_test_reset(void);
extern void uds_comm_control_test_reset(void);

#define DTC_A  (0xC00100UL)
#define DTC_B  (0xC00200UL)
#define SRC0   (0U)
#define SRC1   (1U)   /* not in EDS_ROE_CLIENT_MASK */
#define SRC2   (2U)   /* no logic slot (EDS_ROE_MAX_CLIENTS 2) */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uds_msg_buf_t      g_resp;
static uds_msg_buf_t      g_ev;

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

/* DTC_B has one record (an occurrence counter): its testFailed rise takes
 * the capture variant of dtc_database_set_status(). */
static const dtc_extdata_layout_t k_ext[] = {
    { DTC_B, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
};
static const dtc_data_store_layout_t k_layout = { NULL, 0U, false, k_ext, 1U, false, NULL, 0U, false };

void setUp(void)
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

    dtc_data_store_test_reset();
    nvm_mock_reset();
    (void)nvm_store_init(NULL);
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_init());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_A, 0x00U, "A"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_B, 0x00U, "B"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout));

    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec,  0, sizeof(g_sec));
    memset(&g_srv,  0, sizeof(g_srv));
    uds_session_init(&g_sess, 5000U);
    uds_security_init(&g_sec, &sc);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_server_init(&g_srv, &svc));
}

void tearDown(void) {}

/* -------------------------------------------------------------------------- */

static void req_src(uint8_t src, const uint8_t *b, uint16_t n)
{
    uds_msg_buf_t r;

    memset(&r, 0, sizeof(r));
    memcpy(r.data, b, n);
    r.length = n;
    memset(&g_resp, 0xEEU, sizeof(g_resp));
    g_resp.length = 0xEEEEU;
    TEST_ASSERT_EQUAL(UDS_STATUS_OK,
        uds_server_process_request_src(&g_srv, &r, &g_resp, UDS_ADDRESSING_PHYSICAL, src));
}

#define REQ(src, ...)  do { static const uint8_t r_[] = { __VA_ARGS__ }; \
                            req_src((src), r_, (uint16_t)sizeof(r_)); } while (0)

static void expect(const uint8_t *b, uint16_t n)
{
    TEST_ASSERT_EQUAL_UINT16(n, g_resp.length);
    TEST_ASSERT_EQUAL_MEMORY(b, g_resp.data, n);
}

#define EXPECT(...)  do { static const uint8_t e_[] = { __VA_ARGS__ }; \
                          expect(e_, (uint16_t)sizeof(e_)); } while (0)

/* Events for any source other than SRC0 count as 100 each, so a wrong
 * route fails the count assertions. */
static uint32_t drain_events(void)
{
    uint32_t n = 0U;
    uint32_t i;
    uint8_t  src = 0xFFU;

    for (i = 0U; i < 12U; i++) {
        uds_roe_tick();
        if (uds_roe_pop_due_src(&g_ev, &src) == UDS_STATUS_OK) {
            n += (src == SRC0) ? 1U : 100U;
        }
    }
    return n;
}

/* --------------------------------------------------------------------------
 * Positive responses
 * -------------------------------------------------------------------------- */

void test_setup_answers_c6_01_00_ewt_mask_strt(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19, 0x0E);
    EXPECT(0xC6, 0x01, 0x00, 0x02, 0x08, 0x19, 0x0E);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x22, 0xF1, 0x90);
    EXPECT(0xC6, 0x01, 0x00, 0x02, 0x01, 0x22, 0xF1, 0x90);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x09, 0x19, 0x06, 0xC0, 0x01, 0x00, 0x01);  /* 6 B STRT */
    EXPECT(0xC6, 0x01, 0x00, 0x02, 0x09, 0x19, 0x06, 0xC0, 0x01, 0x00, 0x01);
}

void test_start_stop_clear_answer_c6_type_00_ewt(void)
{
    REQ(SRC0, 0x86, 0x05, 0x02);
    EXPECT(0xC6, 0x05, 0x00, 0x02);
    REQ(SRC0, 0x86, 0x00, 0x02);
    EXPECT(0xC6, 0x00, 0x00, 0x02);
    REQ(SRC0, 0x86, 0x06, 0x02);
    EXPECT(0xC6, 0x06, 0x00, 0x02);
    /* stop and clear echo the window; only start and setup evaluate it. */
    REQ(SRC0, 0x86, 0x00, 0x03);
    EXPECT(0xC6, 0x00, 0x00, 0x03);
    REQ(SRC0, 0x86, 0x06, 0x7F);
    EXPECT(0xC6, 0x06, 0x00, 0x7F);
}

void test_report_lists_the_started_logic(void)
{
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19, 0x0E);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);                         /* set up, not started */
    REQ(SRC0, 0x86, 0x05, 0x02);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x01, 0x01, 0x02, 0x08, 0x19, 0x0E);
    REQ(SRC0, 0x86, 0x00, 0x02);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);                         /* stopped */
}

void test_suppress_bit_follows_the_generic_rule(void)
{
    REQ(SRC0, 0x86, 0x81, 0x02, 0x01, 0x19, 0x0D);
    TEST_ASSERT_EQUAL_UINT16(0U, g_resp.length);
    REQ(SRC0, 0x86, 0x85, 0x02);
    TEST_ASSERT_EQUAL_UINT16(0U, g_resp.length);
    REQ(SRC0, 0x86, 0x84, 0x02);
    TEST_ASSERT_EQUAL_UINT16(0U, g_resp.length);
    REQ(SRC0, 0x86, 0x04, 0x02);                      /* both took effect */
    EXPECT(0xC6, 0x04, 0x01, 0x01, 0x02, 0x01, 0x19, 0x0D);
    REQ(SRC0, 0x86, 0x83, 0x02);                      /* NRCs are never suppressed */
    EXPECT(0x7F, 0x86, 0x12);
}

void test_accepted_in_every_session(void)
{
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);
    REQ(SRC0, 0x10, 0x03);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);
    REQ(SRC0, 0x10, 0x02);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);
}

/* --------------------------------------------------------------------------
 * Negative responses
 * -------------------------------------------------------------------------- */

void test_0x11_for_a_source_that_is_not_a_client(void)
{
    REQ(SRC1, 0x86, 0x05, 0x02);
    EXPECT(0x7F, 0x86, 0x11);
    REQ(SRC1, 0x86);                                  /* before the length check */
    EXPECT(0x7F, 0x86, 0x11);
    REQ(SRC2, 0x86, 0x04, 0x02);
    EXPECT(0x7F, 0x86, 0x11);
}

void test_0x12_for_the_event_types_not_built(void)
{
    static const uint8_t types[] = { 0x02U, 0x03U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x3FU };
    uint8_t r[3] = { 0x86U, 0x00U, 0x02U };
    uint32_t i;

    for (i = 0U; i < sizeof(types); i++) {
        r[1] = types[i];
        req_src(SRC0, r, 3U);
        EXPECT(0x7F, 0x86, 0x12);
    }
    REQ(SRC0, 0x86, 0x03, 0x02, 0xF1, 0x90, 0x01, 0x22, 0xF1, 0x90);   /* onChangeOfDID */
    EXPECT(0x7F, 0x86, 0x12);
}

void test_0x13_for_a_wrong_length(void)
{
    REQ(SRC0, 0x86);
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19);         /* setup, 5 B */
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x05);
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x05, 0x02, 0x00);
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x00, 0x02, 0x00);
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x06);
    EXPECT(0x7F, 0x86, 0x13);
    REQ(SRC0, 0x86, 0x04, 0x02, 0x00);
    EXPECT(0x7F, 0x86, 0x13);
}

void test_0x31_for_store_event_and_window(void)
{
    REQ(SRC0, 0x86, 0x45, 0x02);                      /* start + storeEvent */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x41, 0x02, 0x08, 0x19, 0x0E);    /* setup + storeEvent */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x40, 0x02);                      /* stop + storeEvent */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x05, 0x03);                      /* a finite window */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x05, 0x00);
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x01, 0x08, 0x08, 0x19, 0x0E);
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x04, 0x02);                      /* nothing was set up */
    EXPECT(0xC6, 0x04, 0x00);
}

void test_0x31_for_an_strt_that_cannot_be_stored(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x2E, 0xF1, 0x90, 0x00);   /* not 0x19/0x22 */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x31, 0x01, 0xF0, 0x00);
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19, 0x8E);               /* STRT suppress bit */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19, 0x02, 0xFF);         /* 19 02: not built */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x22, 0xF1, 0x90, 0xF1, 0x91, 0xF1, 0x92);  /* 7 B */
    EXPECT(0x7F, 0x86, 0x31);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x00);
}

/* --------------------------------------------------------------------------
 * Figure 13: logic and state are separate
 * -------------------------------------------------------------------------- */

void test_setup_while_started_replaces_the_logic_and_keeps_the_state(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x08, 0x19, 0x0E);
    REQ(SRC0, 0x86, 0x05, 0x02);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);
    REQ(SRC0, 0x86, 0x04, 0x02);
    EXPECT(0xC6, 0x04, 0x01, 0x01, 0x02, 0x01, 0x19, 0x0D);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x01U));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    TEST_ASSERT_EQUAL_HEX8(0x0DU, g_ev.data[1]);
}

void test_clear_while_started_keeps_the_state(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);
    REQ(SRC0, 0x86, 0x05, 0x02);
    REQ(SRC0, 0x86, 0x06, 0x02);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x01U));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());     /* no logic */
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);    /* no new start */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x00U));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_start_before_setup_covers_the_later_setup(void)
{
    REQ(SRC0, 0x86, 0x05, 0x02);
    EXPECT(0xC6, 0x05, 0x00, 0x02);
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x01U));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

void test_stop_keeps_the_logic_for_the_next_start(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);
    REQ(SRC0, 0x86, 0x05, 0x02);
    REQ(SRC0, 0x86, 0x00, 0x02);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x01U));
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
    REQ(SRC0, 0x86, 0x05, 0x02);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x00U));
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
}

/* --------------------------------------------------------------------------
 * The trigger on the write paths without operation cycles
 * -------------------------------------------------------------------------- */

void test_plain_and_capture_write_paths_trigger(void)
{
    REQ(SRC0, 0x86, 0x01, 0x02, 0x01, 0x19, 0x0D);
    REQ(SRC0, 0x86, 0x05, 0x02);
    TEST_ASSERT_FALSE(dtc_data_store_has_records(DTC_A));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, 0x09U));   /* plain */
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    TEST_ASSERT_EQUAL_HEX8(0x01U, g_ev.data[4]);
    TEST_ASSERT_TRUE(dtc_data_store_has_records(DTC_B));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_B, 0x09U));   /* capture */
    TEST_ASSERT_EQUAL_UINT32(1U, drain_events());
    TEST_ASSERT_EQUAL_HEX8(0x02U, g_ev.data[4]);
    TEST_ASSERT_EQUAL_HEX8(0x09U, g_ev.data[6]);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_clear_one(DTC_B));          /* a clear */
    TEST_ASSERT_EQUAL_UINT32(0U, drain_events());
}

void run_all_tests(void)
{
    RUN_TEST(test_setup_answers_c6_01_00_ewt_mask_strt);
    RUN_TEST(test_start_stop_clear_answer_c6_type_00_ewt);
    RUN_TEST(test_report_lists_the_started_logic);
    RUN_TEST(test_suppress_bit_follows_the_generic_rule);
    RUN_TEST(test_accepted_in_every_session);
    RUN_TEST(test_0x11_for_a_source_that_is_not_a_client);
    RUN_TEST(test_0x12_for_the_event_types_not_built);
    RUN_TEST(test_0x13_for_a_wrong_length);
    RUN_TEST(test_0x31_for_store_event_and_window);
    RUN_TEST(test_0x31_for_an_strt_that_cannot_be_stored);
    RUN_TEST(test_setup_while_started_replaces_the_logic_and_keeps_the_state);
    RUN_TEST(test_clear_while_started_keeps_the_state);
    RUN_TEST(test_start_before_setup_covers_the_later_setup);
    RUN_TEST(test_stop_keeps_the_logic_for_the_next_start);
    RUN_TEST(test_plain_and_capture_write_paths_trigger);
}
