// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * TEST SUITE: test_dtc_operation_cycle.c   [EDS#827 part 1]
 *
 * PURPOSE: Operation cycles and DTC aging, built with
 *          EDS_DTC_OPERATION_CYCLE=1 (see build_tests.sh extra_flags_for_test;
 *          every other module builds the default, switch off).
 *
 * COVERS (ISO 14229-1:2026 Annex D.2, D.7; §11.2.1; §11.3.1.13):
 *   - the aging counter steps on a tested, passed cycle while confirmed; at
 *     the threshold confirmedDTC clears and the counter holds there;
 *   - a failure resets the counter (also after aging); an untested cycle
 *     leaves it;
 *   - pendingDTC clears only after a tested cycle without a failure;
 *   - bit 1 stays set when the application writes 0; bits 4, 5, 6 come
 *     from the reports;
 *   - refusals: ControlDTCSetting off (nothing changes), no mirror load yet;
 *   - persistence: save -> reset -> load keeps the counters and bit 1; a
 *     missing or corrupt aging record gives counters 0; a rise of bit 1 is a
 *     persist trigger;
 *   - SID 0x14 zeroes the counters of the DTCs it clears and writes them;
 *   - dtc_database_update_status() keeps core's bits and cannot bring an
 *     aged confirmedDTC back;
 *   - an aged DTC is still the first/most recent confirmed DTC (0x0C/0x0E).
 * [EDS#827 part 2] Built with the #388 pools as well, for the aging_counter
 * extended-data record (DTC_EXTDATA_AGING_COUNTER):
 *   - 0x19 06 / 0x19 16 read the live counter; it holds at the threshold;
 *   - it takes no pool bytes, is not captured, not cleared from the pool and
 *     not written to NVM_KEY_DTC_EXTDATA; 0x14 reads it back as 0; the
 *     records beside it (occurrence counter, app bytes) are unaffected;
 *   - set_layout refuses one with an offset or a length other than 1.
 *   - [EDS#860] dtc_mirror_load() with every record present fits a small
 *     stack (a painted pthread stack, against a budget).
 * =============================================================================
 */

#include "unity.h"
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
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

/* [EDS#860] POSIX.1-2008; <pthread.h> hides it under -std=c11, and the
 * shim includes the system headers before this file could set a feature
 * macro. */
extern int pthread_attr_setstack(pthread_attr_t *attr, void *stackaddr, size_t stacksize);

#if !EDS_DTC_OPERATION_CYCLE
#error "test_dtc_operation_cycle needs -DEDS_DTC_OPERATION_CYCLE=1 (build_tests.sh)"
#endif

extern void nvm_mock_reset(void);
extern void nvm_mock_deinit(void);
extern void dtc_database_test_reset(void);
extern void dtc_mirror_test_reset(void);
extern uds_status_t uds_service_0x14_handler(uds_server_ctx_t *ctx,
                                             const uds_msg_buf_t *req,
                                             uds_msg_buf_t *resp);

#define DTC_A  (0xC00100UL)   /* threshold 3 */
#define DTC_B  (0xC00200UL)   /* no threshold */
#define DTC_C  (0xC00300UL)   /* threshold 2 */

#define TF     (0x01U)        /* testFailed */
#define TFTOC  (0x02U)        /* testFailedThisOperationCycle */
#define PEND   (0x04U)        /* pendingDTC */
#define CONF   (0x08U)        /* confirmedDTC */
#define TNCSLC (0x10U)        /* testNotCompletedSinceLastClear */
#define TFSLC  (0x20U)        /* testFailedSinceLastClear */
#define TNCTOC (0x40U)        /* testNotCompletedThisOperationCycle */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;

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
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = t_key,
        .seed_generate_cb = t_seed,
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
    uds_server_init(&g_srv, &svc);
}

/* Aging threshold of DTC_A at the next boot (a firmware update may change it). */
static uint8_t s_threshold_a = 3U;

/* The generated uds_stack_init() order, without the final mirror load. */
static void boot_before_load(void)
{
    (void)nvm_store_init(NULL);
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_init());
    dtc_mirror_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_init());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_A, 0x00U, "A"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_B, 0x00U, "B"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_C, 0x00U, "C"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(DTC_A, s_threshold_a));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(DTC_C, 2U));
}

