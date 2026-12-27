// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_dtc_data_store.c
 * MODULE UNDER TEST: config/dtc_data_store.c, its capture in
 *                    config/dtc_database.c and its persistence in
 *                    config/dtc_mirror.c [EDS#388]
 *
 * Built with EDS_DTC_SNAPSHOT_POOL_BYTES / EDS_DTC_EXTDATA_POOL_BYTES set
 * (build_tests.sh extra_flags_for_test). The layout is written by hand here;
 * codegen writes it from YAML in D3.
 *
 *   TC-DDS-001  capture on testFailed 0 -> 1 only, not while it stays 1
 *   TC-DDS-002  update: latest overwrites, update: first keeps the first
 *   TC-DDS-003  a failing read_cb stores nothing for its record (others kept)
 *   TC-DDS-004  a read_cb returning the wrong length stores nothing
 *   TC-DDS-005  occurrence counter: one per 0 -> 1, saturates at 0xFF
 *   TC-DDS-006  application extended data: callback bytes; failure keeps old
 *   TC-DDS-007  no application callback runs under the DTC lock
 *   TC-DDS-008  ControlDTCSetting off: no transition, no capture
 *   TC-DDS-009  no layout: nothing captured, no read_cb call
 *   TC-DDS-010  0x14 of one DTC clears its records, not another DTC's
 *   TC-DDS-011  0x14 of all groups clears records; a permanent DTC keeps its
 *               own (§5.1 A4)
 *   TC-DDS-012  NVM round trip: flush, power cycle, load
 *   TC-DDS-013  a corrupt NVM record applies nothing, reports it
 *   TC-DDS-014  a record written for another layout is ignored, OK
 *   TC-DDS-015  persist: false writes no NVM key
 *   TC-DDS-016  a capture marks the mirror dirty: written within the interval
 *   TC-DDS-017  layout refusals: record numbers (Table 318, Annex D.8)
 *   TC-DDS-018  layout refusals: DTC, DID, lengths, order, packing
 *   TC-DDS-019  layout refusals: NVM budget (499 B), pool, capture buffer
 *   TC-DDS-020  a 0x14 with the store: records cleared in NVM too
 *   TC-DDS-021  a record for a larger pool (read truncated) is ignored, OK
 *
 * [EDS#734] Stored-data records (0x19 0x05), built with
 * EDS_DTC_STORED_DATA_POOL_BYTES too:
 *   TC-DDS-022  capture on testFailed 0 -> 1 only; latest vs first
 *   TC-DDS-023  one read per DID: a DID a snapshot (or an earlier stored-data
 *               record) names is copied; a failed source stores nothing and
 *               is not read again; a DID of its own is read once
 *   TC-DDS-024  a stored-data record and a snapshot with the same number on
 *               one DTC are two records (separate number spaces)
 *   TC-DDS-025  0x14 of one DTC / of all clears its stored data
 *   TC-DDS-026  NVM round trip under NVM_KEY_DTC_STORED_DATA; persist false
 *               writes no key
 *   TC-DDS-027  a corrupt stored-data record applies nothing, reports it
 *   TC-DDS-028  no callback under the DTC lock, stored data included
 *   TC-DDS-029  layout refusals: record numbers 0x00 / 0xFF, structure
 *   TC-DDS-030  layout refusals: records per DTC (all kinds), capture
 *   TC-DDS-031  layout refusals: NVM budget (499 B), pool
 *   TC-DDS-032  layout refusal: the 0x05 0xFF response over 4095 bytes
 *   TC-DDS-033  16 records on one DTC: every one captured (ok_mask bit 15)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stdbool.h>

#include "dtc_data_store.h"
#include "dtc_database.h"
#include "dtc_mirror.h"
#include "did_database.h"
#include "nvm_store.h"
#include "uds_comm_control.h"
#include "uds_types.h"

#if !EDS_DTC_STORED_DATA_ENABLED
#error "test_dtc_data_store is built with EDS_DTC_STORED_DATA_POOL_BYTES (build_tests.sh)"
#endif

extern void nvm_mock_reset(void);
extern void nvm_mock_deinit(void);
extern void dtc_mirror_test_reset(void);
extern void uds_comm_control_test_reset(void);

#define DTC_1  (0xC00100UL)
#define DTC_2  (0xC00200UL)
#define DTC_3  (0xC00300UL)   /* registered, no records */

#define DID_SPEED   (0x0100U)  /* 2 bytes */
#define DID_TEMP    (0x0101U)  /* 1 byte  */
#define DID_BROKEN  (0x0102U)  /* 1 byte, read fails */
#define DID_SHORT   (0x0103U)  /* 2 bytes, returns 1 */
#define DID_BIG     (0x0104U)  /* DID_BIG_LEN bytes */
#define DID_BIG_LEN (60U)
#define DTC_BIG_BASE (0xD00000UL)

/* --------------------------------------------------------------------------
 * DIDs: values the test sets, call counter, lock check
 * -------------------------------------------------------------------------- */

static uint16_t s_speed;
static uint8_t  s_temp;
static uint32_t s_read_calls;
static bool     s_in_lock;
static bool     s_cb_under_lock;

static uds_status_t rd_speed(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    s_read_calls++;
    s_cb_under_lock |= s_in_lock;
    b[0] = (uint8_t)(s_speed >> 8U);
    b[1] = (uint8_t)(s_speed & 0xFFU);
    *o = 2U;
    return UDS_STATUS_OK;
}

static uds_status_t rd_temp(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    s_read_calls++;
    s_cb_under_lock |= s_in_lock;
    b[0] = s_temp;
    *o = 1U;
    return UDS_STATUS_OK;
}

static uds_status_t rd_broken(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)b; (void)n; (void)o;
    s_read_calls++;
    return UDS_STATUS_ERR_DID_READ_FAILED;
}

static uds_status_t rd_short(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    b[0] = 0xEEU;
    *o = 1U;
    return UDS_STATUS_OK;
}

static uds_status_t rd_big(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    (void)memset(b, 0x3C, DID_BIG_LEN);
    *o = DID_BIG_LEN;
    return UDS_STATUS_OK;
}

static void register_dids_once(void)
{
    static bool done = false;
    static const struct { uint16_t id; uint16_t len; did_read_cb_fn cb; } k[] = {
        { DID_SPEED, 2U, rd_speed }, { DID_TEMP, 1U, rd_temp },
        { DID_BROKEN, 1U, rd_broken }, { DID_SHORT, 2U, rd_short },
        { DID_BIG, DID_BIG_LEN, rd_big },
    };
    uint32_t i;

    if (done) {
        return;
    }
    (void)did_database_init();
    for (i = 0U; i < (sizeof(k) / sizeof(k[0])); i++) {
        did_entry_t e;
        (void)memset(&e, 0, sizeof(e));
        e.did_id       = k[i].id;
        e.access_flags = (uint8_t)DID_ACCESS_READ;
        e.data_length  = k[i].len;
        e.read_cb      = k[i].cb;
        e.description  = "test";
        (void)did_database_register(&e);
    }
    done = true;
}

/* Application extended data */
static uint8_t s_app_byte;
static bool    s_app_fail;

static uds_status_t app_extdata(uint32_t dtc, uint8_t rec, uint8_t *buf, uint16_t len)
{
    (void)dtc; (void)rec;
    s_cb_under_lock |= s_in_lock;
    if (s_app_fail) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }
    (void)memset(buf, s_app_byte, len);
    return UDS_STATUS_OK;
}

