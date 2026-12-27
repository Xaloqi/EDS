// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_dtc_stored_data_off.c
 * MODULE UNDER TEST: config/dtc_data_store.c and SID 0x19 built with the
 *                    #388 snapshot / extended-data pools but WITHOUT the
 *                    stored-data pool (EDS_DTC_STORED_DATA_POOL_BYTES 0, the
 *                    default) [EDS#734]
 *
 * In that build the stored-data code is not compiled: the layout's
 * stored-data fields are not read, nothing is captured or written for them,
 * and 0x19 0x05 answers NRC 0x12 as before EDS#734. test_dtc_data_store and
 * test_service_0x19 are built with the pool; every module without any pool
 * proves the store-off build.
 *
 *   TC-SDO-001  a layout with stored-data fields is accepted; only its
 *               snapshots are captured; no stored-data DID is read
 *   TC-SDO-002  0x19 0x05 is NRC 0x12 for any record, also with that layout
 *   TC-SDO-003  the flush writes no NVM_KEY_DTC_STORED_DATA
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
#include "services.h"
#include "uds_comm_control.h"
#include "uds_server.h"
#include "uds_types.h"

#if EDS_DTC_STORED_DATA_ENABLED || !EDS_DTC_DATA_STORE_ENABLED
#error "test_dtc_stored_data_off is built with the #388 pools only (build_tests.sh)"
#endif

extern void nvm_mock_reset(void);
extern void dtc_mirror_test_reset(void);
extern void uds_comm_control_test_reset(void);

#define DTC_1     (0xC00100UL)
#define DID_TEMP  (0x0101U)   /* 1 byte, in the snapshot */
#define DID_OTHER (0x0102U)   /* 1 byte, only in the stored-data record */

static uint32_t s_temp_reads;
static uint32_t s_other_reads;

static uds_status_t rd_temp(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    s_temp_reads++;
    b[0] = 0x56U;
    *o = 1U;
    return UDS_STATUS_OK;
}

static uds_status_t rd_other(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n;
    s_other_reads++;
    b[0] = 0x77U;
    *o = 1U;
    return UDS_STATUS_OK;
}

static const uint16_t k_temp[]  = { DID_TEMP };
static const uint16_t k_other[] = { DID_OTHER };

static const dtc_snapshot_layout_t k_snaps[] = {
    { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp, 0U, 1U },
};
static const dtc_stored_data_layout_t k_sd[] = {
    { DTC_1, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_other, 0U, 1U },
};
/* Stored-data fields set, but this build has no stored-data pool. */
static const dtc_data_store_layout_t k_layout = {
    k_snaps, 1U, true, NULL, 0U, false, k_sd, 1U, true
};

static uds_server_ctx_t g_srv;

void setUp(void)
{
    static bool dids = false;

    nvm_mock_reset();
    (void)nvm_store_init(NULL);
    dtc_database_test_reset();
    dtc_mirror_test_reset();
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    if (!dids) {
        did_entry_t e;
        (void)did_database_init();
        (void)memset(&e, 0, sizeof(e));
        e.access_flags = (uint8_t)DID_ACCESS_READ; e.description = "t"; e.data_length = 1U;
        e.did_id = DID_TEMP;  e.read_cb = rd_temp;
        (void)did_database_register(&e);
        e.did_id = DID_OTHER; e.read_cb = rd_other;
        (void)did_database_register(&e);
        dids = true;
    }
    (void)dtc_database_init();
    (void)dtc_database_register(DTC_1, 0x00U, "one");
    (void)dtc_mirror_init();
    (void)memset(&g_srv, 0, sizeof(g_srv));
    s_temp_reads = 0U;
    s_other_reads = 0U;
}

void tearDown(void) {}

ZTEST_SUITE(dtc_stored_data_off, NULL, NULL, NULL, NULL, NULL);

/* TC-SDO-001 */
ZTEST(dtc_stored_data_off, test_stored_data_fields_are_not_read)
{
    uint8_t b[4] = { 0 };
    bool    stored = false;

    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    zassert_equal(UDS_STATUS_OK, dtc_database_set_status(DTC_1, 0x09U), "");
    zassert_equal(1U, s_temp_reads, "the snapshot DID is read");
    zassert_equal(0U, s_other_reads, "a stored-data DID is not read without the pool");
    zassert_equal(UDS_STATUS_OK, dtc_data_store_read_snapshot(0U, b, sizeof(b), &stored), "");
    zassert_true(stored, "the snapshot is captured as before");
    zassert_equal(0x56U, b[0], "");
}

/* TC-SDO-002 */
ZTEST(dtc_stored_data_off, test_0x05_is_not_supported)
{
    static const uint8_t recs[] = { 0x00U, 0x01U, 0xFEU, 0xFFU };
    uint32_t i;

    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    (void)dtc_database_set_status(DTC_1, 0x09U);
    for (i = 0U; i < sizeof(recs); i++) {
        uds_msg_buf_t req  = { 0 };
        uds_msg_buf_t resp = { 0 };
        req.data[0] = 0x19U; req.data[1] = 0x05U; req.data[2] = recs[i]; req.length = 3U;
        zassert_equal(UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP,
                      uds_service_0x19_handler(&g_srv, &req, &resp), "record 0x%02X", recs[i]);
    }
}

/* TC-SDO-003 */
ZTEST(dtc_stored_data_off, test_no_stored_data_key_is_written)
{
    uint8_t raw[NVM_MAX_RECORD_BYTES];
    size_t  len = 0U;

    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "");
    (void)dtc_database_set_status(DTC_1, 0x09U);
    zassert_equal(UDS_STATUS_OK, dtc_mirror_flush_all(), "");
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_read(NVM_KEY_DTC_SNAPSHOTS, raw, sizeof(raw), &len), "snapshots written");
    zassert_equal(UDS_STATUS_ERR_DID_NOT_FOUND,
                  nvm_store_read(NVM_KEY_DTC_STORED_DATA, raw, sizeof(raw), &len), "");
}

void run_all_tests(void)
{
    RUN_TEST(dtc_stored_data_off__test_stored_data_fields_are_not_read);
    RUN_TEST(dtc_stored_data_off__test_0x05_is_not_supported);
    RUN_TEST(dtc_stored_data_off__test_no_stored_data_key_is_written);
}
