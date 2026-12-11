// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_dtc_data_store_power.c
 * MODULE UNDER TEST: config/dtc_data_store.c persistence, written by
 *                    config/dtc_mirror.c, over platform/zephyr/nvm_store_append.c
 *                    [EDS#388]
 *
 * Uses the append backend's host-mock power-cut injection from EDS v1.33.1
 * (nvm_mock_cut_power_after(), nvm_mock_tear_next_write()), the founder's
 * condition on ⬥2: persisted snapshots add NVM writes and compactions and
 * must be proven on the fixed backend.
 *
 *   TC-DDSP-001  a record torn in the middle keeps the previous one
 *   TC-DDSP-002  power lost at every flash operation of a flush: after the
 *                reboot every key loads, each record is the old or the new
 *                capture, and the store keeps working
 *   TC-DDSP-003  power lost at every flash operation of a 0x14 clear: never
 *                a cleared status with the old records still shown
 *   TC-DDSP-004  enough captures to compact the bank: records survive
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

#define DTC_1     (0xC00100UL)
#define DID_SPEED (0x0100U)
#define MAX_CUTS  (64U)
#define TORN_RECORD_BYTES (8U + DTC_DATA_STORE_NVM_OVERHEAD + 3U)

static nvm_store_cfg_t s_cfg = {
    .flash_dev    = (const void *)1,   /* never dereferenced by the host mock */
    .flash_offset = 0U,
    .sector_size  = 1024U,
    .sector_count = 2U,
};

static uint16_t s_speed;

static uds_status_t rd_speed(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    b[0] = (uint8_t)(s_speed >> 8U);
    b[1] = (uint8_t)(s_speed & 0xFFU);
    *o = 2U;
    return UDS_STATUS_OK;
}

static const uint16_t k_dids[] = { DID_SPEED };
static const dtc_snapshot_layout_t k_snaps[] = {
    { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_dids, 0U, 2U },
};
static const dtc_extdata_layout_t k_ext[] = {
    { DTC_1, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
};
static const dtc_data_store_layout_t k_layout = { k_snaps, 1U, true, k_ext, 1U, true };

/* RAM state of every module as after a reset; flash as it is. */
static void boot_stack(void)
{
    static bool dids_done = false;

    nvm_mock_deinit();
    nvm_mock_restore_power();
    zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "mount");
    dtc_database_test_reset();
    dtc_mirror_test_reset();
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    if (!dids_done) {
        did_entry_t e;
        (void)memset(&e, 0, sizeof(e));
        e.did_id = DID_SPEED; e.access_flags = (uint8_t)DID_ACCESS_READ;
        e.data_length = 2U;   e.read_cb = rd_speed; e.description = "speed";
        (void)did_database_init();
        (void)did_database_register(&e);
        dids_done = true;
    }
    (void)dtc_database_init();
    (void)dtc_database_register(DTC_1, 0x00U, "one");
    (void)dtc_mirror_init();
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "layout");
}

static uds_status_t load(void)
{
    return dtc_mirror_load();
}

/* Snapshot value (speed) or 0 if not stored; occurrence counter or 0. */
static uint16_t snap_speed(void)
{
    uint8_t b[2] = { 0 };
    bool stored = false;
    (void)dtc_data_store_read_snapshot(0U, b, sizeof(b), &stored);
    return stored ? (uint16_t)(((uint16_t)b[0] << 8U) | b[1]) : 0U;
}

static uint8_t counter(void)
{
    uint8_t b[1] = { 0 };
    bool stored = false;
    (void)dtc_data_store_read_extdata(0U, b, sizeof(b), &stored);
    return stored ? b[0] : 0U;
}

static void fail_with(uint16_t speed)
{
    s_speed = speed;
    zassert_equal(UDS_STATUS_OK, dtc_database_set_status(DTC_1, 0x09U), "");
}

static void pass_now(void)
{
    zassert_equal(UDS_STATUS_OK, dtc_database_set_status(DTC_1, 0x08U), "");
}

/* A store with capture A (0x1111, counter 1) on flash and capture B
 * (0x2222, counter 2) in RAM only. */
static void prepare_a_flushed_b_pending(void)
{
    nvm_mock_reset();
    zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "");
    boot_stack();
    zassert_equal(UDS_STATUS_OK, load(), "");
    fail_with(0x1111U);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "A");
    pass_now();
    fail_with(0x2222U);
}

void setUp(void)
{
    nvm_mock_reset();
    s_speed = 0U;
}

void tearDown(void)
{
    nvm_mock_restore_power();
}