static void t_lock(void)   { s_in_lock = true; }
static void t_unlock(void) { s_in_lock = false; }

/* --------------------------------------------------------------------------
 * Layouts
 * -------------------------------------------------------------------------- */

static const uint16_t k_env_dids[]    = { DID_SPEED, DID_TEMP };
static const uint16_t k_temp_dids[]   = { DID_TEMP };
static const uint16_t k_broken_dids[] = { DID_BROKEN };
static const uint16_t k_short_dids[]  = { DID_SHORT };

/* DTC_1: snapshot 0x01 latest {speed,temp}, 0x02 first {temp};
 * DTC_2: snapshot 0x01 latest {temp}, 0x05 latest {broken}.
 * DTC_1: ext 0x01 counter, 0x10 app 2 bytes; DTC_2: ext 0x01 counter. */
static const dtc_snapshot_layout_t k_snaps[] = {
    { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 2U, k_env_dids,    0U, 3U },
    { DTC_1, 0x02U, DTC_SNAPSHOT_UPDATE_FIRST,  1U, k_temp_dids,   4U, 1U },
    { DTC_2, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp_dids,   6U, 1U },
    { DTC_2, 0x05U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_broken_dids, 8U, 1U },
};
static const dtc_extdata_layout_t k_ext[] = {
    { DTC_1, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
    { DTC_1, 0x10U, DTC_EXTDATA_APP,                2U, 2U },
    { DTC_2, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 5U, 1U },
};
static const dtc_data_store_layout_t k_layout = {
    k_snaps, 4U, true, k_ext, 3U, true
};

/* --------------------------------------------------------------------------
 * Fixture
 * -------------------------------------------------------------------------- */

static void boot(bool wipe_nvm)
{
    if (wipe_nvm) {
        nvm_mock_reset();
    } else {
        nvm_mock_deinit();
    }
    (void)nvm_store_init(NULL);
    dtc_database_test_reset();
    dtc_mirror_test_reset();
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    register_dids_once();
    (void)dtc_database_init();
    (void)dtc_database_register(DTC_1, 0x00U, "one");
    (void)dtc_database_register(DTC_2, 0x00U, "two");
    (void)dtc_database_register(DTC_3, 0x00U, "three");
    (void)dtc_mirror_init();
}

void setUp(void)
{
    s_speed = 0x1234U;
    s_temp  = 0x56U;
    s_read_calls = 0U;
    s_in_lock = false;
    s_cb_under_lock = false;
    s_app_byte = 0xA5U;
    s_app_fail = false;
    dtc_database_set_lock_callbacks(NULL, NULL);
    boot(true);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "layout");
    dtc_data_store_set_extdata_cb(app_extdata);
}

void tearDown(void) {}

static int snap_index(uint32_t dtc, uint8_t rec)
{
    uint16_t i;
    for (i = 0U; i < dtc_data_store_snapshot_count(); i++) {
        const dtc_snapshot_layout_t *l = dtc_data_store_snapshot_at(i);
        if ((l->dtc_code == dtc) && (l->record_number == rec)) {
            return (int)i;
        }
    }
    return -1;
}

static int ext_index(uint32_t dtc, uint8_t rec)
{
    uint16_t i;
    for (i = 0U; i < dtc_data_store_extdata_count(); i++) {
        const dtc_extdata_layout_t *l = dtc_data_store_extdata_at(i);
        if ((l->dtc_code == dtc) && (l->record_number == rec)) {
            return (int)i;
        }
    }
    return -1;
}

/* Returns stored; copies up to 8 bytes into out. An unknown record or a
 * read error returns false and is caught by the index assertion helpers. */
static bool snap(uint32_t dtc, uint8_t rec, uint8_t *out)
{
    bool stored = false;
    int  i = snap_index(dtc, rec);
    if ((i < 0) || (dtc_data_store_read_snapshot((uint16_t)i, out, 8U, &stored) != UDS_STATUS_OK)) {
        TEST_FAIL_MESSAGE("snapshot record missing from the layout");
    }
    return stored;
}

static bool ext(uint32_t dtc, uint8_t rec, uint8_t *out)
{
    bool stored = false;
    int  i = ext_index(dtc, rec);
    if ((i < 0) || (dtc_data_store_read_extdata((uint16_t)i, out, 8U, &stored) != UDS_STATUS_OK)) {
        TEST_FAIL_MESSAGE("extended-data record missing from the layout");
    }
    return stored;
}

static void fail(uint32_t dtc)   { zassert_equal(UDS_STATUS_OK, dtc_database_set_status(dtc, 0x09U), ""); }
static void pass(uint32_t dtc)   { zassert_equal(UDS_STATUS_OK, dtc_database_set_status(dtc, 0x08U), ""); }

ZTEST_SUITE(dtc_data_store, NULL, NULL, NULL, NULL, NULL);

/* TC-DDS-001 */
ZTEST(dtc_data_store, test_capture_on_rising_edge_only)
{
    uint8_t b[8] = { 0 };

    zassert_false(snap(DTC_1, 0x01U, b), "nothing before a failure");
    fail(DTC_1);
    zassert_true(snap(DTC_1, 0x01U, b), "captured at 0 -> 1");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], ""); zassert_equal(0x56U, b[2], "");
    zassert_equal(3U, s_read_calls, "speed + temp, temp");

    s_speed = 0x9999U;
    fail(DTC_1);   /* testFailed stays 1 */
    zassert_equal(3U, s_read_calls, "no read while testFailed stays 1");
    (void)snap(DTC_1, 0x01U, b);
    zassert_equal(0x12U, b[0], "unchanged");
}