/* A power cycle: RAM lost, NVM kept. Returns dtc_mirror_load()'s result. */
static uds_status_t power_cycle(void)
{
    nvm_mock_deinit();
    boot_before_load();
    return dtc_mirror_load();
}

void setUp(void)
{
    s_threshold_a = 3U;
    dtc_data_store_test_reset();
    nvm_mock_reset();
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    boot_before_load();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());
    server_init();
}

void tearDown(void) {}

/* Helpers that return a value cannot assert (Unity's macros return): they
 * return a value no test expects instead. */
static uint8_t status_of(uint32_t code)
{
    dtc_entry_t e;
    if (dtc_database_get_entry(code, &e) != UDS_STATUS_OK) {
        return 0xFFU;
    }
    return e.status_byte;
}

static uint8_t counter_of(uint32_t code)
{
    uint8_t counter = 0xEEU;
    uint8_t threshold = 0xEEU;
    if (dtc_database_get_aging(code, &counter, &threshold) != UDS_STATUS_OK) {
        return 0xEEU;
    }
    return counter;
}

/* The monitor confirms on the first failure (non-OBD threshold 0, Fig. D.4). */
static void report_fail(uint32_t code)
{
    TEST_ASSERT_EQUAL(UDS_STATUS_OK,
                      dtc_database_update_status(code, (uint8_t)(TF | PEND | CONF), 0U));
}

static void report_pass(uint32_t code)
{
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(code, 0U, TF));
}

static void cycle(void)
{
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_operation_cycle_start());
}

/* Fail in one cycle, then pass in n cycles. */
static void fail_then_pass_cycles(uint32_t code, uint8_t n)
{
    uint8_t i;
    report_fail(code);
    cycle();
    for (i = 0U; i < n; i++) {
        report_pass(code);
        cycle();
    }
}

static uds_status_t send_0x14(uint32_t group)
{
    uds_msg_buf_t req;
    uds_msg_buf_t resp;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.data[0] = 0x14U;
    req.data[1] = (uint8_t)((group >> 16U) & 0xFFU);
    req.data[2] = (uint8_t)((group >>  8U) & 0xFFU);
    req.data[3] = (uint8_t)( group         & 0xFFU);
    req.length  = 4U;
    return uds_service_0x14_handler(&g_srv, &req, &resp);
}

/* The counter NVM holds for code, -1 if the record does not name it, -2 if
 * there is no aging record. */
static int nvm_counter_of(uint32_t code)
{
    uint8_t buf[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;
    size_t  pos;

    if ((nvm_store_read(NVM_KEY_DTC_AGING, buf, sizeof(buf), &len) != UDS_STATUS_OK)
            || (buf[0] != DTC_AGING_MAGIC_0) || (buf[1] != DTC_AGING_MAGIC_1)) {
        return -2;
    }
    for (pos = 5U; (pos + 4U + 4U) <= len; pos += 4U) {
        uint32_t c = ((uint32_t)buf[pos] << 16U) | ((uint32_t)buf[pos + 1U] << 8U) | buf[pos + 2U];
        if (c == code) {
            return (int)buf[pos + 3U];
        }
    }
    return -1;
}

/* -------------------------------------------------------------------------- */

void test_counter_steps_and_threshold_clears_confirmed_and_holds(void)
{
    report_fail(DTC_A);
    TEST_ASSERT_EQUAL_HEX8(TF | TFTOC | PEND | CONF | TFSLC, status_of(DTC_A));
    cycle();
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));          /* the cycle failed */
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_A));
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_EQUAL(3U, counter_of(DTC_A));
    /* Aged: confirmed and pending clear; testFailedSinceLastClear stays
     * (the "healed" state the bridge reports); a new cycle is untested. */
    TEST_ASSERT_EQUAL_HEX8(TFSLC | TNCTOC, status_of(DTC_A));
    report_pass(DTC_A);
    cycle();
    zassert_equal(3U, counter_of(DTC_A), "the counter holds at the threshold");
}

void test_counter_holds_when_confirmed_again_without_a_failure(void)
{
    fail_then_pass_cycles(DTC_A, 3U);
    /* The application confirms again with no failure in between: the next
     * tested cycle ages it at once, and the counter stays at the threshold. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, CONF, 0U));
    cycle();
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) == 0U);
    TEST_ASSERT_EQUAL(3U, counter_of(DTC_A));
}

void test_restore_follows_a_changed_threshold(void)
{
    fail_then_pass_cycles(DTC_A, 2U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());

    s_threshold_a = 1U;          /* lowered by a firmware update: held at it */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_A));
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) == 0U);

    fail_then_pass_cycles(DTC_A, 0U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());
    s_threshold_a = 0U;          /* no longer ages: nothing to restore */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
}

