// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * TEST SUITE: test_fault_record.c   [EDS#870]
 *
 * PURPOSE: core/eds_fault_record.c over an area in host RAM: the record's
 *          format, the store rules and the commit at boot. The Zephyr part
 *          (handler, retained area, reboot) is tests/zephyr_fault_record.
 *
 * COVERS:
 *   - the bytes of a record, against a fixed image with an independently
 *     computed CRC-16/XMODEM;
 *   - the first fault is kept; "later faults" steps and saturates;
 *   - commit: DTC status, snapshot content, mirror written, area cleared;
 *   - the area says "committing" while the DIDs are captured;
 *   - "committing" found at boot: no snapshot, no other DID read, area
 *     cleared before the DTC is set;
 *   - wrong CRC, prefix, version or state: ignored, area cleared;
 *   - a second fault with testFailed restored as 1 still takes a snapshot;
 *   - no fault: the test is reported as passed, confirmedDTC stays, and the
 *     DIDs read the last stored snapshot;
 *   - refusals: NULL, DTC not registered (area untouched), no area.
 * Linked directly (build_tests.sh direct_link_srcs_for_test): the module is
 * not in the shared archive, because it is not in a default build.
 * =============================================================================
 */

#include "unity.h"
#include "eds_fault_record.h"
#include "did_database.h"
#include "dtc_data_store.h"
#include "dtc_database.h"
#include "dtc_mirror.h"
#include "nvm_store.h"

#include <string.h>

extern void nvm_mock_reset(void);
extern void nvm_mock_deinit(void);
extern void dtc_database_test_reset(void);
extern void dtc_mirror_test_reset(void);

#define FAULT_DTC  (0xD00100UL)
#define REC_NO     (0x20U)
#define SNAP_LEN   (28U)

/* --- port ---------------------------------------------------------------- */

static uint32_t s_area[EDS_FAULT_RECORD_AREA_WORDS];
static bool     s_have_area;
static unsigned s_syncs;
static uint32_t s_cause;

volatile uint32_t *eds_fault_record_port_area(void) { return s_have_area ? s_area : NULL; }
void eds_fault_record_port_sync(void) { s_syncs++; }
uint32_t eds_fault_record_port_reset_cause(void) { return s_cause; }

static uint8_t *area_bytes(void) { return (uint8_t *)s_area; }

static bool area_is_zero(void)
{
    uint32_t i;
    for (i = 0U; i < EDS_FAULT_RECORD_AREA_WORDS; i++) {
        if (s_area[i] != 0U) { return false; }
    }
    return true;
}

/* --- an application DID in the same snapshot record ----------------------- */

static unsigned s_app_reads;
static uint8_t  s_state_at_capture;

static uds_status_t read_app(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    (void)buf_len;
    s_app_reads++;
    s_state_at_capture = area_bytes()[3];
    buf[0]   = 0xA5U;
    *out_len = 1U;
    return UDS_STATUS_OK;
}

static const eds_fault_record_cfg_t s_cfg = {
    .dtc_code = FAULT_DTC, .snapshot_record = REC_NO,
    .did_class = 0xFD00U, .did_pc = 0xFD01U, .did_thread = 0xFD02U,
    .did_count = 0xFD03U, .did_cause = 0xFD04U,
};
static const uint16_t s_dids[] = { 0xFD00U, 0xFD01U, 0xFD02U, 0xFD03U, 0xFD04U, 0x1234U };
static const dtc_snapshot_layout_t s_snap[] = {
    { FAULT_DTC, REC_NO, DTC_SNAPSHOT_UPDATE_LATEST, 6U, s_dids, 0U, SNAP_LEN },
};
static const dtc_data_store_layout_t s_layout = {
    .snapshots = s_snap, .snapshot_count = 1U, .snapshots_persist = true,
};

static void add_did(uint16_t id, uint16_t len, did_read_cb_fn cb)
{
    did_entry_t e;
    (void)memset(&e, 0, sizeof(e));
    e.did_id = id; e.access_flags = DID_ACCESS_READ; e.min_session = 1U;
    e.data_length = len; e.read_cb = cb;
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, did_database_register(&e));
}