/* TC-DDS-002 */
ZTEST(dtc_data_store, test_update_latest_and_first)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    pass(DTC_1);
    s_speed = 0xBEEFU;
    s_temp  = 0x77U;
    fail(DTC_1);
    (void)snap(DTC_1, 0x01U, b);
    zassert_equal(0xBEU, b[0], "latest overwrites");
    zassert_equal(0x77U, b[2], "latest overwrites");
    (void)snap(DTC_1, 0x02U, b);
    zassert_equal(0x56U, b[0], "first keeps the first capture");
}

/* TC-DDS-003 */
ZTEST(dtc_data_store, test_read_cb_failure_stores_nothing)
{
    uint8_t b[8] = { 0 };

    fail(DTC_2);
    zassert_false(snap(DTC_2, 0x05U, b), "failed read: nothing stored");
    zassert_true(snap(DTC_2, 0x01U, b), "the DTC's other record is kept");
    zassert_equal(0x56U, b[0], "");
}

/* TC-DDS-004 */
ZTEST(dtc_data_store, test_read_cb_wrong_length_stores_nothing)
{
    static const dtc_snapshot_layout_t s[] = {
        { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_short_dids, 0U, 2U },
    };
    static const dtc_data_store_layout_t l = { s, 1U, false, NULL, 0U, false };
    uint8_t b[8] = { 0 };

    boot(true);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&l), "");
    fail(DTC_1);
    zassert_false(snap(DTC_1, 0x01U, b), "1 byte for a 2-byte DID: nothing stored");
}

/* TC-DDS-005 */
ZTEST(dtc_data_store, test_occurrence_counter)
{
    uint8_t  b[8] = { 0 };
    uint32_t i;

    zassert_false(ext(DTC_1, 0x01U, b), "not stored before a failure");
    for (i = 0U; i < 3U; i++) {
        fail(DTC_1);
        fail(DTC_1);   /* no edge: not counted */
        pass(DTC_1);
    }
    zassert_true(ext(DTC_1, 0x01U, b), "");
    zassert_equal(3U, b[0], "three 0 -> 1 transitions");
    for (i = 0U; i < 300U; i++) {
        fail(DTC_1);
        pass(DTC_1);
    }
    (void)ext(DTC_1, 0x01U, b);
    zassert_equal(0xFFU, b[0], "saturates");
}

/* TC-DDS-006 */
ZTEST(dtc_data_store, test_app_extended_data)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    zassert_true(ext(DTC_1, 0x10U, b), "");
    zassert_equal(0xA5U, b[0], ""); zassert_equal(0xA5U, b[1], "");
    pass(DTC_1);
    s_app_fail = true;
    fail(DTC_1);
    (void)ext(DTC_1, 0x10U, b);
    zassert_equal(0xA5U, b[0], "a failing callback leaves the record as it was");
    (void)ext(DTC_1, 0x01U, b);
    zassert_equal(2U, b[0], "the counter still counts");
}

/* TC-DDS-007 */
ZTEST(dtc_data_store, test_no_callback_under_lock)
{
    dtc_database_set_lock_callbacks(t_lock, t_unlock);
    fail(DTC_1);
    fail(DTC_2);
    dtc_database_set_lock_callbacks(NULL, NULL);
    zassert_true(s_read_calls > 0U, "");
    zassert_false(s_cb_under_lock, "read_cb or extended-data callback ran under the DTC lock");
}

/* TC-DDS-008 */
ZTEST(dtc_data_store, test_dtc_setting_off_no_capture)
{
    uint8_t b[8] = { 0 };

    (void)uds_comm_control_set_dtc_setting((uint8_t)UDS_DTC_SETTING_OFF);
    zassert_equal(UDS_STATUS_ERR_CONDITIONS_NOT_MET, dtc_database_set_status(DTC_1, 0x09U), "");
    zassert_equal(0U, s_read_calls, "");
    zassert_false(snap(DTC_1, 0x01U, b), "");
}

/* TC-DDS-009 */
ZTEST(dtc_data_store, test_no_layout_no_capture)
{
    boot(true);
    zassert_equal(0U, dtc_data_store_snapshot_count(), "");
    fail(DTC_1);
    zassert_equal(0U, s_read_calls, "");
}

/* TC-DDS-010 */
ZTEST(dtc_data_store, test_clear_one_dtc)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    fail(DTC_2);
    zassert_equal(UDS_STATUS_OK, dtc_database_clear_one(DTC_1), "");
    zassert_false(snap(DTC_1, 0x01U, b), "");
    zassert_false(snap(DTC_1, 0x02U, b), "");
    zassert_false(ext(DTC_1, 0x01U, b), "counter cleared");
    zassert_false(ext(DTC_1, 0x10U, b), "");
    zassert_true(snap(DTC_2, 0x01U, b), "another DTC keeps its records");
    fail(DTC_1);   /* 0x50 -> failed: a new edge */
    (void)ext(DTC_1, 0x01U, b);
    zassert_equal(1U, b[0], "counting restarts after a clear");
    (void)snap(DTC_1, 0x02U, b);
    zassert_equal(0x56U, b[0], "update: first records again after a clear");
}

/* TC-DDS-011 */
ZTEST(dtc_data_store, test_clear_all_keeps_permanent_dtc_records)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    fail(DTC_2);
    (void)dtc_database_set_permanent(DTC_2, true);
    zassert_equal(UDS_STATUS_OK, dtc_database_clear_non_permanent(), "");
    zassert_false(snap(DTC_1, 0x01U, b), "");
    zassert_true(snap(DTC_2, 0x01U, b), "permanent DTC: records kept with its status");
    zassert_true(ext(DTC_2, 0x01U, b), "");
}

/* TC-DDS-012 */
ZTEST(dtc_data_store, test_nvm_round_trip)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");

    boot(false);   /* power cycle: RAM gone, NVM kept */
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    zassert_false(snap(DTC_1, 0x01U, b), "empty before the load");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_load(), "");
    zassert_true(snap(DTC_1, 0x01U, b), "snapshot restored");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x56U, b[2], "");
    zassert_true(ext(DTC_1, 0x01U, b), "counter restored");
    zassert_equal(1U, b[0], "");
    zassert_true(ext(DTC_1, 0x10U, b), "app record restored");
    zassert_equal(0x09U, dtc_database_find(DTC_1)->status_byte, "status restored");
}