void test_failure_resets_the_counter(void)
{
    fail_then_pass_cycles(DTC_A, 2U);
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));
    report_fail(DTC_A);
    report_pass(DTC_A);          /* passing again later in the same cycle */
    cycle();
    zassert_equal(0U, counter_of(DTC_A), "a failure in the cycle resets it");
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);
}

void test_failure_after_aging_resets_the_held_counter(void)
{
    fail_then_pass_cycles(DTC_A, 3U);
    TEST_ASSERT_EQUAL(3U, counter_of(DTC_A));
    /* A failure the application does not confirm (yet). */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, TF, 0U));
    cycle();
    zassert_equal(0U, counter_of(DTC_A),
                              "held until the next failure (D.7, Fig. D.11)");
}

void test_untested_cycle_leaves_the_counter(void)
{
    fail_then_pass_cycles(DTC_A, 1U);
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_A));
    cycle();                     /* no report at all */
    cycle();
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_A));
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);
}

void test_failed_but_not_retested_cycle_resets(void)
{
    /* testFailed still 1 from an earlier cycle and no report since: not a
     * failure-free cycle (§4.2: "bit 0 still 1"), whatever bit 6 says. */
    fail_then_pass_cycles(DTC_A, 0U);
    cycle();
    TEST_ASSERT_TRUE((status_of(DTC_A) & TF) != 0U);
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
}

void test_pending_clears_only_after_a_tested_passed_cycle(void)
{
    report_fail(DTC_B);
    cycle();
    zassert_true((status_of(DTC_B) & PEND) != 0U, "failed cycle: stays");
    report_pass(DTC_B);
    zassert_true((status_of(DTC_B) & PEND) != 0U, "not before the cycle ends");
    cycle();
    zassert_true((status_of(DTC_B) & PEND) == 0U, "tested, passed cycle: clears");

    report_fail(DTC_B);
    cycle();
    cycle();                     /* untested */
    zassert_true((status_of(DTC_B) & PEND) != 0U, "untested cycle: stays");
    TEST_ASSERT_TRUE((status_of(DTC_B) & CONF) != 0U);   /* B has no threshold */
}

void test_bit1_stays_set_when_the_application_writes_0(void)
{
    report_fail(DTC_B);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_B, 0x00U));
    TEST_ASSERT_EQUAL_HEX8(TFTOC | TFSLC, status_of(DTC_B));     /* Table D.3 */
    cycle();
    TEST_ASSERT_EQUAL_HEX8(TFSLC | TNCTOC, status_of(DTC_B));    /* restarted */
}

void test_bits_4_5_6_are_derived_from_the_reports(void)
{
    TEST_ASSERT_EQUAL_HEX8(TNCSLC | TNCTOC, status_of(DTC_B));   /* 0x50 */
    /* The application claims "not completed": a report says otherwise. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_B, TNCSLC | TNCTOC));
    TEST_ASSERT_EQUAL_HEX8(0x00U, status_of(DTC_B));
    cycle();
    TEST_ASSERT_EQUAL_HEX8(TNCTOC, status_of(DTC_B));            /* bit 4 stays 0 */
    /* A failure sets bit 5 even when the application leaves it out. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_B, TF));
    TEST_ASSERT_EQUAL_HEX8(TF | TFTOC | TFSLC, status_of(DTC_B));
}

void test_dtc_setting_off_refuses_and_changes_nothing(void)
{
    uint8_t before;

    fail_then_pass_cycles(DTC_A, 1U);
    report_pass(DTC_A);
    before = status_of(DTC_A);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_set_dtc_setting(0x02U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_CONDITIONS_NOT_MET, dtc_database_operation_cycle_start());
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                      dtc_database_update_status(DTC_A, TF, 0U));
    TEST_ASSERT_EQUAL_HEX8(before, status_of(DTC_A));
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_A));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_comm_control_set_dtc_setting(0x01U));
    cycle();
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));
}

void test_cycle_start_before_the_mirror_load_refuses(void)
{
    nvm_mock_reset();
    boot_before_load();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_INITIALIZED, dtc_database_operation_cycle_start());
    TEST_ASSERT_EQUAL_HEX8(0x50U, status_of(DTC_A));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());          /* first boot: no record */
    cycle();
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NOT_INITIALIZED, dtc_database_operation_cycle_start());
}