/* A boot: RAM starts again, the area and the NVM stay. */
static void boot(void)
{
    dtc_database_test_reset();
    dtc_mirror_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_init());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_init());
    if (did_database_init() == UDS_STATUS_OK) {   /* has no reset: once per process */
        add_did(0xFD00U, 1U, eds_fault_record_read_class);
        add_did(0xFD01U, 8U, eds_fault_record_read_pc);
        add_did(0xFD02U, 12U, eds_fault_record_read_thread);
        add_did(0xFD03U, 2U, eds_fault_record_read_count);
        add_did(0xFD04U, 4U, eds_fault_record_read_cause);
        add_did(0x1234U, 1U, read_app);
    }
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(FAULT_DTC, 0U, "fatal error"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_data_store_set_layout(&s_layout));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());
}

static void fresh(void)
{
    nvm_mock_deinit();
    nvm_mock_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, nvm_store_init(NULL));
    (void)memset(s_area, 0, sizeof(s_area));
    s_have_area = true;
    s_syncs = 0U;
    s_cause = 0x00000012U;
    s_app_reads = 0U;
    s_state_at_capture = 0U;
    boot();
}

static const eds_fault_record_t s_fault = {
    .reason = 26U, .pc = 0x08041234UL, .lr = 0x0804ABCDUL, .uptime_ms = 0x00010203UL,
    .thread = { 'u', 'd', 's', '_', 'd', 'i', 'a', 'g', 0, 0, 0, 0 },
};

/* 0xEE: no such DTC. (An assertion cannot be used in a function that returns a
 * value: this Unity's return void.) */
static uint8_t status(void)
{
    dtc_entry_t e;
    return (dtc_database_get_entry(FAULT_DTC, &e) == UDS_STATUS_OK) ? e.status_byte : 0xEEU;
}

static bool snapshot(uint8_t *out)
{
    bool stored = false;
    return (dtc_data_store_read_snapshot(0U, out, SNAP_LEN, &stored) == UDS_STATUS_OK) && stored;
}

/* The result, or -1 if the commit did not return UDS_STATUS_OK. */
static int commit(void)
{
    eds_fault_record_result_t res = EDS_FAULT_RECORD_NONE;
    return (eds_fault_record_commit(&s_cfg, &res, NULL) == UDS_STATUS_OK) ? (int)res : -1;
}

static uint8_t read_class(void)
{
    uint8_t  v = 0U;
    uint16_t n = 0U;
    return ((eds_fault_record_read_class(&v, 1U, &n) == UDS_STATUS_OK) && (n == 1U)) ? v : 0xEEU;
}

/* --- format --------------------------------------------------------------- */

/* CRC: binascii.crc_hqx(image[2:62], 0). */
static const uint8_t s_image[64] = {
    0x45, 0x46, 0x01, 0x01, 0x34, 0x12, 0x04, 0x08, 0xCD, 0xAB, 0x04, 0x08,
    0x03, 0x02, 0x01, 0x00, 0x00, 0x00, 0x1A, 0x00,
    'u', 'd', 's', '_', 'd', 'i', 'a', 'g', 0, 0, 0, 0,
    [62] = 0x0DU, [63] = 0xA2U,
};

/* As the handler does it: the record, then the uptime. */
static bool store_fault(void)
{
    const bool stored = eds_fault_record_store(&s_fault);
    if (stored) { eds_fault_record_store_uptime(s_fault.uptime_ms); }
    return stored;
}

/* The record is complete and valid before the uptime is known. */
void test_record_is_valid_before_the_uptime(void)
{
    eds_fault_record_t got;

    fresh();
    TEST_ASSERT_TRUE(eds_fault_record_store(&s_fault));
    TEST_ASSERT_EQUAL(1U, s_syncs);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_fault_record_commit(&s_cfg, NULL, &got));
    TEST_ASSERT_EQUAL(26U, got.reason);
    TEST_ASSERT_EQUAL_UINT32(EDS_FAULT_RECORD_UPTIME_UNKNOWN, got.uptime_ms);
}

void test_stored_bytes(void)
{
    fresh();
    TEST_ASSERT_TRUE(store_fault());
    TEST_ASSERT_EQUAL_MEMORY(s_image, area_bytes(), sizeof(s_image));
    TEST_ASSERT_EQUAL(2U, s_syncs);
}

void test_uptime_without_record_writes_nothing(void)
{
    fresh();
    eds_fault_record_store_uptime(5U);
    TEST_ASSERT_TRUE(area_is_zero());
}

/* --- store rules ---------------------------------------------------------- */