/* TC-DDS-013 */
ZTEST(dtc_data_store, test_corrupt_record_applies_nothing)
{
    uint8_t raw[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_read(NVM_KEY_DTC_SNAPSHOTS, raw, sizeof(raw), &len), "");
    raw[10] ^= 0x01U;   /* a pool byte */
    zassert_equal(UDS_STATUS_OK, nvm_store_write(NVM_KEY_DTC_SNAPSHOTS, raw, len), "");

    boot(false);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    zassert_equal(UDS_STATUS_ERR_NVM_DATA_CORRUPT, dtc_mirror_load(), "");
    zassert_false(snap(DTC_1, 0x01U, b), "nothing of a corrupt record applied");
    zassert_true(ext(DTC_1, 0x01U, b), "the other key still loads");
    zassert_equal(0x09U, dtc_database_find(DTC_1)->status_byte, "status still restored");
}

/* TC-DDS-014 */
ZTEST(dtc_data_store, test_other_layout_ignored)
{
    static const dtc_snapshot_layout_t s[] = {
        { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp_dids, 0U, 1U },
        { DTC_1, 0x02U, DTC_SNAPSHOT_UPDATE_FIRST,  1U, k_temp_dids, 2U, 1U },
        { DTC_2, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp_dids, 4U, 1U },
        { DTC_2, 0x05U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_broken_dids, 6U, 1U },
    };
    static const dtc_data_store_layout_t other = { s, 4U, true, k_ext, 3U, true };
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    boot(false);   /* a firmware update changed DTC_1's 0x01 */
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&other), "");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_load(), "another layout's record: OK");
    zassert_false(snap(DTC_1, 0x01U, b), "not applied to a different layout");
    zassert_true(ext(DTC_1, 0x01U, b), "the unchanged extended-data layout still loads");
}

/* TC-DDS-015 */
ZTEST(dtc_data_store, test_ram_only_pool_writes_no_key)
{
    static const dtc_data_store_layout_t ram = { k_snaps, 4U, false, k_ext, 3U, false };
    uint8_t raw[8];
    size_t  len = 0U;

    boot(true);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&ram), "");
    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_ERR_DID_NOT_FOUND,
                  nvm_store_read(NVM_KEY_DTC_SNAPSHOTS, raw, sizeof(raw), &len), "");
    zassert_equal(UDS_STATUS_ERR_DID_NOT_FOUND,
                  nvm_store_read(NVM_KEY_DTC_EXTDATA, raw, sizeof(raw), &len), "");
}

/* TC-DDS-016 */
ZTEST(dtc_data_store, test_capture_marks_mirror_dirty)
{
    uint8_t  raw[NVM_MAX_RECORD_BYTES];
    size_t   len = 0U;
    uint32_t i;

    /* testFailed 0 -> 1 with confirmed already 1 and testFailedSinceLastClear
     * already 1: no DTC_PERSIST_TRIGGER_MASK change, only the capture. */
    zassert_equal(UDS_STATUS_OK, dtc_database_restore_status(DTC_1, 0x28U), "");
    (void)dtc_database_take_unsaved();
    zassert_equal(UDS_STATUS_OK, dtc_database_set_status(DTC_1, 0x29U), "");
    zassert_true(dtc_database_has_unsaved(), "a capture must be written");
    for (i = 0U; i <= DTC_MIRROR_FLUSH_INTERVAL_MS; i++) {
        dtc_mirror_tick_1ms();
    }
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_read(NVM_KEY_DTC_SNAPSHOTS, raw, sizeof(raw), &len), "written");
}

/* TC-DDS-017 */
ZTEST(dtc_data_store, test_layout_record_number_ranges)
{
    static const uint8_t bad_snap[] = { 0x00U, 0xF0U, 0xFFU };
    static const uint8_t bad_ext[]  = { 0x00U, 0x90U, 0xA0U, 0xF0U, 0xFEU, 0xFFU };
    static const uint8_t good_snap[] = { 0x01U, 0xEFU, 0xF1U, 0xFEU };
    static const uint8_t good_ext[]  = { 0x01U, 0x8FU };
    uint32_t i;

    for (i = 0U; i < sizeof(bad_snap); i++) {
        dtc_snapshot_layout_t s = { DTC_1, bad_snap[i], 0U, 1U, k_temp_dids, 0U, 1U };
        dtc_data_store_layout_t l = { &s, 1U, false, NULL, 0U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "snapshot number");
    }
    for (i = 0U; i < sizeof(good_snap); i++) {
        dtc_snapshot_layout_t s = { DTC_1, good_snap[i], 0U, 1U, k_temp_dids, 0U, 1U };
        dtc_data_store_layout_t l = { &s, 1U, false, NULL, 0U, false };
        zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&l), "snapshot number");
    }
    for (i = 0U; i < sizeof(bad_ext); i++) {
        dtc_extdata_layout_t e = { DTC_1, bad_ext[i], DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "ext number");
    }
    for (i = 0U; i < sizeof(good_ext); i++) {
        dtc_extdata_layout_t e = { DTC_1, good_ext[i], DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&l), "ext number");
    }
}

/* TC-DDS-018 */
ZTEST(dtc_data_store, test_layout_structure_refusals)
{
    static const uint16_t unknown[] = { 0x7777U };
    const dtc_snapshot_layout_t bad[][2] = {
        /* unregistered DTC */
        { { 0xC0FF00UL, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { 0 } },
        /* unknown DID */
        { { DTC_1, 0x01U, 0U, 1U, unknown, 0U, 1U }, { 0 } },
        /* length is not the DIDs' sum */
        { { DTC_1, 0x01U, 0U, 2U, k_env_dids, 0U, 2U }, { 0 } },
        /* repeated record number */
        { { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U } },
        /* descending */
        { { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U } },
        /* not packed */
        { { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 3U, 1U } },
        /* unknown update rule */
        { { DTC_1, 0x01U, 7U, 1U, k_temp_dids, 0U, 1U }, { 0 } },
    };
    static const uint8_t n[] = { 1U, 1U, 1U, 2U, 2U, 2U, 1U };
    uint32_t i;

    for (i = 0U; i < (sizeof(n) / sizeof(n[0])); i++) {
        dtc_data_store_layout_t l = { bad[i], n[i], false, NULL, 0U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "case %u", i);
    }
    {
        /* records of one DTC not contiguous */
        static const dtc_snapshot_layout_t s[] = {
            { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U },
            { DTC_2, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U },
            { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 4U, 1U },
        };
        dtc_data_store_layout_t l = { s, 3U, false, NULL, 0U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "split DTC");
    }
    {
        /* an occurrence counter is one byte */
        dtc_extdata_layout_t e = { DTC_1, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 2U };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "counter length");
    }
    {
        /* [EDS#827] an aging counter needs EDS_DTC_OPERATION_CYCLE, which
         * this module is built without (test_dtc_operation_cycle has it) */
        dtc_extdata_layout_t e = { DTC_1, 0x02U, DTC_EXTDATA_AGING_COUNTER, 0U, 1U };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l),
                      "aging counter without operation cycles");
    }
    /* a refused layout leaves the previous one */
    zassert_equal(4U, dtc_data_store_snapshot_count(), "");
}