void test_save_reset_load_keeps_counters_and_bit1(void)
{
    fail_then_pass_cycles(DTC_A, 2U);
    fail_then_pass_cycles(DTC_C, 1U);
    report_fail(DTC_A);          /* a failure in the open cycle */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_C));
    zassert_true((status_of(DTC_A) & TFTOC) != 0U, "bit 1 survives the power cut");
    cycle();
    zassert_equal(0U, counter_of(DTC_A), "so the cycle counts as failed");
}

void test_missing_aging_record_gives_counters_0(void)
{
    fail_then_pass_cycles(DTC_A, 2U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, nvm_store_delete(NVM_KEY_DTC_AGING));

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);           /* status restored */
}

void test_corrupt_aging_record_gives_counters_0(void)
{
    uint8_t buf[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;

    fail_then_pass_cycles(DTC_A, 2U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, nvm_store_read(NVM_KEY_DTC_AGING, buf, sizeof(buf), &len));
    buf[8] ^= 0x01U;             /* the first entry's counter */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, nvm_store_write(NVM_KEY_DTC_AGING, buf, len));

    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NVM_DATA_CORRUPT, power_cycle());
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) != 0U);           /* status restored */
    cycle();                                                      /* and cycles run */
}

void test_bit1_rise_is_a_persist_trigger(void)
{
    report_fail(DTC_B);
    cycle();                                  /* bits 3 and 5 stay set */
    (void)dtc_database_take_unsaved();
    report_pass(DTC_B);
    TEST_ASSERT_FALSE(dtc_database_has_unsaved());
    report_fail(DTC_B);                       /* only bits 0 and 1 rise */
    zassert_true(dtc_database_has_unsaved(),
                             "a failure in the cycle must reach NVM");
}

void test_cycle_start_marks_a_write_only_on_a_change(void)
{
    (void)dtc_database_take_unsaved();
    cycle();                                  /* nothing failed, nothing ages */
    TEST_ASSERT_FALSE(dtc_database_has_unsaved());
    fail_then_pass_cycles(DTC_A, 0U);
    (void)dtc_database_take_unsaved();
    report_pass(DTC_A);
    cycle();                                  /* counter 0 -> 1 */
    TEST_ASSERT_TRUE(dtc_database_has_unsaved());
}

void test_0x14_zeroes_the_counters_and_writes_them(void)
{
    fail_then_pass_cycles(DTC_A, 2U);
    fail_then_pass_cycles(DTC_C, 1U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());
    TEST_ASSERT_EQUAL(2, nvm_counter_of(DTC_A));

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x14(DTC_A));          /* one DTC */
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
    TEST_ASSERT_EQUAL(1U, counter_of(DTC_C));
    zassert_equal(0, nvm_counter_of(DTC_A), "written at once");
    TEST_ASSERT_EQUAL_HEX8(0x50U, status_of(DTC_A));

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_permanent(DTC_C, true));
    fail_then_pass_cycles(DTC_A, 1U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x14(0xFFFFFFUL));     /* all groups */
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_A));
    zassert_equal(1U, counter_of(DTC_C), "a permanent DTC is not cleared");
    TEST_ASSERT_EQUAL(0, nvm_counter_of(DTC_A));
    TEST_ASSERT_EQUAL(1, nvm_counter_of(DTC_C));

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_clear_all());
    TEST_ASSERT_EQUAL(0U, counter_of(DTC_C));
}

void test_update_status_keeps_derived_bits(void)
{
    report_fail(DTC_B);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_B, 0U, 0xFFU));
    TEST_ASSERT_EQUAL_HEX8(TFTOC | TFSLC, status_of(DTC_B));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_B, TNCSLC, 0U));
    TEST_ASSERT_EQUAL_HEX8(TFTOC | TFSLC, status_of(DTC_B));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_NOT_FOUND,
                      dtc_database_update_status(0xC0FFFFUL, TF, 0U));
}