ZTEST_SUITE(dtc_data_store_power, NULL, NULL, NULL, NULL, NULL);

/* TC-DDSP-001 */
ZTEST(dtc_data_store_power, test_torn_record_keeps_previous)
{
    size_t bytes;

    /* The snapshot key's flash record: 8-byte record header, then 13 bytes of
     * dtc_data_store framing and 3 pool bytes = 24 = 3 write blocks. Tear it
     * after each block but the last (all 24 landed is a complete write). */
    for (bytes = 8U; bytes < TORN_RECORD_BYTES; bytes += 8U) {
        prepare_a_flushed_b_pending();
        nvm_mock_tear_next_write(bytes);   /* the first write is the snapshot key */
        zassert_not_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "torn");
        boot_stack();
        zassert_equal(UDS_STATUS_OK, load(), "a torn record is not returned, the old one is");
        zassert_equal(0x1111U, snap_speed(), "previous snapshot kept");
        zassert_equal(1U, counter(), "previous counter kept");
    }
}

/* TC-DDSP-002 */
ZTEST(dtc_data_store_power, test_power_cut_at_every_flush_operation)
{
    uint32_t cut;
    bool     completed = false;

    for (cut = 0U; (cut < MAX_CUTS) && !completed; cut++) {
        uint16_t speed;

        prepare_a_flushed_b_pending();
        nvm_mock_cut_power_after(cut);
        completed = (dtc_mirror_flush_all() == UDS_STATUS_OK);
        boot_stack();
        zassert_equal(UDS_STATUS_OK, load(), "cut %u: every key loads", cut);
        speed = snap_speed();
        zassert_true((speed == 0x1111U) || (speed == 0x2222U), "cut %u: old or new", cut);
        zassert_true((counter() == 1U) || (counter() == 2U), "cut %u: old or new", cut);
        if (completed) {
            zassert_equal(0x2222U, speed, "a completed flush is the new capture");
            zassert_equal(2U, counter(), "");
        }
        /* and the store keeps working after the cut */
        pass_now();
        fail_with(0x3333U);
        zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "cut %u: next flush", cut);
        boot_stack();
        zassert_equal(UDS_STATUS_OK, load(), "");
        zassert_equal(0x3333U, snap_speed(), "cut %u", cut);
    }
    zassert_true(completed, "the flush never completed within MAX_CUTS operations");
}

/* TC-DDSP-003 */
ZTEST(dtc_data_store_power, test_power_cut_during_clear)
{
    uint32_t cut;
    bool     completed = false;

    for (cut = 0U; (cut < MAX_CUTS) && !completed; cut++) {
        uint8_t status;

        prepare_a_flushed_b_pending();
        zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "B");
        zassert_equal(UDS_STATUS_OK, dtc_database_clear_non_permanent(), "");
        nvm_mock_cut_power_after(cut);
        completed = (dtc_mirror_clear_all() == UDS_STATUS_OK);
        boot_stack();
        zassert_equal(UDS_STATUS_OK, load(), "cut %u", cut);
        status = dtc_database_find(DTC_1)->status_byte;
        if (status == (uint8_t)DTC_STATUS_INIT_AND_CLEARED) {
            zassert_equal(0U, snap_speed(), "cut %u: cleared status shows old snapshot", cut);
            zassert_equal(0U, counter(), "cut %u: cleared status shows old counter", cut);
        } else {
            zassert_false(completed, "cut %u: a completed clear left the status", cut);
        }
    }
    zassert_true(completed, "the clear never completed within MAX_CUTS operations");
}

/* TC-DDSP-004 */
ZTEST(dtc_data_store_power, test_compaction_keeps_records)
{
    uint32_t i;

    nvm_mock_reset();
    zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "");
    boot_stack();
    for (i = 1U; i <= 60U; i++) {   /* 60 flushes of ~4 records overflow a 1 KiB bank */
        fail_with((uint16_t)i);
        zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "flush %u", i);
        pass_now();
    }
    boot_stack();
    zassert_equal(UDS_STATUS_OK, load(), "");
    zassert_equal(60U, snap_speed(), "");
    zassert_equal(60U, counter(), "");
}

void run_all_tests(void)
{
    RUN_TEST(dtc_data_store_power__test_torn_record_keeps_previous);
    RUN_TEST(dtc_data_store_power__test_power_cut_at_every_flush_operation);
    RUN_TEST(dtc_data_store_power__test_power_cut_during_clear);
    RUN_TEST(dtc_data_store_power__test_compaction_keeps_records);
}