/* TC-DDS-019 */
static const uint16_t k_big_dids[] = { DID_BIG };

static bool try_big_snapshots(uint16_t dtcs, bool persist)
{
    static dtc_snapshot_layout_t s[16];
    dtc_data_store_layout_t l = { s, dtcs, persist, NULL, 0U, false };
    uint16_t i;

    for (i = 0U; i < dtcs; i++) {
        s[i].dtc_code      = DTC_BIG_BASE + ((uint32_t)i << 8U);
        s[i].record_number = 0x01U;
        s[i].update        = 0U;
        s[i].did_count     = 1U;
        s[i].dids          = k_big_dids;
        s[i].offset        = (uint16_t)(i * (1U + DID_BIG_LEN));
        s[i].length        = DID_BIG_LEN;
    }
    return dtc_data_store_set_layout(&l) == UDS_STATUS_OK;
}

ZTEST(dtc_data_store, test_layout_size_refusals)
{
    uint32_t i;

    for (i = 0U; i < 10U; i++) {
        (void)dtc_database_register(DTC_BIG_BASE + (i << 8U), 0x00U, "big");
    }
    /* 8 x 61 = 488 B fits one NVM record (512 - 13 = 499); 9 x 61 = 549 does not. */
    zassert_true(try_big_snapshots(8U, true), "488 B persisted");
    zassert_false(try_big_snapshots(9U, true), "549 B persisted is over the NVM budget");
    zassert_true(try_big_snapshots(9U, false), "549 B in RAM only is fine");
    zassert_false(try_big_snapshots(10U, false), "610 B is over this build's snapshot pool");

    {
        /* more than one capture buffer for one DTC */
        dtc_extdata_layout_t e = { DTC_1, 0x10U, DTC_EXTDATA_APP, 0U,
                                   (uint16_t)(EDS_DTC_CAPTURE_MAX_BYTES + 1U) };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "capture");
    }
    {
        /* bigger than the extended-data pool */
        dtc_extdata_layout_t e = { DTC_1, 0x10U, DTC_EXTDATA_APP, 0U,
                                   (uint16_t)EDS_DTC_EXTDATA_POOL_BYTES };
        dtc_data_store_layout_t l = { NULL, 0U, false, &e, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l), "pool");
    }
}

/* TC-DDS-020 */
ZTEST(dtc_data_store, test_clear_persists_empty_records)
{
    uint8_t b[8] = { 0 };

    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_OK, dtc_database_clear_non_permanent(), "");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_clear_all(), "");
    boot(false);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_load(), "");
    zassert_false(snap(DTC_1, 0x01U, b), "a cleared record stays cleared after a power cycle");
    zassert_false(ext(DTC_1, 0x01U, b), "");
}

/* TC-DDS-021 */
ZTEST(dtc_data_store, test_larger_record_ignored)
{
    static uint8_t raw[NVM_MAX_RECORD_BYTES];
    uint8_t b[8] = { 0 };

    (void)memset(raw, 0x11, sizeof(raw));
    raw[0] = 0x44U; raw[1] = 0x45U; raw[2] = DTC_DATA_STORE_FORMAT_VERSION;   /* 'D','E' v1 */
    raw[7] = 0x01U; raw[8] = 0xF3U;                                         /* 499 bytes */
    zassert_equal(UDS_STATUS_OK, nvm_store_write(NVM_KEY_DTC_EXTDATA, raw, sizeof(raw)), "");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_load(), "another layout's record: OK");
    zassert_false(ext(DTC_1, 0x01U, b), "nothing applied");
}

/* ==========================================================================
 * [EDS#734] Stored-data records
 * ========================================================================== */

static const uint16_t k_speed_dids[] = { DID_SPEED };

/* As k_layout, plus stored data (a number space of its own):
 * DTC_1: 0x01 latest {speed} (a DID snapshot 0x01 also reads), 0x02 first {temp};
 * DTC_2: 0x03 latest {broken} (snapshot 0x05 reads it, and fails),
 *        0x04 latest {temp} (snapshot 0x01 reads it: stored);
 * DTC_3: 0x05 latest {speed} (no other record: read for itself). */
static const dtc_stored_data_layout_t k_sd[] = {
    { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_speed_dids,  0U, 2U },
    { DTC_1, 0x02U, DTC_SNAPSHOT_UPDATE_FIRST,  1U, k_temp_dids,   3U, 1U },
    { DTC_2, 0x03U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_broken_dids, 5U, 1U },
    { DTC_2, 0x04U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp_dids,   7U, 1U },
    { DTC_3, 0x05U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_speed_dids,  9U, 2U },
};
static const dtc_data_store_layout_t k_sd_layout = {
    k_snaps, 4U, true, k_ext, 3U, true, k_sd, 5U, true
};

static int sd_index(uint32_t dtc, uint8_t rec)
{
    uint16_t i;
    for (i = 0U; i < dtc_data_store_stored_data_count(); i++) {
        const dtc_stored_data_layout_t *l = dtc_data_store_stored_data_at(i);
        if ((l->dtc_code == dtc) && (l->record_number == rec)) {
            return (int)i;
        }
    }
    return -1;
}

static bool sd(uint32_t dtc, uint8_t rec, uint8_t *out)
{
    bool stored = false;
    int  i = sd_index(dtc, rec);
    if ((i < 0) || (dtc_data_store_read_stored_data((uint16_t)i, out, 8U, &stored)
                    != UDS_STATUS_OK)) {
        TEST_FAIL_MESSAGE("stored-data record missing from the layout");
    }
    return stored;
}

static void sd_setup(void)
{
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_sd_layout), "stored-data layout");
}