void test_update_status_does_not_bring_back_an_aged_confirmed(void)
{
    uint8_t stale;

    fail_then_pass_cycles(DTC_A, 2U);
    report_pass(DTC_A);
    /* The examples' pattern: read the byte, then write it back changed. A
     * cycle start between the two ages the DTC, and the stale byte brings
     * confirmedDTC back. update_status() reads and writes in one section. */
    stale = status_of(DTC_A);
    cycle();
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) == 0U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_update_status(DTC_A, 0U, TF));
    zassert_true((status_of(DTC_A) & CONF) == 0U, "update_status");
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, (uint8_t)(stale & ~TF)));
    zassert_true((status_of(DTC_A) & CONF) != 0U,
                             "the get + set race update_status() closes");
}

void test_aged_dtc_is_still_first_and_most_recent_confirmed(void)
{
    static const uint8_t subfns[2] = { 0x0CU, 0x0EU };
    uint32_t code = 0U;
    uint8_t  i;

    fail_then_pass_cycles(DTC_A, 3U);
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) == 0U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_get_record(DTC_RECORD_FIRST_CONFIRMED, &code));
    TEST_ASSERT_EQUAL_HEX(DTC_A, code);
    for (i = 0U; i < 2U; i++) {
        uds_msg_buf_t req;
        uds_msg_buf_t resp;
        memset(&req, 0, sizeof(req));
        memset(&resp, 0, sizeof(resp));
        req.data[0] = 0x19U;
        req.data[1] = subfns[i];
        req.length  = 2U;
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_service_0x19_handler(&g_srv, &req, &resp));
        TEST_ASSERT_EQUAL(7U, resp.length);                       /* §11.3.1.13 */
        TEST_ASSERT_EQUAL_HEX8(0x59U, resp.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0xC0U, resp.data[3]);
        TEST_ASSERT_EQUAL_HEX8(0x01U, resp.data[4]);
        TEST_ASSERT_EQUAL_HEX8(0x00U, resp.data[5]);
        TEST_ASSERT_EQUAL_HEX8(status_of(DTC_A), resp.data[6]);
    }
}

void test_aging_threshold_api(void)
{
    uint8_t  counter = 0U;
    uint8_t  threshold = 0U;
    uint32_t code = 0U;
    uint16_t i;

    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_INVALID_PARAM, dtc_database_set_aging_threshold(DTC_B, 255U));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_NOT_FOUND,
                      dtc_database_set_aging_threshold(0xC0FFFFUL, 3U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_get_aging(DTC_B, &counter, &threshold));
    TEST_ASSERT_EQUAL(0U, threshold);
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, dtc_database_get_aging(DTC_B, NULL, &threshold));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_NOT_FOUND,
                      dtc_database_get_aging_by_index(3U, &code, &counter, &threshold));

    /* At most DTC_AGING_MAX_DTCS DTCs age (one NVM record). A and C already do. */
    for (i = 0U; i < 123U; i++) {
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(0xD00000UL + i, 0U, "x"));
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(0xD00000UL + i, 1U));
    }
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_BUFFER_OVERFLOW,
                      dtc_database_set_aging_threshold(DTC_B, 1U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(DTC_A, 0U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_aging_threshold(DTC_B, 1U));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());      /* 509 B record */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
}

/* [EDS#827 part 2] DTC_A: 0x01 occurrence counter (pool offset 0), 0x02 aging
 * counter (no pool bytes); DTC_C: 0x02 aging counter. */