void test_first_fault_kept(void)
{
    eds_fault_record_t second = s_fault;
    eds_fault_record_t got;

    fresh();
    second.reason = 4U;
    second.pc     = 0x1111UL;
    TEST_ASSERT_TRUE(store_fault());
    TEST_ASSERT_FALSE(eds_fault_record_store(&second));
    TEST_ASSERT_FALSE(eds_fault_record_store(&second));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_fault_record_commit(&s_cfg, NULL, &got));
    TEST_ASSERT_EQUAL(26U, got.reason);
    TEST_ASSERT_EQUAL_UINT32(s_fault.pc, got.pc);
    TEST_ASSERT_EQUAL_UINT32(s_fault.lr, got.lr);
    TEST_ASSERT_EQUAL_UINT32(s_fault.uptime_ms, got.uptime_ms);
    TEST_ASSERT_EQUAL(2U, got.later_faults);
}

void test_later_faults_saturate(void)
{
    eds_fault_record_t got;
    uint8_t  snap[SNAP_LEN];
    uint32_t i;

    fresh();
    for (i = 0U; i < 0x10005UL; i++) {
        (void)store_fault();
    }
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_fault_record_commit(&s_cfg, NULL, &got));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFU, got.later_faults);
    TEST_ASSERT_TRUE(snapshot(snap));
    TEST_ASSERT_EQUAL_HEX8(0xFFU, snap[21]);
    TEST_ASSERT_EQUAL_HEX8(0xFFU, snap[22]);
}

void test_no_area(void)
{
    fresh();
    s_have_area = false;
    TEST_ASSERT_FALSE(store_fault());
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NONE, commit());
    TEST_ASSERT_EQUAL(0U, s_syncs);
    s_have_area = true;
    TEST_ASSERT_FALSE(eds_fault_record_store(NULL));
    TEST_ASSERT_TRUE(area_is_zero());
}

/* --- commit --------------------------------------------------------------- */

void test_commit_sets_dtc_and_snapshot(void)
{
    static const uint8_t expect[SNAP_LEN] = {
        26U,
        0x08, 0x04, 0x12, 0x34, 0x08, 0x04, 0xAB, 0xCD,
        'u', 'd', 's', '_', 'd', 'i', 'a', 'g', 0, 0, 0, 0,
        0x00, 0x01,
        0x00, 0x00, 0x00, 0x12,
        0xA5,
    };
    uint8_t snap[SNAP_LEN];

    fresh();
    (void)store_fault();
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_COMMITTED, commit());
    TEST_ASSERT_EQUAL_HEX8(0x2FU, status());
    TEST_ASSERT_TRUE(snapshot(snap));
    TEST_ASSERT_EQUAL_MEMORY(expect, snap, SNAP_LEN);
    TEST_ASSERT_TRUE(area_is_zero());
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_STATE_COMMITTING, s_state_at_capture);
    TEST_ASSERT_FALSE(dtc_database_has_unsaved());   /* written, not left for the tick */
}

void test_committed_fault_survives_a_boot(void)
{
    uint8_t snap[SNAP_LEN];

    fresh();
    (void)store_fault();
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_COMMITTED, commit());
    boot();
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NONE, commit());
    /* Passed this time: testFailed clears; confirmedDTC (bit 3) stays. */
    TEST_ASSERT_EQUAL_HEX8(0x2EU, status());
    TEST_ASSERT_TRUE(snapshot(snap));
    TEST_ASSERT_EQUAL(26U, snap[0]);
    TEST_ASSERT_EQUAL(26U, read_class());            /* 0x22 still answers it */
}

void test_second_fault_takes_a_new_snapshot(void)
{
    eds_fault_record_t second = s_fault;
    uint8_t snap[SNAP_LEN];

    fresh();
    (void)store_fault();
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_COMMITTED, commit());
    second.reason = 4U;
    (void)eds_fault_record_store(&second);
    boot();
    TEST_ASSERT_EQUAL_HEX8(0x2FU, status());         /* testFailed restored as 1 */
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_COMMITTED, commit());
    TEST_ASSERT_EQUAL_HEX8(0x2FU, status());
    TEST_ASSERT_TRUE(snapshot(snap));
    TEST_ASSERT_EQUAL(4U, snap[0]);
}

void test_no_fault_ever(void)
{
    uint8_t snap[SNAP_LEN];

    fresh();
    TEST_ASSERT_EQUAL_HEX8(0x50U, status());
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NONE, commit());
    TEST_ASSERT_EQUAL_HEX8(0x00U, status());
    TEST_ASSERT_FALSE(snapshot(snap));
    TEST_ASSERT_EQUAL_HEX8(EDS_FAULT_RECORD_CLASS_NONE, read_class());
    TEST_ASSERT_FALSE(dtc_database_has_unsaved());   /* no NVM write on a clean boot */
}