/* TC-DDS-022 */
ZTEST(dtc_data_store, test_stored_data_capture_on_rising_edge)
{
    uint8_t b[8] = { 0 };

    /* setUp() registered k_layout, written positionally with six fields. */
    zassert_equal(0U, dtc_data_store_stored_data_count(),
                  "a layout written before EDS#734 has no stored data");
    sd_setup();
    zassert_false(sd(DTC_1, 0x01U, b), "nothing before a failure");
    fail(DTC_1);
    zassert_true(sd(DTC_1, 0x01U, b), "captured at 0 -> 1");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], "");
    zassert_true(sd(DTC_1, 0x02U, b), "");
    zassert_equal(0x56U, b[0], "");

    s_speed = 0x9999U;
    s_temp  = 0x77U;
    fail(DTC_1);   /* testFailed stays 1: no capture */
    (void)sd(DTC_1, 0x01U, b);
    zassert_equal(0x12U, b[0], "unchanged while testFailed stays 1");

    pass(DTC_1);
    fail(DTC_1);   /* a new edge */
    (void)sd(DTC_1, 0x01U, b);
    zassert_equal(0x99U, b[0], "latest overwrites");
    (void)sd(DTC_1, 0x02U, b);
    zassert_equal(0x56U, b[0], "first keeps the first capture");
    zassert_false(sd(DTC_2, 0x03U, b), "another DTC: nothing");
}

/* TC-DDS-023 */
ZTEST(dtc_data_store, test_stored_data_reads_each_did_once)
{
    uint8_t b[8] = { 0 };

    sd_setup();
    fail(DTC_1);
    /* snapshot 0x01 speed + temp, snapshot 0x02 temp (as without stored
     * data); stored 0x01 speed and 0x02 temp are copied, not read. */
    zassert_equal(3U, s_read_calls, "no extra read for DIDs a snapshot already read");
    zassert_true(sd(DTC_1, 0x01U, b), "copied from snapshot 0x01");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], "");

    s_read_calls = 0U;
    fail(DTC_2);
    /* snapshot 0x01 temp, snapshot 0x05 broken (fails); stored 0x03 names
     * broken: taken from the failed snapshot, so not stored, not re-read. */
    zassert_equal(2U, s_read_calls, "the failed DID is not read a second time");
    zassert_false(sd(DTC_2, 0x03U, b), "its source failed: nothing stored");
    zassert_true(sd(DTC_2, 0x04U, b), "the DTC's next stored-data record is kept");
    zassert_equal(0x56U, b[0], "");

    s_read_calls = 0U;
    fail(DTC_3);
    zassert_equal(1U, s_read_calls, "a DID only stored data names is read once");
    zassert_true(sd(DTC_3, 0x05U, b), "");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], "");
}

/* TC-DDS-024 */
ZTEST(dtc_data_store, test_stored_data_and_snapshot_numbers_are_separate)
{
    uint8_t b[8] = { 0 };

    sd_setup();
    fail(DTC_1);
    zassert_true(snap(DTC_1, 0x01U, b), "snapshot 0x01");
    zassert_equal(0x56U, b[2], "snapshot 0x01 is {speed, temp}");
    zassert_equal(2U, dtc_data_store_snapshot_at((uint16_t)snap_index(DTC_1, 0x01U))->did_count, "");
    (void)memset(b, 0, sizeof(b));
    zassert_true(sd(DTC_1, 0x01U, b), "stored data 0x01");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], "");
    zassert_equal(0x00U, b[2], "stored data 0x01 is {speed} only: 2 bytes copied");
    zassert_equal(1U, dtc_data_store_stored_data_at((uint16_t)sd_index(DTC_1, 0x01U))->did_count, "");
    zassert_equal(4U, dtc_data_store_snapshot_count(), "the snapshot table is unchanged");
}

/* TC-DDS-025 */
ZTEST(dtc_data_store, test_stored_data_cleared_with_the_dtc)
{
    uint8_t b[8] = { 0 };

    sd_setup();
    fail(DTC_1);
    fail(DTC_3);
    zassert_equal(UDS_STATUS_OK, dtc_database_clear_one(DTC_1), "");
    zassert_false(sd(DTC_1, 0x01U, b), "");
    zassert_false(sd(DTC_1, 0x02U, b), "");
    zassert_true(sd(DTC_3, 0x05U, b), "another DTC keeps its stored data");
    fail(DTC_1);
    zassert_true(sd(DTC_1, 0x02U, b), "update: first records again after a clear");

    zassert_equal(UDS_STATUS_OK, dtc_database_clear_non_permanent(), "");
    zassert_false(sd(DTC_1, 0x01U, b), "0x14 all");
    zassert_false(sd(DTC_3, 0x05U, b), "0x14 all");
}

/* TC-DDS-026 */
ZTEST(dtc_data_store, test_stored_data_nvm_round_trip)
{
    static const dtc_data_store_layout_t ram = {
        k_snaps, 4U, true, k_ext, 3U, true, k_sd, 5U, false
    };
    uint8_t raw[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;
    uint8_t b[8] = { 0 };

    sd_setup();
    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_read(NVM_KEY_DTC_STORED_DATA, raw, sizeof(raw), &len), "");
    zassert_equal(0x44U, raw[0], "'D'");
    zassert_equal(0x52U, raw[1], "'R'");
    zassert_equal(9U + 12U + 4U, len, "header + the 12-byte pool + CRC");

    boot(false);   /* power cycle */
    sd_setup();
    zassert_false(sd(DTC_1, 0x01U, b), "empty before the load");
    zassert_equal(UDS_STATUS_OK, dtc_mirror_load(), "");
    zassert_true(sd(DTC_1, 0x01U, b), "restored");
    zassert_equal(0x12U, b[0], ""); zassert_equal(0x34U, b[1], "");
    zassert_true(sd(DTC_1, 0x02U, b), "");
    zassert_false(sd(DTC_3, 0x05U, b), "not stored before: still not");

    boot(true);
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&ram), "");
    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_ERR_DID_NOT_FOUND,
                  nvm_store_read(NVM_KEY_DTC_STORED_DATA, raw, sizeof(raw), &len),
                  "stored_data_persist false writes no key");
}

/* TC-DDS-027 */
ZTEST(dtc_data_store, test_stored_data_corrupt_record_is_empty)
{
    uint8_t raw[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;
    uint8_t b[8] = { 0 };

    sd_setup();
    fail(DTC_1);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_read(NVM_KEY_DTC_STORED_DATA, raw, sizeof(raw), &len), "");
    raw[10] ^= 0x01U;   /* a pool byte */
    zassert_equal(UDS_STATUS_OK, nvm_store_write(NVM_KEY_DTC_STORED_DATA, raw, len), "");

    boot(false);
    sd_setup();
    zassert_equal(UDS_STATUS_ERR_NVM_DATA_CORRUPT, dtc_mirror_load(), "");
    zassert_false(sd(DTC_1, 0x01U, b), "nothing of a corrupt record applied");
    zassert_true(snap(DTC_1, 0x01U, b), "the snapshot key still loads");
}