static const dtc_extdata_layout_t k_aging_ext[] = {
    { DTC_A, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
    { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER,      0U, 1U },
    { DTC_C, 0x02U, DTC_EXTDATA_AGING_COUNTER,      0U, 1U },
};
static const dtc_data_store_layout_t k_aging_layout = {
    NULL, 0U, false, k_aging_ext, 3U, true,
};

/* 19 06 <code> <rec>; resp is the answer. */
static uds_status_t send_0x19_06(uint32_t code, uint8_t rec, uds_msg_buf_t *resp)
{
    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    memset(resp, 0, sizeof(*resp));
    req.data[0] = 0x19U;
    req.data[1] = 0x06U;
    req.data[2] = (uint8_t)((code >> 16U) & 0xFFU);
    req.data[3] = (uint8_t)((code >>  8U) & 0xFFU);
    req.data[4] = (uint8_t)( code         & 0xFFU);
    req.data[5] = rec;
    req.length  = 6U;
    return uds_service_0x19_handler(&g_srv, &req, resp);
}

/* The aging counter 19 06 <code> 02 reports, 0xEE if the answer is not
 * 59 06 <code> <status> 02 <counter>. */
static uint8_t wire_counter_of(uint32_t code)
{
    uds_msg_buf_t resp;
    if ((send_0x19_06(code, 0x02U, &resp) != UDS_STATUS_OK) || (resp.length != 8U)
            || (resp.data[0] != 0x59U) || (resp.data[6] != 0x02U)
            || (resp.data[5] != status_of(code))) {
        return 0xEEU;
    }
    return resp.data[7];
}

void test_aging_counter_record_reads_the_live_counter(void)
{
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&k_aging_layout));
    TEST_ASSERT_EQUAL(0U, wire_counter_of(DTC_A));     /* present before any cycle */
    report_fail(DTC_A);
    cycle();
    TEST_ASSERT_EQUAL(0U, wire_counter_of(DTC_A));
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_EQUAL(1U, wire_counter_of(DTC_A));
    report_pass(DTC_A);
    cycle();
    report_pass(DTC_A);
    cycle();
    TEST_ASSERT_TRUE((status_of(DTC_A) & CONF) == 0U);
    zassert_equal(3U, wire_counter_of(DTC_A), "aged at the threshold, the record shows it");
    report_pass(DTC_A);
    cycle();
    zassert_equal(3U, wire_counter_of(DTC_A), "and holds there");
    TEST_ASSERT_EQUAL(counter_of(DTC_C), wire_counter_of(DTC_C));
}

void test_aging_counter_is_beside_the_pool_records(void)
{
    uds_msg_buf_t resp;

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&k_aging_layout));
    fail_then_pass_cycles(DTC_A, 2U);
    /* 19 06 <A> FF: 59 06 C0 01 00 st | 01 <occurrences 1> | 02 <counter 2> */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x19_06(DTC_A, 0xFFU, &resp));
    TEST_ASSERT_EQUAL(10U, resp.length);
    TEST_ASSERT_EQUAL_HEX8(0x01U, resp.data[6]);
    zassert_equal(1U, resp.data[7], "the occurrence counter is not overwritten by the aging record");
    TEST_ASSERT_EQUAL_HEX8(0x02U, resp.data[8]);
    TEST_ASSERT_EQUAL(2U, resp.data[9]);

    /* 19 16 02: every DTC with an aging-counter record, with its counter */
    {
        uds_msg_buf_t req;
        memset(&req, 0, sizeof(req));
        memset(&resp, 0, sizeof(resp));
        req.data[0] = 0x19U; req.data[1] = 0x16U; req.data[2] = 0x02U; req.length = 3U;
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_service_0x19_handler(&g_srv, &req, &resp));
        TEST_ASSERT_EQUAL(13U, resp.length);           /* 59 16 02 + 2 x (DTC st counter) */
        TEST_ASSERT_EQUAL_HEX8(0x01U, resp.data[4]);   /* C0 01 00: DTC_A */
        TEST_ASSERT_EQUAL(2U, resp.data[7]);
        TEST_ASSERT_EQUAL_HEX8(0x03U, resp.data[9]);   /* C0 03 00: DTC_C */
    }

    /* 0x14: the pool record goes, the aging counter reads back as 0. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x14(0xFFFFFFUL));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x19_06(DTC_A, 0xFFU, &resp));
    TEST_ASSERT_EQUAL(8U, resp.length);
    TEST_ASSERT_EQUAL_HEX8(0x02U, resp.data[6]);
    TEST_ASSERT_EQUAL(0U, resp.data[7]);
}

void test_aging_counter_is_not_kept_by_the_store(void)
{
    static const dtc_extdata_layout_t only[] = {
        { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER, 0U, 1U },
    };
    static const dtc_data_store_layout_t l = { NULL, 0U, false, only, 1U, true };
    uint8_t buf[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&l));
    fail_then_pass_cycles(DTC_A, 2U);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());
    zassert_true(nvm_store_read(NVM_KEY_DTC_EXTDATA, buf, sizeof(buf), &len) != UDS_STATUS_OK,
                 "no extended-data pool record for a counter the mirror keeps");
    TEST_ASSERT_EQUAL(2, nvm_counter_of(DTC_A));
    /* After a power cycle the record reads the restored counter. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, power_cycle());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&l));
    TEST_ASSERT_EQUAL(2U, wire_counter_of(DTC_A));
}

static uds_status_t app_bytes(uint32_t dtc, uint8_t rec, uint8_t *buf, uint16_t len)
{
    (void)dtc; (void)rec;
    if (len != 2U) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    buf[0] = 0xABU;
    buf[1] = 0xCDU;
    return UDS_STATUS_OK;
}

void test_aging_counter_leaves_the_other_records_alone(void)
{
    /* The aging rows sit at offset 0 with length 1, over DTC_A's occurrence
     * counter: capture, commit and clear must not treat them as pool bytes. */
    static const dtc_extdata_layout_t ext[] = {
        { DTC_A, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
        { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER,      0U, 1U },
        { DTC_A, 0x10U, DTC_EXTDATA_APP,                2U, 2U },
        { DTC_C, 0x02U, DTC_EXTDATA_AGING_COUNTER,      0U, 1U },
    };
    static const dtc_data_store_layout_t l = { NULL, 0U, false, ext, 4U, false };
    uds_msg_buf_t resp;

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&l));
    dtc_data_store_set_extdata_cb(app_bytes);
    report_fail(DTC_A);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x19_06(DTC_A, 0x10U, &resp));
    zassert_equal(9U, resp.length, "the app record after an aging counter is captured");
    TEST_ASSERT_EQUAL_HEX8(0xABU, resp.data[7]);
    TEST_ASSERT_EQUAL_HEX8(0xCDU, resp.data[8]);

    /* Clearing DTC_C alone keeps DTC_A's occurrence counter. */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x14(DTC_C));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, send_0x19_06(DTC_A, 0x01U, &resp));
    zassert_equal(8U, resp.length, "clearing another DTC's aging counter wipes no pool bytes");
    TEST_ASSERT_EQUAL(1U, resp.data[7]);
    dtc_data_store_set_extdata_cb(NULL);
}