void test_interrupted_commit_is_not_retried(void)
{
    eds_fault_record_result_t res;
    eds_fault_record_t got;
    uint8_t snap[SNAP_LEN];

    /* The image a commit leaves behind if it dies in the capture, plus the
     * fault that killed it. */
    fresh();
    (void)store_fault();
    area_bytes()[3] = EDS_FAULT_RECORD_STATE_COMMITTING;
    area_bytes()[62] = 0xCEU; area_bytes()[63] = 0x5DU;
    TEST_ASSERT_FALSE(store_fault());   /* valid: kept, state too */
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_STATE_COMMITTING, area_bytes()[3]);

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_fault_record_commit(&s_cfg, &res, &got));
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NO_SNAPSHOT, res);
    TEST_ASSERT_EQUAL(26U, got.reason);
    TEST_ASSERT_EQUAL(1U, got.later_faults);
    TEST_ASSERT_EQUAL_HEX8(0x2FU, status());
    TEST_ASSERT_FALSE(snapshot(snap));
    TEST_ASSERT_EQUAL(0U, s_app_reads);              /* what may have faulted is not run */
    TEST_ASSERT_TRUE(area_is_zero());
    TEST_ASSERT_EQUAL_HEX8(EDS_FAULT_RECORD_CLASS_NONE, read_class());
}

/* --- records that are ignored ---------------------------------------------- */

static void check_ignored(uint32_t offset, uint8_t flip)
{
    uint8_t snap[SNAP_LEN];

    fresh();
    (void)store_fault();
    area_bytes()[offset] ^= flip;
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NONE, commit());
    TEST_ASSERT_EQUAL_HEX8(0x00U, status());
    TEST_ASSERT_FALSE(snapshot(snap));
    TEST_ASSERT_TRUE(area_is_zero());
}

void test_any_flipped_bit_is_ignored(void)
{
    uint32_t i;
    uint32_t b;
    for (i = 0U; i < EDS_FAULT_RECORD_AREA_BYTES; i++) {
        for (b = 0U; b < 8U; b++) {
            check_ignored(i, (uint8_t)(1U << b));
        }
    }
}

void test_store_replaces_an_invalid_record(void)
{
    fresh();
    (void)memset(s_area, 0x5A, sizeof(s_area));      /* power-up content */
    TEST_ASSERT_TRUE(store_fault());
    TEST_ASSERT_EQUAL_MEMORY(s_image, area_bytes(), sizeof(s_image));
}

/* --- refusals --------------------------------------------------------------- */

void test_commit_refusals(void)
{
    eds_fault_record_cfg_t bad = s_cfg;
    eds_fault_record_result_t res = EDS_FAULT_RECORD_COMMITTED;

    fresh();
    (void)store_fault();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, eds_fault_record_commit(NULL, &res, NULL));
    TEST_ASSERT_EQUAL(EDS_FAULT_RECORD_NONE, res);
    bad.dtc_code = 0xD00200UL;
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_NOT_FOUND, eds_fault_record_commit(&bad, &res, NULL));
    TEST_ASSERT_EQUAL_MEMORY(s_image, area_bytes(), sizeof(s_image));
}

void test_did_read_refusals(void)
{
    uint8_t  buf[12];
    uint16_t n = 0U;

    fresh();
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, eds_fault_record_read_class(NULL, 1U, &n));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_NULL_PTR, eds_fault_record_read_class(buf, 1U, NULL));
    TEST_ASSERT_EQUAL(UDS_STATUS_ERR_DID_READ_FAILED, eds_fault_record_read_pc(buf, 7U, &n));
}

void setUp(void) {}
void tearDown(void) {}

void run_all_tests(void);
void run_all_tests(void)
{
    RUN_TEST(test_stored_bytes);
    RUN_TEST(test_record_is_valid_before_the_uptime);
    RUN_TEST(test_uptime_without_record_writes_nothing);
    RUN_TEST(test_first_fault_kept);
    RUN_TEST(test_later_faults_saturate);
    RUN_TEST(test_no_area);
    RUN_TEST(test_commit_sets_dtc_and_snapshot);
    RUN_TEST(test_committed_fault_survives_a_boot);
    RUN_TEST(test_second_fault_takes_a_new_snapshot);
    RUN_TEST(test_no_fault_ever);
    RUN_TEST(test_interrupted_commit_is_not_retried);
    RUN_TEST(test_any_flipped_bit_is_ignored);
    RUN_TEST(test_store_replaces_an_invalid_record);
    RUN_TEST(test_commit_refusals);
    RUN_TEST(test_did_read_refusals);
}