/* TC-DDS-028 */
ZTEST(dtc_data_store, test_stored_data_no_callback_under_lock)
{
    sd_setup();
    dtc_database_set_lock_callbacks(t_lock, t_unlock);
    fail(DTC_3);   /* only a stored-data record reads here */
    dtc_database_set_lock_callbacks(NULL, NULL);
    zassert_equal(1U, s_read_calls, "");
    zassert_false(s_cb_under_lock, "a stored-data read_cb ran under the DTC lock");
}

/* Only for set_layout's verdict: the layout lives on this stack frame. */
static uds_status_t try_sd(const dtc_stored_data_layout_t *sdl, uint16_t n, bool persist)
{
    dtc_data_store_layout_t l = { NULL, 0U, false, NULL, 0U, false, sdl, n, persist };
    return dtc_data_store_set_layout(&l);
}

/* TC-DDS-029 */
ZTEST(dtc_data_store, test_stored_data_layout_refusals)
{
    static const uint8_t bad_rec[]  = { 0x00U, 0xFFU };
    static const uint8_t good_rec[] = { 0x01U, 0xF0U, 0xFEU };
    static const uint16_t unknown[] = { 0x7777U };
    const dtc_stored_data_layout_t bad[][2] = {
        /* unregistered DTC */
        { { 0xC0FF00UL, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { 0 } },
        /* unknown DID */
        { { DTC_1, 0x01U, 0U, 1U, unknown, 0U, 1U }, { 0 } },
        /* length is not the DIDs' sum */
        { { DTC_1, 0x01U, 0U, 2U, k_env_dids, 0U, 2U }, { 0 } },
        /* a record twice on one DTC */
        { { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U } },
        /* descending */
        { { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U } },
        /* not packed */
        { { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U }, { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 3U, 1U } },
        /* unknown update rule */
        { { DTC_1, 0x01U, 7U, 1U, k_temp_dids, 0U, 1U }, { 0 } },
        /* no DIDs */
        { { DTC_1, 0x01U, 0U, 0U, k_temp_dids, 0U, 1U }, { 0 } },
    };
    static const uint8_t n[] = { 1U, 1U, 1U, 2U, 2U, 2U, 1U, 1U };
    uint32_t i;

    for (i = 0U; i < sizeof(bad_rec); i++) {
        dtc_stored_data_layout_t r = { DTC_1, bad_rec[i], 0U, 1U, k_temp_dids, 0U, 1U };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(&r, 1U, false), "number 0x%02X", bad_rec[i]);
    }
    for (i = 0U; i < sizeof(good_rec); i++) {
        dtc_stored_data_layout_t r = { DTC_1, good_rec[i], 0U, 1U, k_temp_dids, 0U, 1U };
        zassert_equal(UDS_STATUS_OK, try_sd(&r, 1U, false), "number 0x%02X", good_rec[i]);
    }
    for (i = 0U; i < (sizeof(n) / sizeof(n[0])); i++) {
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(bad[i], n[i], false), "case %u", i);
    }
    {
        /* records of one DTC not contiguous */
        static const dtc_stored_data_layout_t r[] = {
            { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U },
            { DTC_2, 0x01U, 0U, 1U, k_temp_dids, 2U, 1U },
            { DTC_1, 0x02U, 0U, 1U, k_temp_dids, 4U, 1U },
        };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(r, 3U, false), "split DTC");
    }
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(NULL, 1U, false), "NULL table");
    /* a refused layout leaves the previous one */
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_sd_layout), "");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(bad[0], 1U, false), "");
    zassert_equal(5U, dtc_data_store_stored_data_count(), "kept");
}

/* TC-DDS-030 */
ZTEST(dtc_data_store, test_stored_data_per_dtc_limits)
{
    static dtc_stored_data_layout_t r[17];
    static const uint16_t k_wide[] = { DID_BIG, DID_SPEED, DID_SPEED, DID_SPEED };
    uint16_t i;

    for (i = 0U; i < 17U; i++) {
        r[i].dtc_code = DTC_1; r[i].record_number = (uint8_t)(i + 1U);
        r[i].update = 0U; r[i].did_count = 1U; r[i].dids = k_temp_dids;
        r[i].offset = (uint16_t)(2U * i); r[i].length = 1U;
    }
    zassert_equal(UDS_STATUS_OK, try_sd(r, 16U, false), "16 records on one DTC");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(r, 17U, false), "17 records");
    {
        /* one snapshot + 16 stored-data records = 17 on one DTC */
        static const dtc_snapshot_layout_t s[] = {
            { DTC_1, 0x01U, 0U, 1U, k_temp_dids, 0U, 1U },
        };
        dtc_data_store_layout_t l = { s, 1U, false, NULL, 0U, false, r, 16U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l),
                      "the limit counts every kind of record");
    }
    {
        /* 60 + 2 + 2 + 2 = 66 bytes on the capture buffer (64) */
        dtc_stored_data_layout_t w = { DTC_1, 0x01U, 0U, 4U, k_wide, 0U, 66U };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd(&w, 1U, false), "capture");
    }
    {
        /* 3 bytes of snapshot + 62 of stored data = 65 > 64 */
        static const uint16_t k_big_temp[] = { DID_BIG, DID_SPEED };
        static const dtc_snapshot_layout_t s[] = {
            { DTC_1, 0x01U, 0U, 2U, k_env_dids, 0U, 3U },
        };
        static const dtc_stored_data_layout_t w[] = {
            { DTC_1, 0x01U, 0U, 2U, k_big_temp, 0U, 62U },
        };
        dtc_data_store_layout_t l = { s, 1U, false, NULL, 0U, false, w, 1U, false };
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, dtc_data_store_set_layout(&l),
                      "the capture counts snapshot and stored-data bytes together");
    }
}

#define DTC_SD_BASE (0xE00000UL)

static void register_sd_dtcs(uint32_t n)
{
    uint32_t i;
    for (i = 0U; i < n; i++) {
        (void)dtc_database_register(DTC_SD_BASE + (i << 8U), 0x00U, "sd");
    }
}