void test_layout_refuses_a_misshapen_aging_counter(void)
{
    const dtc_extdata_layout_t bad[] = {
        { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER, 1U, 1U },   /* offset */
        { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER, 0U, 2U },   /* length */
        { DTC_A, 0x02U, DTC_EXTDATA_AGING_COUNTER, 0U, 0U },   /* length */
    };
    uint32_t i;

    for (i = 0U; i < (sizeof(bad) / sizeof(bad[0])); i++) {
        dtc_data_store_layout_t l = { NULL, 0U, false, &bad[i], 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "case %u", i);
    }
}

/* --------------------------------------------------------------------------
 * [EDS#860] dtc_mirror_load()'s stack, with every record present
 *
 * On the NUCLEO-H753ZI the robot example's main thread (1 KB) overflowed in
 * dtc_mirror_load() at the first boot with a stored DTC, aging counters and
 * the data-store pools in NVM: a boot loop. The 509 B mirror buffer was on
 * the stack, live under records_load(), dtc_data_store_load() and
 * aging_load(). The test runs the load on a thread whose stack it paints,
 * and measures the deepest byte used, less a thread that does nothing.
 * -------------------------------------------------------------------------- */

#define PAINT_STACK_BYTES  (64U * 1024U)
#define PAINT_BYTE         (0xA5U)
/* Kept unpainted below the thread function's own frame (the x86-64 red
 * zone is 128 B), so the repaint cannot touch a live byte. */
#define PAINT_KEEP_BYTES   (256U)
/* x86-64 -O0 (build_tests.sh), gcc 15: 811 B with the 509 B mirror buffer
 * on the stack, 299 B without it. */
#define LOAD_STACK_BUDGET  (512U)

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
static uint8_t     *s_paint_stack;
static const uint8_t *s_paint_entry;
static uds_status_t s_load_rc;

/* Runs on the painted stack. glibc's thread start has already used the
 * stack below this frame, so paint it again first, then load. */
static void *run_load(void *arg)
{
    uint8_t here = 0U;

    (void)arg;
    s_paint_entry = &here;
    memset(s_paint_stack, PAINT_BYTE,
           (size_t)(&here - s_paint_stack) - (size_t)PAINT_KEEP_BYTES);
    s_load_rc = dtc_mirror_load();
    return NULL;
}

/* How far below run_load()'s frame the load reached. 0 on a thread error. */
static size_t load_stack_depth(void)
{
    pthread_attr_t attr;
    pthread_t      th;
    size_t         i = 0U;
    size_t         depth = 0U;

    s_paint_stack = (uint8_t *)aligned_alloc(4096U, PAINT_STACK_BYTES);
    if (s_paint_stack == NULL) {
        return 0U;
    }
    memset(s_paint_stack, PAINT_BYTE, PAINT_STACK_BYTES);
    if ((pthread_attr_init(&attr) == 0) &&
        (pthread_attr_setstack(&attr, s_paint_stack, PAINT_STACK_BYTES) == 0) &&
        (pthread_create(&th, &attr, run_load, NULL) == 0) &&
        (pthread_join(th, NULL) == 0)) {
        while ((i < PAINT_STACK_BYTES) && (s_paint_stack[i] == PAINT_BYTE)) {
            i++;
        }
        depth = (size_t)(s_paint_entry - &s_paint_stack[i]);
    }
    (void)pthread_attr_destroy(&attr);
    free(s_paint_stack);
    return depth;
}

#endif

void test_mirror_load_with_every_record_fits_a_small_stack(void)
{
    size_t depth;

    /* The mirror, the first/most recent records, the pools and the aging
     * counters: every key dtc_mirror_load() reads. */
    fail_then_pass_cycles(DTC_A, 2U);
    fail_then_pass_cycles(DTC_C, 1U);
    report_fail(DTC_B);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_flush_all());

    nvm_mock_deinit();
    boot_before_load();
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    /* Sanitizer frames are not the build's frames, and ASan refuses a heap
     * block as a thread stack: the load alone, no depth. */
    (void)depth;
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));
#else
    depth = load_stack_depth();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, s_load_rc);
    TEST_ASSERT_EQUAL(2U, counter_of(DTC_A));       /* the load did restore */
    zassert_true(depth > (size_t)PAINT_KEEP_BYTES, "the thread ran");
    printf("  dtc_mirror_load() stack depth: %u B (budget %u)\n",
           (unsigned)depth, (unsigned)LOAD_STACK_BUDGET);
    zassert_true(depth <= (size_t)LOAD_STACK_BUDGET,
                 "dtc_mirror_load() used more stack than the budget");
#endif
}

void run_all_tests(void)
{
    RUN_TEST(test_counter_steps_and_threshold_clears_confirmed_and_holds);
    RUN_TEST(test_counter_holds_when_confirmed_again_without_a_failure);
    RUN_TEST(test_restore_follows_a_changed_threshold);
    RUN_TEST(test_failure_resets_the_counter);
    RUN_TEST(test_failure_after_aging_resets_the_held_counter);
    RUN_TEST(test_untested_cycle_leaves_the_counter);
    RUN_TEST(test_failed_but_not_retested_cycle_resets);
    RUN_TEST(test_pending_clears_only_after_a_tested_passed_cycle);
    RUN_TEST(test_bit1_stays_set_when_the_application_writes_0);
    RUN_TEST(test_bits_4_5_6_are_derived_from_the_reports);
    RUN_TEST(test_dtc_setting_off_refuses_and_changes_nothing);
    RUN_TEST(test_cycle_start_before_the_mirror_load_refuses);
    RUN_TEST(test_save_reset_load_keeps_counters_and_bit1);
    RUN_TEST(test_missing_aging_record_gives_counters_0);
    RUN_TEST(test_corrupt_aging_record_gives_counters_0);
    RUN_TEST(test_bit1_rise_is_a_persist_trigger);
    RUN_TEST(test_cycle_start_marks_a_write_only_on_a_change);
    RUN_TEST(test_0x14_zeroes_the_counters_and_writes_them);
    RUN_TEST(test_update_status_keeps_derived_bits);
    RUN_TEST(test_update_status_does_not_bring_back_an_aged_confirmed);
    RUN_TEST(test_aged_dtc_is_still_first_and_most_recent_confirmed);
    RUN_TEST(test_aging_threshold_api);
    RUN_TEST(test_aging_counter_record_reads_the_live_counter);
    RUN_TEST(test_aging_counter_is_beside_the_pool_records);
    RUN_TEST(test_aging_counter_is_not_kept_by_the_store);
    RUN_TEST(test_aging_counter_leaves_the_other_records_alone);
    RUN_TEST(test_layout_refuses_a_misshapen_aging_counter);
    RUN_TEST(test_mirror_load_with_every_record_fits_a_small_stack);
}