/* One record per DTC, DTC_SD_BASE + i: did_count DIDs from dids, length len. */
static uds_status_t try_sd_dtcs(uint16_t dtcs, uint8_t did_count, const uint16_t *dids,
                                uint16_t len, bool persist)
{
    static dtc_stored_data_layout_t r[32];
    uint16_t i;

    for (i = 0U; i < dtcs; i++) {
        r[i].dtc_code = DTC_SD_BASE + ((uint32_t)i << 8U); r[i].record_number = 0x01U;
        r[i].update = 0U; r[i].did_count = did_count; r[i].dids = dids;
        r[i].offset = (uint16_t)(i * (1U + len)); r[i].length = len;
    }
    return try_sd(r, dtcs, persist);
}

/* TC-DDS-031 */
ZTEST(dtc_data_store, test_stored_data_size_refusals)
{
    static const uint16_t k_big_dids_sd[] = { DID_BIG };

    register_sd_dtcs(24U);
    /* 8 x 61 = 488 B fits one NVM record (499); 9 x 61 = 549 does not. */
    zassert_equal(UDS_STATUS_OK, try_sd_dtcs(8U, 1U, k_big_dids_sd, DID_BIG_LEN, true), "488 B");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  try_sd_dtcs(9U, 1U, k_big_dids_sd, DID_BIG_LEN, true), "549 B persisted");
    zassert_equal(UDS_STATUS_OK, try_sd_dtcs(9U, 1U, k_big_dids_sd, DID_BIG_LEN, false),
                  "549 B in RAM only");
    /* The pool is EDS_DTC_STORED_DATA_POOL_BYTES (1400): 23 x 61 = 1403. */
    zassert_equal(UDS_STATUS_OK, try_sd_dtcs(22U, 1U, k_big_dids_sd, DID_BIG_LEN, false), "1342 B");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM,
                  try_sd_dtcs(23U, 1U, k_big_dids_sd, DID_BIG_LEN, false), "over the pool");
}

/* TC-DDS-032 */
ZTEST(dtc_data_store, test_stored_data_0x05_response_bound)
{
    static uint16_t temps[64];
    uint32_t i;

    for (i = 0U; i < 64U; i++) {
        temps[i] = DID_TEMP;
    }
    register_sd_dtcs(24U);
    /* Per record: pool 65, 0x05 entry 6 + 2 x 64 + 64 = 198.
     * 20 DTCs: 2 + 3960 = 3962 fits; 21: 2 + 4158 = 4160 > 4095 (pool 1365 fits). */
    zassert_equal(UDS_STATUS_OK, try_sd_dtcs(20U, 64U, temps, 64U, false), "3962 B");
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, try_sd_dtcs(21U, 64U, temps, 64U, false),
                  "0x05 0xFF would be 4160 bytes");
}

/* TC-DDS-033 */
ZTEST(dtc_data_store, test_stored_data_sixteen_records_all_captured)
{
    static dtc_stored_data_layout_t r[16];
    uint8_t  b[8] = { 0 };
    uint16_t i;

    for (i = 0U; i < 16U; i++) {
        r[i].dtc_code = DTC_3; r[i].record_number = (uint8_t)(0x10U + i);
        r[i].update = 0U; r[i].did_count = 1U; r[i].dids = k_temp_dids;
        r[i].offset = (uint16_t)(2U * i); r[i].length = 1U;
    }
    static const dtc_data_store_layout_t l = { NULL, 0U, false, NULL, 0U, false, r, 16U, false };

    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&l), "");   /* kept: static */
    fail(DTC_3);
    zassert_equal(1U, s_read_calls, "one read of temp, fifteen copies");
    for (i = 0U; i < 16U; i++) {
        zassert_true(sd(DTC_3, (uint8_t)(0x10U + i), b), "record %u", i);
        zassert_equal(0x56U, b[0], "record %u", i);
    }
}

void run_all_tests(void)
{
    RUN_TEST(dtc_data_store__test_capture_on_rising_edge_only);
    RUN_TEST(dtc_data_store__test_update_latest_and_first);
    RUN_TEST(dtc_data_store__test_read_cb_failure_stores_nothing);
    RUN_TEST(dtc_data_store__test_read_cb_wrong_length_stores_nothing);
    RUN_TEST(dtc_data_store__test_occurrence_counter);
    RUN_TEST(dtc_data_store__test_app_extended_data);
    RUN_TEST(dtc_data_store__test_no_callback_under_lock);
    RUN_TEST(dtc_data_store__test_dtc_setting_off_no_capture);
    RUN_TEST(dtc_data_store__test_no_layout_no_capture);
    RUN_TEST(dtc_data_store__test_clear_one_dtc);
    RUN_TEST(dtc_data_store__test_clear_all_keeps_permanent_dtc_records);
    RUN_TEST(dtc_data_store__test_nvm_round_trip);
    RUN_TEST(dtc_data_store__test_corrupt_record_applies_nothing);
    RUN_TEST(dtc_data_store__test_other_layout_ignored);
    RUN_TEST(dtc_data_store__test_ram_only_pool_writes_no_key);
    RUN_TEST(dtc_data_store__test_capture_marks_mirror_dirty);
    RUN_TEST(dtc_data_store__test_layout_record_number_ranges);
    RUN_TEST(dtc_data_store__test_layout_structure_refusals);
    RUN_TEST(dtc_data_store__test_layout_size_refusals);
    RUN_TEST(dtc_data_store__test_clear_persists_empty_records);
    RUN_TEST(dtc_data_store__test_larger_record_ignored);
    RUN_TEST(dtc_data_store__test_stored_data_capture_on_rising_edge);
    RUN_TEST(dtc_data_store__test_stored_data_reads_each_did_once);
    RUN_TEST(dtc_data_store__test_stored_data_and_snapshot_numbers_are_separate);
    RUN_TEST(dtc_data_store__test_stored_data_cleared_with_the_dtc);
    RUN_TEST(dtc_data_store__test_stored_data_nvm_round_trip);
    RUN_TEST(dtc_data_store__test_stored_data_corrupt_record_is_empty);
    RUN_TEST(dtc_data_store__test_stored_data_no_callback_under_lock);
    RUN_TEST(dtc_data_store__test_stored_data_layout_refusals);
    RUN_TEST(dtc_data_store__test_stored_data_per_dtc_limits);
    RUN_TEST(dtc_data_store__test_stored_data_size_refusals);
    RUN_TEST(dtc_data_store__test_stored_data_0x05_response_bound);
    RUN_TEST(dtc_data_store__test_stored_data_sixteen_records_all_captured);
}
