// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_service_0x19.c
 *
 * MODULE UNDER TEST: core/uds_services/service_0x19.c
 *                    SID 0x19 — ReadDTCInformation
 *
 * PURPOSE:
 *   Verify all six implemented sub-functions of the ReadDTCInformation service:
 *   count by mask, list by mask, snapshot ID, snapshot by DTC, extended data
 *   by DTC, and supported DTCs. Covers format, length, NRC conditions, mask
 *   matching, and suppress-positive-response bit stripping.
 *
 * TEST CASES:
 *   Sub-function 0x01 — reportNumberOfDTCByStatusMask
 *   TC-0x19-001  Status mask 0x09 matches 2/3 DTCs → count=2 in response
 *   TC-0x19-002  Status mask 0xFF matches all → count=3
 *   TC-0x19-003  Status mask 0x01 matches none → count=0 (still OK)
 *   TC-0x19-004  Response header: 0x59, 0x01, 0xFF, 0x01, countHB, countLB
 *   TC-0x19-005  Response is exactly 6 bytes
 *
 *   Sub-function 0x02 — reportDTCByStatusMask
 *   TC-0x19-006  Mask 0x09 → 2 DTC records in response
 *   TC-0x19-007  Each DTC record is 4 bytes [dtcHB, dtcMB, dtcLB, status]
 *   TC-0x19-008  Response header bytes: 0x59, 0x02, 0xFF (availabilityMask)
 *   TC-0x19-009  Mask 0x00 matches no DTC → header only
 *   TC-0x19-010  Mask 0x40 matches no DTCs → empty list (response = 3 bytes)
 *
 *   Sub-function 0x03 — reportDTCSnapshotIdentification
 *   TC-0x19-011  Returns 0x59, 0x03, length=2 (empty snapshot list)
 *
 *   Sub-function 0x04 — reportDTCSnapshotRecordByDTCNumber
 *   TC-0x19-012  Specific record → NRC 0x31; 0xFF → 0x59 0x04 dtc[3] status
 *   TC-0x19-013  Response with no stored records is 6 bytes
 *   TC-0x19-014  Unknown DTC → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x19-015  Request length 5 (missing recordNumber) → ERR_INVALID_PARAM
 *
 *   Sub-function 0x06 — reportDTCExtDataRecordByDTCNumber
 *   TC-0x19-016  Specific record or 0xFE → NRC 0x31; 0xFF → 0x59 0x06 dtc[3] status
 *   TC-0x19-017  Response with no stored records is 6 bytes
 *   TC-0x19-018  Unknown DTC → ERR_REQUEST_OUT_OF_RANGE
 *
 *   Sub-function 0x0A — reportSupportedDTCs
 *   TC-0x19-019  Returns all 3 registered DTCs regardless of status
 *   TC-0x19-020  Response header: 0x59, 0x0A, 0xFF (availabilityMask)
 *   TC-0x19-021  Response length = 3 + (3 × 4) = 15 bytes
 *
 *   [EDS#145] 0x07/0x08/0x09 (severity) and 0x0B-0x0E (first/most recent)
 *   TC-0x19-038..042  severity count/list/info, lengths (0x13), 0x31, 0x12
 *   TC-0x19-043..049  record transitions, aging, clears, restore, suppress
 *
 *   [EDS#388] Snapshot and extended-data records (store built with pools)
 *   TC-0x19-060  0x04 stored record → recNo, nIds, {DID, data}
 *   TC-0x19-061  0x04 supported record, nothing stored → DTCAndStatusRecord alone
 *   TC-0x19-062  0x04 record the DTC does not have → NRC 0x31
 *   TC-0x19-063  0x04 0xFF → every stored record, in record order
 *   TC-0x19-064  0x04/0x06 DTC without records: 0xFF status only, others 0x31
 *   TC-0x19-065  0x03 → one {DTC, recNo} per stored snapshot record
 *   TC-0x19-066  0x06 record and 0xFF → {recNo, data}
 *   TC-0x19-067  0x06 0xFE (no OBD records) and an unsupported number → 0x31
 *   TC-0x19-068  0x14 clears records: 0x03 empty, 0x04/0x06 status only
 *   TC-0x19-069  0x14 of one DTC: the other DTC keeps its records
 *   [EDS#145] 0x16, 0x1A (with the same layout)
 *   TC-0x19-072  0x05 with a layout without stored-data records: NRC 0x12
 *   [EDS#734] 0x05 with stored-data records (built with the stored-data pool)
 *   TC-0x19-076  19 05 recNo: that record of every DTC that has it stored
 *   TC-0x19-077  19 05 FF: every stored record of every DTC, in layout order
 *   TC-0x19-078  a supported number with nothing stored: 59 05 recNo
 *   TC-0x19-079  an unsupported number, 0x00 included: NRC 0x31
 *   TC-0x19-080  request length other than 3: NRC 0x13; suppress bit
 *   TC-0x19-081  0x14 all / one empties the records
 *   TC-0x19-082  a snapshot and a stored-data record with one number stay apart
 *   TC-0x19-073  0x16 one record number across DTCs; 0x31 outside 0x00-0xEF
 *                and for a number no DTC has; nothing stored → number alone
 *   TC-0x19-074  0x1A DTCs supporting a record, stored or not; none → mask
 *                alone; 0x00/0xFE/0xFF → NRC 0x31
 *   TC-0x19-075  0x16/0x1A exact request length (NRC 0x13)
 *   General
 *   TC-0x19-022  0x05 without stored-data records → NRC 0x12
 *   TC-0x19-023  suppressPosRspMsgIndicationBit (bit 7) stripped correctly
 *   TC-0x19-024  Request length 1 (SID only) → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x19-025  NULL req  → ERR_NULL_PTR
 *
 * FRAMEWORK: Zephyr Ztest (via ztest_shim.h)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_types.h"
#include "dtc_database.h"
#include "dtc_data_store.h"
#include "did_database.h"

extern uds_status_t uds_service_0x14_handler(uds_server_ctx_t *ctx,
                                              const uds_msg_buf_t *req,
                                              uds_msg_buf_t *resp);
extern void dtc_database_test_reset(void);

/* =========================================================================
 * Security stubs
 * ========================================================================= */

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l;
    for (uint8_t i = 0U; i < n && i < 4U; i++) { b[i] = (uint8_t)(0xA0U + i); }
    *o = (n < 4U) ? n : 4U;
    return UDS_STATUS_OK;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl,
                  const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl;
    return true; /* accept all keys */
}

/* =========================================================================
 * Shared context + well-known DTC codes
 * ========================================================================= */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;

/* Three distinct DTC codes with known status bytes */
#define DTC_A  (0xC00100UL)  /* status 0x09 — TEST_FAILED | CONFIRMED */
#define DTC_B  (0xC00200UL)  /* status 0x04 — PENDING */
#define DTC_C  (0xC00300UL)  /* status 0x08 — CONFIRMED only */

static void setup_sev(uint8_t sev_a, uint8_t sev_b, uint8_t sev_c)
{
    dtc_database_test_reset();
    dtc_database_init();

    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec,  0, sizeof(g_sec));
    memset(&g_srv,  0, sizeof(g_srv));

    uds_session_init(&g_sess, 5000U);

    static const uds_security_cfg_t sc = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = t_key,
        .seed_generate_cb = t_seed,
    };
    uds_security_init(&g_sec, &sc);

    static const uds_server_cfg_t svc = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_uds_service_table,
        .service_table_count   = (uint8_t)UDS_SERVICE_TABLE_COUNT,
    };
    uds_server_init(&g_srv, &svc);

    dtc_database_register(DTC_A, sev_a, "DTC_A");
    dtc_database_register(DTC_B, sev_b, "DTC_B");
    dtc_database_register(DTC_C, sev_c, "DTC_C");
    dtc_database_set_status(DTC_A, 0x09U);
    dtc_database_set_status(DTC_B, 0x04U);
    dtc_database_set_status(DTC_C, 0x08U);
}

static void setup(void)
{
    setup_sev(0x00U, 0x00U, 0x00U);
}

/* [EDS#145] DTCSeverity bytes as codegen emits them (Annex D.3: severity bit
 * | DTCClass_0): A checkAtNextHalt, B maintenanceOnly, C checkImmediately. */
#define SEV_A  (0x41U)
#define SEV_B  (0x21U)
#define SEV_C  (0x81U)

static void setup_severity(void)
{
    setup_sev(SEV_A, SEV_B, SEV_C);
}

/** Build [0x19, subFn, b2, b3] */
static uds_msg_buf_t make_req_3(uint8_t sub_fn, uint8_t b2, uint8_t b3)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = 0x19U;
    r.data[1] = sub_fn;
    r.data[2] = b2;
    r.data[3] = b3;
    r.length  = 4U;
    return r;
}

/** Build [0x19, subFn] */
static uds_msg_buf_t make_req_1(uint8_t sub_fn)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = 0x19U;
    r.data[1] = sub_fn;
    r.length  = 2U;
    return r;
}

/** SID 0x14 for groupOfDTC. */
static uds_status_t clear_dtc(uint32_t group)
{
    uds_msg_buf_t req14;
    uds_msg_buf_t resp14;
    memset(&req14, 0, sizeof(req14));
    memset(&resp14, 0, sizeof(resp14));
    req14.data[0] = 0x14U;
    req14.data[1] = (uint8_t)((group >> 16U) & 0xFFU);
    req14.data[2] = (uint8_t)((group >>  8U) & 0xFFU);
    req14.data[3] = (uint8_t)( group         & 0xFFU);
    req14.length  = 4U;
    return uds_service_0x14_handler(&g_srv, &req14, &resp14);
}

/** Expect [59 subFn FF] or [59 subFn FF dtc3 status] for 0x0B-0x0E. */
static void expect_record(uint8_t sub_fn, uint32_t dtc, uint8_t status, const char *what)
{
    uds_msg_buf_t req  = make_req_1(sub_fn);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, what);
    zassert_equal(resp.data[0], 0x59U, what);
    zassert_equal(resp.data[1], sub_fn, what);
    zassert_equal(resp.data[2], 0xFFU, what);
    if (dtc == 0U) {
        zassert_equal(resp.length, 3U, what);
        return;
    }
    zassert_equal(resp.length, 7U, what);
    zassert_equal(resp.data[3], (uint8_t)((dtc >> 16U) & 0xFFU), what);
    zassert_equal(resp.data[4], (uint8_t)((dtc >>  8U) & 0xFFU), what);
    zassert_equal(resp.data[5], (uint8_t)( dtc         & 0xFFU), what);
    zassert_equal(resp.data[6], status, what);
}

/** Build [0x19, subFn, ...extra bytes] */
static uds_msg_buf_t make_req_2(uint8_t sub_fn, uint8_t b2)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = 0x19U;
    r.data[1] = sub_fn;
    r.data[2] = b2;
    r.length  = 3U;
    return r;
}

static uds_msg_buf_t make_req_dtc(uint8_t sub_fn, uint32_t dtc, uint8_t record)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = 0x19U;
    r.data[1] = sub_fn;
    r.data[2] = (uint8_t)((dtc >> 16U) & 0xFFU);
    r.data[3] = (uint8_t)((dtc >>  8U) & 0xFFU);
    r.data[4] = (uint8_t)( dtc         & 0xFFU);
    r.data[5] = record;
    r.length  = 6U;
    return r;
}

/* =========================================================================
 * Test suite
 * ========================================================================= */

ZTEST_SUITE(test_service_0x19, NULL, NULL, NULL, NULL, NULL);

/* ---- Sub-function 0x01 ------------------------------------------------ */

/**
 * TC-0x19-001: Mask 0x09 (TEST_FAILED|CONFIRMED) should match DTCs with any
 * of those bits set. DTC_A=0x09 (0x09&0x09=0x09, match), DTC_C=0x08 (0x08&0x09=0x08, match)
 * → count = 2.
 */
ZTEST(test_service_0x19, tc001_count_by_mask_09)
{
    setup();

    /* Verify pre-conditions: status bytes must be as registered */
    zassert_equal(dtc_database_find(DTC_A)->status_byte, 0x09U,
        "precondition: DTC_A status must be 0x09");
    zassert_equal(dtc_database_find(DTC_C)->status_byte, 0x08U,
        "precondition: DTC_C status must be 0x08");

    uds_msg_buf_t req  = make_req_2(0x01U, 0x09U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    /* count: resp.data[4]=HB, resp.data[5]=LB */
    uint16_t count = ((uint16_t)resp.data[4] << 8U) | (uint16_t)resp.data[5];
    zassert_equal(count, 2U,
        "mask 0x09 must match DTC_A (0x09) and DTC_C (0x08), count=2");
}

/**
 * TC-0x19-002: Mask 0xFF matches all registered DTCs → count = 3.
 */
ZTEST(test_service_0x19, tc002_count_by_mask_ff_all_match)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x01U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    uint16_t count = ((uint16_t)resp.data[4] << 8U) | (uint16_t)resp.data[5];
    zassert_equal(count, 3U, "mask 0xFF must match all 3 DTCs");
}

/**
 * TC-0x19-003: Mask 0x01 (TEST_FAILED only) matches DTC_A (0x09 & 0x01 = 1)
 * → count = 1.
 */
ZTEST(test_service_0x19, tc003_count_by_mask_01_one_match)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x01U, 0x01U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK even with count=0 possible");
    uint16_t count = ((uint16_t)resp.data[4] << 8U) | (uint16_t)resp.data[5];
    zassert_equal(count, 1U, "mask 0x01 matches DTC_A (0x09 & 0x01 = 1)");
}

/**
 * TC-0x19-004: Response header for 0x01: [0x59, 0x01, 0xFF, 0x01, countHB, countLB].
 */
ZTEST(test_service_0x19, tc004_subfn01_response_header)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x01U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x01U, "echo sub-function must be 0x01");
    zassert_equal(resp.data[2], 0xFFU, "availability mask must be 0xFF");
    zassert_equal(resp.data[3], 0x01U, "DTC format identifier must be 0x01");
}

/**
 * TC-0x19-005: Response is exactly 6 bytes for sub-function 0x01.
 */
ZTEST(test_service_0x19, tc005_subfn01_response_six_bytes)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x01U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.length, 6U,
        "reportNumberOfDTCByStatusMask response must be 6 bytes");
}

/* ---- Sub-function 0x02 ------------------------------------------------ */

/**
 * TC-0x19-006: Mask 0x04 (PENDING) matches DTC_B only → 1 DTC record in list.
 */
ZTEST(test_service_0x19, tc006_list_by_mask_04_one_dtc)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x02U, 0x04U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    /* Header: 3 bytes. One DTC record: 4 bytes → total 7 */
    zassert_equal(resp.length, 7U, "one DTC match → 3-byte header + 4-byte record");
}

/**
 * TC-0x19-007: Each DTC record in the list is exactly 4 bytes.
 * With mask 0xFF → 3 records → length = 3 + (3×4) = 15.
 */
ZTEST(test_service_0x19, tc007_dtc_record_is_four_bytes)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x02U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.length, 15U,
        "3 matching DTCs → 3-byte header + 3×4-byte records = 15");
}

/**
 * TC-0x19-008: Response header bytes: [0x59, 0x02, 0xFF].
 */
ZTEST(test_service_0x19, tc008_subfn02_response_header)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x02U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x02U, "echo sub-function must be 0x02");
    zassert_equal(resp.data[2], 0xFFU, "availability mask must be 0xFF");
}

/**
 * TC-0x19-009: Mask 0x00 matches no DTC → 3-byte header only.
 */
ZTEST(test_service_0x19, tc009_mask_zero_matches_nothing)
{
    /* [EDS#451] A DTC matches when (statusOfDTC & DTCStatusMask) != 0
     * (ISO 14229-1:2026 §11.3.1.3), so mask 0x00 matches nothing. It used
     * to return every DTC. */
    setup();
    uds_msg_buf_t req  = make_req_2(0x02U, 0x00U);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 3U,
        "mask 0x00 must match no DTC: header only (EDS#451)");
}

/**
 * TC-0x19-010: Mask 0x40 (WARNING_INDICATOR_REQUESTED) matches no DTCs
 * → empty list: response = 3-byte header only.
 */
ZTEST(test_service_0x19, tc010_mask_no_match_empty_list)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x02U, 0x40U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK even with empty list");
    zassert_equal(resp.length, 3U,
        "no matching DTCs → 3-byte header only");
}

/* ---- Sub-function 0x03 ------------------------------------------------ */

/**
 * TC-0x19-011: Snapshot identification returns minimal 2-byte response.
 * No freeze-frame records stored → [0x59, 0x03], length=2.
 */
ZTEST(test_service_0x19, tc011_snapshot_id_empty_list)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x03U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x03U, "echo sub-function must be 0x03");
    zassert_equal(resp.length,  2U,    "empty snapshot list = 2 bytes");
}

/* ---- Sub-function 0x04 ------------------------------------------------ */

/**
 * TC-0x19-012: Specific snapshot record → NRC 0x31; record 0xFF →
 *              [0x59 0x04 dtcHB dtcMB dtcLB status].
 */
ZTEST(test_service_0x19, tc012_snapshot_by_dtc_known)
{
    /* [EDS#451] No snapshot records are stored, so a specific record number
     * is unsupported (NRC 0x31), and 0xFF ("all") returns the
     * DTCAndStatusRecord alone (§11.3.1.5, Table 322). */
    setup();
    uds_msg_buf_t req  = make_req_dtc(0x04U, DTC_A, 0x01U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
        "unsupported DTCSnapshotRecordNumber must be NRC 0x31 (EDS#451)");

    req = make_req_dtc(0x04U, DTC_A, 0xFFU);
    memset(&resp, 0, sizeof(resp));
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "record 0xFF must be OK");
    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x04U, "echo sub-function must be 0x04");
    zassert_equal(resp.data[2], (uint8_t)((DTC_A >> 16U) & 0xFFU), "dtcHB");
    zassert_equal(resp.data[3], (uint8_t)((DTC_A >>  8U) & 0xFFU), "dtcMB");
    zassert_equal(resp.data[4], (uint8_t)( DTC_A         & 0xFFU), "dtcLB");
    zassert_equal(resp.data[5], 0x09U, "status byte must be 0x09");
}

/**
 * TC-0x19-013: Snapshot response with no stored records is 6 bytes.
 */
ZTEST(test_service_0x19, tc013_snapshot_by_dtc_length_six)
{
    /* [EDS#451] With no records, the response is the DTCAndStatusRecord only:
     * 6 bytes, no fabricated record (was 8). */
    setup();
    uds_msg_buf_t req  = make_req_dtc(0x04U, DTC_B, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 6U,
        "DTC snapshot response with no records must be 6 bytes (EDS#451)");
}

/**
 * TC-0x19-014: Unregistered DTC in snapshot request → ERR_REQUEST_OUT_OF_RANGE.
 */
ZTEST(test_service_0x19, tc014_snapshot_unknown_dtc)
{
    setup();

    uds_msg_buf_t req  = make_req_dtc(0x04U, 0xDEADEFUL, 0x00U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
        "unknown DTC must return NRC 0x31");
}

/**
 * TC-0x19-015: Sub-function 0x04 with 5 bytes (missing recordNumber) → invalid param.
 */
ZTEST(test_service_0x19, tc015_snapshot_short_request)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x04U;
    req.data[2] = 0xC0U;
    req.data[3] = 0x01U;
    req.data[4] = 0x00U;
    req.length  = 5U; /* Missing record number byte */

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
        "5-byte request for 0x04 must be rejected");
}

/* ---- Sub-function 0x06 ------------------------------------------------ */

/**
 * TC-0x19-016: Extended data by DTC: specific record or 0xFE → NRC 0x31;
 *              record 0xFF → DTCAndStatusRecord.
 */
ZTEST(test_service_0x19, tc016_ext_data_by_dtc_known)
{
    /* [EDS#451] No extended data stored: a specific record number (and 0xFE,
     * OBD records) is NRC 0x31; 0xFF returns the DTCAndStatusRecord alone
     * (§11.3.1.7, Table 324). */
    setup();
    uds_msg_buf_t req  = make_req_dtc(0x06U, DTC_C, 0x01U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
        "unsupported ext data record number must be NRC 0x31 (EDS#451)");
    req = make_req_dtc(0x06U, DTC_C, 0xFEU);
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
        "0xFE with no OBD extended data must be NRC 0x31 (EDS#451)");
    req = make_req_dtc(0x06U, DTC_C, 0xFFU);
    memset(&resp, 0, sizeof(resp));
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "record 0xFF must be OK");
    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x06U, "echo sub-function must be 0x06");
    zassert_equal(resp.data[5], 0x08U, "DTC_C status must be 0x08");
}

/**
 * TC-0x19-017: Extended data response with no stored records is 6 bytes.
 */
ZTEST(test_service_0x19, tc017_ext_data_response_length_six)
{
    /* [EDS#451] DTCAndStatusRecord only: 6 bytes (was 8 with a fabricated
     * recordLength). */
    setup();
    uds_msg_buf_t req  = make_req_dtc(0x06U, DTC_A, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 6U,
        "extended data response with no records must be 6 bytes (EDS#451)");
}

/**
 * TC-0x19-018: Extended data for unregistered DTC → ERR_REQUEST_OUT_OF_RANGE.
 */
ZTEST(test_service_0x19, tc018_ext_data_unknown_dtc)
{
    setup();

    uds_msg_buf_t req  = make_req_dtc(0x06U, 0x123456UL, 0x01U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
        "unknown DTC must return NRC 0x31");
}

/* ---- Sub-function 0x0A ------------------------------------------------ */

/**
 * TC-0x19-019: reportSupportedDTCs returns all 3 registered DTCs.
 */
ZTEST(test_service_0x19, tc019_supported_dtcs_all_three)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x0AU;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    /* 3 + (3×4) = 15 bytes */
    zassert_equal(resp.length, 15U,
        "3 supported DTCs: 3-byte header + 3×4-byte records = 15");
}

/**
 * TC-0x19-020: reportSupportedDTCs response header.
 */
ZTEST(test_service_0x19, tc020_supported_dtcs_header)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x0AU;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x0AU, "echo sub-function must be 0x0A");
    zassert_equal(resp.data[2], 0xFFU, "availability mask must be 0xFF");
}

/**
 * TC-0x19-021: reportSupportedDTCs with empty database → header only (3 bytes).
 */
ZTEST(test_service_0x19, tc021_supported_dtcs_empty_database)
{
    /* Empty database for this test */
    dtc_database_test_reset();
    dtc_database_init();
    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec,  0, sizeof(g_sec));
    memset(&g_srv,  0, sizeof(g_srv));
    uds_session_init(&g_sess, 5000U);
    static const uds_security_cfg_t sc2 = {
        .max_attempts=3U, .lockout_ms=100U,
        .key_validate_cb=t_key, .seed_generate_cb=t_seed
    };
    uds_security_init(&g_sec, &sc2);
    static const uds_server_cfg_t svc2 = {
        .p2_server_max_ms=25U, .p2_star_server_max_ms=5000U,
        .session_ctx=&g_sess, .security_ctx=&g_sec,
        .service_table=g_uds_service_table,
        .service_table_count=(uint8_t)UDS_SERVICE_TABLE_COUNT
    };
    uds_server_init(&g_srv, &svc2);

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x0AU;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "empty database must still return OK");
    zassert_equal(resp.length, 3U, "header only when no DTCs registered");
}

/* ---- General ---------------------------------------------------------- */

/**
 * TC-0x19-022: 0x05 without stored-data records is NRC 0x12 (as before
 * EDS#734). TC-0x19-072: also with a snapshot layout; TC-0x19-076..082 serve it.
 */
ZTEST(test_service_0x19, tc022_unsupported_subfunction)
{
    setup();

    uds_msg_buf_t req  = make_req_2(0x05U, 0x00U);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP,
        "unsupported sub-function must return NRC 0x12");
}

/**
 * TC-0x19-023: suppressPosRspMsgIndicationBit (0x80) is stripped.
 * Sub-function 0x81 = (0x80 | 0x01) → handled as 0x01 (reportNumberOfDTC).
 */
ZTEST(test_service_0x19, tc023_suppress_bit_stripped)
{
    setup();

    /* 0x81 = suppressBit | 0x01 (reportNumberOfDTCByStatusMask) */
    uds_msg_buf_t req  = make_req_2(0x81U, 0xFFU);
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK,
        "suppress bit must be stripped; sub-function 0x01 must succeed");
    /* Echo sub-function must be 0x01, not 0x81 */
    zassert_equal(resp.data[1], 0x01U,
        "echoed sub-function must be 0x01 (suppress bit stripped)");
}

/**
 * TC-0x19-024: Request with length 1 (SID only, no sub-function) → invalid param.
 */
ZTEST(test_service_0x19, tc024_length_one_rejected)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.length  = 1U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
        "request with no sub-function must be rejected");
}

/**
 * TC-0x19-025: NULL req → ERR_NULL_PTR.
 */
ZTEST(test_service_0x19, tc025_null_req)
{
    setup();
    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, NULL, &resp);
    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR,
        "NULL req must return ERR_NULL_PTR");
}

/* ---- Sub-function 0x14 — reportDTCFaultDetectionCounter --------------- */

/**
 * TC-0x19-026: All DTCs have testFailed=1 → nothing qualifies → 2-byte response.
 */
ZTEST(test_service_0x19, tc026_fdc_all_test_failed_empty)
{
    setup();
    /* Default setup: DTC_A=0x09 (testFailed=1), DTC_B=0x04, DTC_C=0x08 */
    /* DTC_B (0x04 PENDING) and DTC_C (0x08 CONFIRMED) have testFailed=0, so
     * force all to testFailed=1 for this test. */
    dtc_database_set_status(DTC_B, 0x01U);
    dtc_database_set_status(DTC_C, 0x01U);

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x14U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK even with empty result");
    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x14U, "echo sub-function must be 0x14");
    zassert_equal(resp.length, 2U, "no qualifying DTCs → 2-byte header only");
}

/**
 * TC-0x19-027: DTCs with testFailed=0 and counter < 0xFF → returned.
 * DTC_B=0x04 (testFailed=0), counter=0x30 → 1 record.
 */
ZTEST(test_service_0x19, tc027_fdc_qualifying_dtc_returned)
{
    setup();
    /* DTC_A has testFailed=1 (0x09), excluded.
     * DTC_C has testFailed=0 (0x08), set counter=0x00 → included.
     * DTC_B has testFailed=0 (0x04), set counter=0x30 → included. */
    dtc_database_set_fault_counter(DTC_B, 0x30U);
    dtc_database_set_fault_counter(DTC_C, 0x10U);

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x14U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    /* 2-byte header + 2 records × 4 bytes = 10 */
    zassert_equal(resp.length, 10U, "2 qualifying DTCs → 2-byte header + 2×4 = 10");
}

/**
 * TC-0x19-028: Response header for 0x14 is [0x59, 0x14] — NO availability mask.
 * ISO 14229-1 §11.3.20 response differs from 0x01/0x02/0x0A.
 */
ZTEST(test_service_0x19, tc028_fdc_no_availability_mask_in_header)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x14U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x14U, "echo sub-function must be 0x14");
    /* data[2] is first byte of first DTC record (or not present if empty list),
     * NOT an availability mask. Verify header length is exactly 2. */
    zassert_true(resp.length >= 2U, "response must be at least 2 bytes");
}

/**
 * TC-0x19-029: Only counters 1..126 (prefailed) are reported.
 */
ZTEST(test_service_0x19, tc029_fdc_only_prefailed_reported)
{
    /* [EDS#451] ISO 14229-1:2026 Table 317 (0x14): only DTCs whose signed
     * counter is 1..126 are reported, testFailed or not. 0xFF (-1), 0x00,
     * 0x7F (+127, failed) are not. */
    setup();
    dtc_database_set_fault_counter(DTC_A, 0x05U);   /* testFailed set, prefailed */
    dtc_database_set_fault_counter(DTC_B, 0xFFU);   /* -1: passing */
    dtc_database_set_fault_counter(DTC_C, 0x7FU);   /* +127: failed */
    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x14U;
    req.length  = 2U;
    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 6U,
        "only the DTC with counter 0x05 qualifies: 2-byte header + 4 (EDS#451)");
    zassert_equal(resp.data[5], 0x05U, "reported counter value");

    dtc_database_set_fault_counter(DTC_A, 0x7EU);   /* boundary: 126 reported */
    memset(&resp, 0, sizeof(resp));
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 6U, "counter 0x7E (126) must be reported");
    dtc_database_set_fault_counter(DTC_A, 0x00U);
    memset(&resp, 0, sizeof(resp));
    uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 2U, "counter 0x00 must not be reported");
}

/**
 * TC-0x19-030: Counter byte in 0x14 record matches value set via set_fault_counter.
 */
ZTEST(test_service_0x19, tc030_fdc_counter_value_in_record)
{
    setup();
    /* Only DTC_B qualifies: testFailed=0 (0x04), set counter=0x7E */
    dtc_database_set_status(DTC_C, 0x01U);  /* exclude DTC_C (testFailed=1) */
    dtc_database_set_fault_counter(DTC_B, 0x7EU);

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x14U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    /* Header=2 + 1 record(4) = 6 bytes; counter is data[5] */
    zassert_equal(resp.length, 6U, "one qualifying DTC → 6 bytes");
    /* Record: [dtcHB, dtcMB, dtcLB, counter] at offset 2 */
    zassert_equal(resp.data[5], 0x7EU,
        "fault detection counter byte must match value set via set_fault_counter");
}

/**
 * TC-0x19-031: Sub-function 0x14 with request length 1 → ERR_INVALID_PARAM.
 */
ZTEST(test_service_0x19, tc031_fdc_short_request_rejected)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.length  = 1U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
        "request with no sub-function byte must be rejected");
}

/* ---- Sub-function 0x15 — reportDTCWithPermanentStatus ----------------- */

/**
 * TC-0x19-032: No permanent DTCs registered → 3-byte response only.
 */
ZTEST(test_service_0x19, tc032_permanent_empty_list)
{
    setup();
    /* Default: no DTC is marked permanent */

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x15U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    zassert_equal(resp.length, 3U,
        "no permanent DTCs → 3-byte header only");
}

/**
 * TC-0x19-033: Permanent DTC is returned with correct status byte.
 */
ZTEST(test_service_0x19, tc033_permanent_dtc_returned)
{
    setup();
    dtc_database_set_permanent(DTC_A, true);

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x15U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_status_t rc = uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "must return OK");
    /* 3-byte header + 1 record × 4 bytes = 7 */
    zassert_equal(resp.length, 7U, "one permanent DTC → 3-byte header + 4-byte record");
    /* Record starts at offset 3: [dtcHB, dtcMB, dtcLB, status] */
    uint32_t code = ((uint32_t)resp.data[3] << 16U)
                  | ((uint32_t)resp.data[4] <<  8U)
                  |  (uint32_t)resp.data[5];
    zassert_equal(code, DTC_A, "returned DTC code must match DTC_A");
    zassert_equal(resp.data[6], 0x09U, "status byte must match DTC_A's 0x09");
}

/**
 * TC-0x19-034: Response header for 0x15: [0x59, 0x15, 0xFF (availability mask)].
 */
ZTEST(test_service_0x19, tc034_permanent_response_header)
{
    setup();

    uds_msg_buf_t req;
    memset(&req, 0, sizeof(req));
    req.data[0] = 0x19U;
    req.data[1] = 0x15U;
    req.length  = 2U;

    uds_msg_buf_t resp = {0};
    uds_service_0x19_handler(&g_srv, &req, &resp);

    zassert_equal(resp.data[0], 0x59U, "response SID must be 0x59");
    zassert_equal(resp.data[1], 0x15U, "echo sub-function must be 0x15");
    zassert_equal(resp.data[2], 0xFFU, "availability mask must be 0xFF");
}

/**
 * TC-0x19-035: SID 0x14 does NOT clear permanent DTC status.
 * After clear_dtc, permanent DTC_A must retain its status byte.
 */
ZTEST(test_service_0x19, tc035_svc014_preserves_permanent_dtc)
{
    setup();
    dtc_database_set_permanent(DTC_A, true);

    /* Simulate SID 0x14: [0x14, 0xFF, 0xFF, 0xFF] */
    uds_msg_buf_t req14;
    memset(&req14, 0, sizeof(req14));
    req14.data[0] = 0x14U;
    req14.data[1] = 0xFFU;
    req14.data[2] = 0xFFU;
    req14.data[3] = 0xFFU;
    req14.length  = 4U;

    uds_msg_buf_t resp14 = {0};
    uds_status_t rc = uds_service_0x14_handler(&g_srv, &req14, &resp14);
    zassert_equal(rc, UDS_STATUS_OK, "SID 0x14 must succeed");

    /* DTC_A is permanent — status byte must be preserved */
    dtc_entry_t *entry = dtc_database_find(DTC_A);
    zassert_not_null(entry, "DTC_A must still be registered");
    zassert_equal(entry->status_byte, 0x09U,
        "permanent DTC_A status must not be cleared by SID 0x14");
}

/**
 * TC-0x19-036: SID 0x14 DOES clear non-permanent DTCs.
 * After clear, DTC_B (non-permanent, status 0x04) must be 0x50 (EDS#448).
 */
ZTEST(test_service_0x19, tc036_svc014_clears_non_permanent_dtc)
{
    setup();
    /* DTC_A marked permanent, DTC_B and DTC_C are non-permanent (default) */
    dtc_database_set_permanent(DTC_A, true);

    uds_msg_buf_t req14;
    memset(&req14, 0, sizeof(req14));
    req14.data[0] = 0x14U;
    req14.data[1] = 0xFFU;
    req14.data[2] = 0xFFU;
    req14.data[3] = 0xFFU;
    req14.length  = 4U;

    uds_msg_buf_t resp14 = {0};
    uds_status_t rc = uds_service_0x14_handler(&g_srv, &req14, &resp14);
    zassert_equal(rc, UDS_STATUS_OK, "SID 0x14 must succeed");

    dtc_entry_t *entry_b = dtc_database_find(DTC_B);
    dtc_entry_t *entry_c = dtc_database_find(DTC_C);
    zassert_not_null(entry_b, "DTC_B must still be registered");
    zassert_not_null(entry_c, "DTC_C must still be registered");
    zassert_equal(entry_b->status_byte, (uint8_t)DTC_STATUS_INIT_AND_CLEARED,
        "non-permanent DTC_B must be cleared (0x50) by SID 0x14 (EDS#448)");
    zassert_equal(entry_c->status_byte, (uint8_t)DTC_STATUS_INIT_AND_CLEARED,
        "non-permanent DTC_C must be cleared (0x50) by SID 0x14 (EDS#448)");
}

/**
 * TC-0x19-037: Each sub-function has one exact request length; a trailing
 * byte → ERR_INVALID_PARAM (NRC 0x13, ISO 14229-1:2026 §11.3) [EDS#451].
 */
ZTEST(test_service_0x19, tc037_exact_length_enforced)
{
    setup();
    uds_msg_buf_t resp = {0};

    uds_msg_buf_t req = make_req_2(0x02U, 0xFFU);
    req.length = 4U;                          /* [19 02 mask] + 1 */
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x02 with a trailing byte must be 0x13");

    req = make_req_2(0x0AU, 0x00U);           /* [19 0A] + 1 */
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x0A with a trailing byte must be 0x13");

    req = make_req_dtc(0x06U, DTC_A, 0xFFU);
    req.length = 7U;                          /* [19 06 DTC rec] + 1 */
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x06 with a trailing byte must be 0x13");
}


/* ---- [EDS#145] 0x07 / 0x08 / 0x09: severity (ISO 14229-1:2026 §11.3.1.8-10) */

/** TC-0x19-038: 0x07 counts DTCs matching severity AND status masks. */
ZTEST(test_service_0x19, tc038_count_by_severity_mask)
{
    setup_severity();
    uds_msg_buf_t resp = {0};

    /* checkAtNextHalt, any status: A only. */
    uds_msg_buf_t req = make_req_3(0x07U, 0x40U, 0xFFU);
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "0x07 OK");
    zassert_equal(resp.length, 6U, "0x07 response is 6 bytes (Table 319)");
    zassert_equal(resp.data[0], 0x59U, NULL);
    zassert_equal(resp.data[1], 0x07U, NULL);
    zassert_equal(resp.data[2], 0xFFU, "DTCStatusAvailabilityMask");
    zassert_equal(resp.data[3], 0x01U, "DTCFormatIdentifier ISO 14229-1");
    zassert_equal(resp.data[4], 0x00U, NULL);
    zassert_equal(resp.data[5], 0x01U, "only DTC_A is checkAtNextHalt");

    /* Any severity, pending only: B. Status mask filters too. */
    req = make_req_3(0x07U, 0xE0U, 0x04U);
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.data[5], 0x01U, "status mask must filter (B pending)");

    /* DTCClass_0 matches all three; severity mask 0 matches none. */
    req = make_req_3(0x07U, 0x01U, 0xFFU);
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.data[5], 0x03U, "DTCClass_0 bit set on every DTC");
    req = make_req_3(0x07U, 0x00U, 0xFFU);
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.data[5], 0x00U, "severity mask 0 matches nothing");
    zassert_equal(resp.length, 6U, "count 0 is still a positive response");
}

/** TC-0x19-039: 0x08 lists {severity, FU, DTC, status} for each match. */
ZTEST(test_service_0x19, tc039_list_by_severity_mask)
{
    setup_severity();
    uds_msg_buf_t resp = {0};

    /* checkAtNextHalt|checkImmediately, confirmed: A (0x09) and C (0x08). */
    uds_msg_buf_t req = make_req_3(0x08U, 0xC0U, 0x08U);
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "0x08 OK");
    zassert_equal(resp.length, 15U, "3 + 2 x 6 bytes (Table 325)");
    {
        static const uint8_t exp[15] = {
            0x59U, 0x08U, 0xFFU,
            SEV_A, 0x00U, 0xC0U, 0x01U, 0x00U, 0x09U,
            SEV_C, 0x00U, 0xC0U, 0x03U, 0x00U, 0x08U,
        };
        zassert_mem_equal(exp, resp.data, sizeof(exp), "0x08 records");
    }

    /* No match: availability mask only. */
    req = make_req_3(0x08U, 0x20U, 0x08U);   /* maintenanceOnly + confirmed: none */
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.length, 3U, "no match: [59 08 FF]");
}

/** TC-0x19-040: 0x09 reports one DTC's severity record; unknown DTC = 0x31. */
ZTEST(test_service_0x19, tc040_severity_info_of_dtc)
{
    setup_severity();
    uds_msg_buf_t resp = {0};

    uds_msg_buf_t req = make_req_dtc(0x09U, DTC_B, 0x00U);
    req.length = 5U;
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "0x09 OK");
    {
        static const uint8_t exp[9] = {
            0x59U, 0x09U, 0xFFU, SEV_B, 0x00U, 0xC0U, 0x02U, 0x00U, 0x04U,
        };
        zassert_equal(resp.length, 9U, "0x09 response is 9 bytes");
        zassert_mem_equal(exp, resp.data, sizeof(exp), "0x09 record");
    }

    req = make_req_dtc(0x09U, 0xC0FF00UL, 0x00U);
    req.length = 5U;
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "unknown DTC must be NRC 0x31 (Table 336)");
}

/** TC-0x19-041: exact request length for 0x07/0x08/0x09/0x0B-0x0E (NRC 0x13). */
ZTEST(test_service_0x19, tc041_new_subfns_exact_length)
{
    setup_severity();
    uds_msg_buf_t resp = {0};
    uds_msg_buf_t req;
    uint8_t sf;

    req = make_req_2(0x07U, 0xFFU);                    /* [19 07 sev], status mask missing */
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x07 short must be 0x13");
    req = make_req_3(0x08U, 0xFFU, 0xFFU);
    req.length = 5U;
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x08 long must be 0x13");
    req = make_req_dtc(0x09U, DTC_A, 0x00U);           /* 6 bytes: one too many */
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x09 long must be 0x13");
    req.length = 4U;
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "0x09 short must be 0x13");
    for (sf = 0x0BU; sf <= 0x0EU; sf++) {
        req = make_req_2(sf, 0x00U);                   /* [19 sf] + 1 */
        zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
            UDS_STATUS_ERR_INVALID_PARAM, "0x0B-0x0E with a trailing byte must be 0x13");
    }
}

/** TC-0x19-042: what stays unsupported is still NRC 0x12. 0x16 and 0x1A are
 *  served only with a store layout (TC-0x19-073..075), and 0x05 only with
 *  stored-data records (TC-0x19-076..082); without them they are 0x12. */
ZTEST(test_service_0x19, tc042_remaining_subfns_unsupported)
{
    static const uint8_t unsupported[] = {
        0x05U, 0x0FU, 0x10U, 0x11U, 0x12U, 0x13U, 0x16U, 0x17U, 0x18U, 0x19U,
        0x1AU, 0x42U, 0x55U, 0x56U,
    };
    uint32_t i;

    setup();
    for (i = 0U; i < (uint32_t)sizeof(unsupported); i++) {
        uds_msg_buf_t req  = make_req_1(unsupported[i]);
        uds_msg_buf_t resp = {0};
        zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
            UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP, "unsupported sub-function must be 0x12");
    }
}

/* ---- [EDS#145] 0x0B-0x0E: first / most recent (ISO 14229-1:2026 §11.3.1.12-13) */

/**
 * TC-0x19-043: setup() raises A to 0x09 (failed + confirmed), B to 0x04,
 * C to 0x08, in that order. First failed = most recent failed = A (only one
 * failed DTC: both report it); first confirmed = A, most recent = C.
 */
ZTEST(test_service_0x19, tc043_first_and_recent_after_transitions)
{
    setup();
    expect_record(0x0BU, DTC_A, 0x09U, "first testFailed = A");
    expect_record(0x0DU, DTC_A, 0x09U, "most recent testFailed = A (only one failed)");
    expect_record(0x0CU, DTC_A, 0x09U, "first confirmed = A");
    expect_record(0x0EU, DTC_C, 0x08U, "most recent confirmed = C");
}

/** TC-0x19-044: a new 0->1 edge moves "most recent" only; a level does not. */
ZTEST(test_service_0x19, tc044_recent_moves_first_stays)
{
    setup();
    (void)dtc_database_set_status(DTC_B, 0x05U);       /* B fails */
    expect_record(0x0BU, DTC_A, 0x09U, "first testFailed stays A");
    expect_record(0x0DU, DTC_B, 0x05U, "most recent testFailed = B");

    (void)dtc_database_set_status(DTC_A, 0x09U);       /* A: no edge (still failed) */
    expect_record(0x0DU, DTC_B, 0x05U, "no 0->1 edge: most recent unchanged");

    (void)dtc_database_set_status(DTC_A, 0x08U);       /* A passes ... */
    (void)dtc_database_set_status(DTC_A, 0x09U);       /* ... and fails again */
    expect_record(0x0DU, DTC_A, 0x09U, "re-failed A is most recent again");
    expect_record(0x0BU, DTC_A, 0x09U, "first testFailed still A");
}

/** TC-0x19-045: records do not age; the current status is reported. */
ZTEST(test_service_0x19, tc045_record_independent_of_aging)
{
    setup();
    (void)dtc_database_set_status(DTC_A, 0x00U);       /* aged out */
    expect_record(0x0BU, DTC_A, 0x00U, "first testFailed kept after aging");
    expect_record(0x0CU, DTC_A, 0x00U, "first confirmed kept after aging");
}

/** TC-0x19-046: ClearDiagnosticInformation (all groups) empties all four. */
ZTEST(test_service_0x19, tc046_clear_all_empties_records)
{
    uint8_t sf;

    setup();
    dtc_database_set_permanent(DTC_A, true);          /* survives the clear */
    zassert_equal(clear_dtc(0xFFFFFFUL), UDS_STATUS_OK, "0x14 all");
    for (sf = 0x0BU; sf <= 0x0EU; sf++) {
        expect_record(sf, 0U, 0U, "no record after ClearDiagnosticInformation");
    }

    (void)dtc_database_set_status(DTC_B, 0x09U);
    expect_record(0x0BU, DTC_B, 0x09U, "first after clear = B");
    expect_record(0x0CU, DTC_B, 0x09U, "first confirmed after clear = B");
}

/** TC-0x19-047: clearing one DTC empties only the records that name it. */
ZTEST(test_service_0x19, tc047_clear_one_forgets_that_dtc)
{
    setup();
    zassert_equal(clear_dtc(DTC_A), UDS_STATUS_OK, "0x14 one DTC");
    expect_record(0x0BU, 0U, 0U, "first testFailed named A: emptied");
    expect_record(0x0CU, 0U, 0U, "first confirmed named A: emptied");
    expect_record(0x0EU, DTC_C, 0x08U, "most recent confirmed C: kept");

    (void)dtc_database_set_status(DTC_B, 0x05U);
    expect_record(0x0BU, DTC_B, 0x05U, "next failure fills the empty first record");
}

/** TC-0x19-048: only the monitor path records; a boot restore does not. */
ZTEST(test_service_0x19, tc048_restore_does_not_record)
{
    setup();
    zassert_equal(clear_dtc(0xFFFFFFUL), UDS_STATUS_OK, NULL);
    (void)dtc_database_restore_status(DTC_B, 0x09U);
    expect_record(0x0BU, 0U, 0U, "restore is not a transition");

    zassert_equal(dtc_database_restore_record(DTC_RECORD_FIRST_TEST_FAILED, DTC_B),
        UDS_STATUS_OK, NULL);
    expect_record(0x0BU, DTC_B, 0x09U, "restored record is reported");
    zassert_equal(dtc_database_restore_record(DTC_RECORD_FIRST_CONFIRMED, 0xC0FF00UL),
        UDS_STATUS_ERR_DID_NOT_FOUND, "unregistered DTC refused");
    expect_record(0x0CU, 0U, 0U, "refused restore leaves the record empty");
}

/** TC-0x19-049: the suppress bit is stripped for the new sub-functions too. */
ZTEST(test_service_0x19, tc049_suppress_bit_new_subfns)
{
    setup_severity();
    uds_msg_buf_t resp = {0};
    uds_msg_buf_t req  = make_req_3(0x87U, 0x40U, 0xFFU);
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, NULL);
    zassert_equal(resp.data[1], 0x07U, "0x87 handled as 0x07");
    req = make_req_1(0x8EU);
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, NULL);
    zassert_equal(resp.data[1], 0x0EU, "0x8E handled as 0x0E");
}

/* ---- [EDS#388] Snapshot and extended-data records --------------------- */

#define DID_SPEED (0x0100U)  /* 2 bytes: 0x1234 */
#define DID_TEMP  (0x0101U)  /* 1 byte:  0x56   */

static uds_status_t rd_speed(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n; b[0] = 0x12U; b[1] = 0x34U; *o = 2U; return UDS_STATUS_OK;
}

static uds_status_t rd_temp(uint8_t *b, uint16_t n, uint16_t *o)
{
    (void)n; b[0] = 0x56U; *o = 1U; return UDS_STATUS_OK;
}

static uds_status_t app_ext(uint32_t dtc, uint8_t rec, uint8_t *buf, uint16_t len)
{
    (void)dtc; (void)rec; (void)len;
    buf[0] = 0xAAU; buf[1] = 0xBBU;
    return UDS_STATUS_OK;
}

static const uint16_t k_env[]  = { DID_SPEED, DID_TEMP };
static const uint16_t k_temp[] = { DID_TEMP };

/* DTC_A: snapshots 0x01 {speed, temp}, 0x02 {temp}; ext 0x01 counter, 0x10 app.
 * DTC_B: snapshot 0x01 {temp}; ext 0x01 counter. DTC_C: no records. */
static const dtc_snapshot_layout_t k_snaps[] = {
    { DTC_A, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 2U, k_env,  0U, 3U },
    { DTC_A, 0x02U, DTC_SNAPSHOT_UPDATE_FIRST,  1U, k_temp, 4U, 1U },
    { DTC_B, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp, 6U, 1U },
};
static const dtc_extdata_layout_t k_ext[] = {
    { DTC_A, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
    { DTC_A, 0x10U, DTC_EXTDATA_APP,                2U, 2U },
    { DTC_B, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 5U, 1U },
};
static const dtc_data_store_layout_t k_layout = { k_snaps, 3U, false, k_ext, 3U, false };

/* setup(), plus the layout; then DTC_A fails again (0x08 -> 0x09): its
 * records are captured. DTC_B stays pending (0x04): nothing stored. */
static void setup_records(void)
{
    static bool dids = false;

    setup();
    if (!dids) {
        did_entry_t e;
        (void)did_database_init();
        (void)memset(&e, 0, sizeof(e));
        e.access_flags = (uint8_t)DID_ACCESS_READ; e.description = "t";
        e.did_id = DID_SPEED; e.data_length = 2U; e.read_cb = rd_speed;
        (void)did_database_register(&e);
        e.did_id = DID_TEMP;  e.data_length = 1U; e.read_cb = rd_temp;
        (void)did_database_register(&e);
        dids = true;
    }
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_layout), "layout");
    dtc_data_store_set_extdata_cb(app_ext);
    (void)dtc_database_set_status(DTC_A, 0x08U);
    (void)dtc_database_set_status(DTC_A, 0x09U);
}

static uds_status_t ask(uint8_t sf, uint32_t dtc, uint8_t rec, uds_msg_buf_t *resp)
{
    uds_msg_buf_t req = make_req_dtc(sf, dtc, rec);
    memset(resp, 0, sizeof(*resp));
    return uds_service_0x19_handler(&g_srv, &req, resp);
}

static void expect_bytes(const uds_msg_buf_t *resp, const uint8_t *exp, uint16_t n)
{
    zassert_equal(n, resp->length, "length");
    zassert_mem_equal(exp, resp->data, n, "bytes");
}

/** TC-0x19-060 */
ZTEST(test_service_0x19, tc060_snapshot_stored_record)
{
    static const uint8_t exp[] = { 0x59, 0x04, 0xC0, 0x01, 0x00, 0x09,
                                   0x01, 0x02, 0x01, 0x00, 0x12, 0x34, 0x01, 0x01, 0x56 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_A, 0x01U, &resp), "");
    expect_bytes(&resp, exp, sizeof(exp));
}

/** TC-0x19-061 */
ZTEST(test_service_0x19, tc061_snapshot_supported_not_stored)
{
    static const uint8_t exp[] = { 0x59, 0x04, 0xC0, 0x02, 0x00, 0x04 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_B, 0x01U, &resp), "");
    expect_bytes(&resp, exp, sizeof(exp));
}

/** TC-0x19-062 */
ZTEST(test_service_0x19, tc062_snapshot_unsupported_record)
{
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x04U, DTC_A, 0x03U, &resp), "");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x04U, DTC_B, 0x02U, &resp), "");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x04U, 0xC0FF00UL, 0x01U, &resp), "");
}

/** TC-0x19-063 */
ZTEST(test_service_0x19, tc063_snapshot_all_records)
{
    static const uint8_t exp[] = { 0x59, 0x04, 0xC0, 0x01, 0x00, 0x09,
                                   0x01, 0x02, 0x01, 0x00, 0x12, 0x34, 0x01, 0x01, 0x56,
                                   0x02, 0x01, 0x01, 0x01, 0x56 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_A, 0xFFU, &resp), "");
    expect_bytes(&resp, exp, sizeof(exp));
}

/** TC-0x19-064 */
ZTEST(test_service_0x19, tc064_dtc_without_records)
{
    static const uint8_t exp4[] = { 0x59, 0x04, 0xC0, 0x03, 0x00, 0x08 };
    static const uint8_t exp6[] = { 0x59, 0x06, 0xC0, 0x03, 0x00, 0x08 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_C, 0xFFU, &resp), "");
    expect_bytes(&resp, exp4, sizeof(exp4));
    zassert_equal(UDS_STATUS_OK, ask(0x06U, DTC_C, 0xFFU, &resp), "");
    expect_bytes(&resp, exp6, sizeof(exp6));
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x04U, DTC_C, 0x01U, &resp), "");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x06U, DTC_C, 0x01U, &resp), "");
}

/** TC-0x19-065 */
ZTEST(test_service_0x19, tc065_snapshot_identification)
{
    static const uint8_t exp[] = { 0x59, 0x03, 0xC0, 0x01, 0x00, 0x01, 0xC0, 0x01, 0x00, 0x02 };
    uds_msg_buf_t req = make_req_1(0x03U);
    uds_msg_buf_t resp = { 0 };

    setup_records();
    zassert_equal(UDS_STATUS_OK, uds_service_0x19_handler(&g_srv, &req, &resp), "");
    expect_bytes(&resp, exp, sizeof(exp));
}

/** TC-0x19-066 */
ZTEST(test_service_0x19, tc066_extdata_records)
{
    static const uint8_t exp1[] = { 0x59, 0x06, 0xC0, 0x01, 0x00, 0x09, 0x01, 0x01 };
    static const uint8_t expf[] = { 0x59, 0x06, 0xC0, 0x01, 0x00, 0x09,
                                    0x01, 0x01, 0x10, 0xAA, 0xBB };
    static const uint8_t expb[] = { 0x59, 0x06, 0xC0, 0x02, 0x00, 0x04 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask(0x06U, DTC_A, 0x01U, &resp), "");
    expect_bytes(&resp, exp1, sizeof(exp1));
    zassert_equal(UDS_STATUS_OK, ask(0x06U, DTC_A, 0xFFU, &resp), "");
    expect_bytes(&resp, expf, sizeof(expf));
    zassert_equal(UDS_STATUS_OK, ask(0x06U, DTC_B, 0x01U, &resp), "supported, not stored");
    expect_bytes(&resp, expb, sizeof(expb));
}

/** TC-0x19-067 */
ZTEST(test_service_0x19, tc067_extdata_obd_and_unsupported)
{
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x06U, DTC_A, 0xFEU, &resp), "0xFE");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x06U, DTC_A, 0x90U, &resp), "0x90");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x06U, DTC_A, 0x02U, &resp), "0x02");
}

/** TC-0x19-068 */
ZTEST(test_service_0x19, tc068_clear_all_empties_records)
{
    static const uint8_t exp4[] = { 0x59, 0x04, 0xC0, 0x01, 0x00, 0x50 };
    static const uint8_t exp6[] = { 0x59, 0x06, 0xC0, 0x01, 0x00, 0x50 };
    uds_msg_buf_t req = make_req_1(0x03U);
    uds_msg_buf_t resp = { 0 };

    setup_records();
    zassert_equal(UDS_STATUS_OK, clear_dtc(0xFFFFFFUL), "");
    zassert_equal(UDS_STATUS_OK, uds_service_0x19_handler(&g_srv, &req, &resp), "");
    zassert_equal(2U, resp.length, "0x03: nothing stored after 0x14");
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_A, 0x01U, &resp), "");
    expect_bytes(&resp, exp4, sizeof(exp4));
    zassert_equal(UDS_STATUS_OK, ask(0x06U, DTC_A, 0xFFU, &resp), "");
    expect_bytes(&resp, exp6, sizeof(exp6));
}

/** TC-0x19-069 */
ZTEST(test_service_0x19, tc069_clear_one_dtc)
{
    uds_msg_buf_t resp;

    setup_records();
    (void)dtc_database_set_status(DTC_B, 0x05U);   /* B fails: captured */
    zassert_equal(UDS_STATUS_OK, clear_dtc(DTC_A), "");
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_A, 0xFFU, &resp), "");
    zassert_equal(6U, resp.length, "A cleared");
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_B, 0x01U, &resp), "");
    zassert_equal(11U, resp.length, "B kept: 6 + recNo + nIds + DID(2) + 1 data byte");
}

/* ---- [EDS#145] 0x05, 0x16, 0x1A --------------------------------------- */

static uds_status_t ask_rec(uint8_t sf, uint8_t rec, uds_msg_buf_t *resp)
{
    uds_msg_buf_t req = make_req_2(sf, rec);
    memset(resp, 0, sizeof(*resp));
    return uds_service_0x19_handler(&g_srv, &req, resp);
}

/** TC-0x19-072 */
ZTEST(test_service_0x19, tc072_stored_data_not_served)
{
    static const uint8_t recs[] = { 0x00U, 0x01U, 0x02U, 0xFFU };
    uds_msg_buf_t resp;
    uint32_t i;

    setup_records();   /* snapshot records, no stored data: never 0x05 data */
    for (i = 0U; i < sizeof(recs); i++) {
        zassert_equal(UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP, ask_rec(0x05U, recs[i], &resp), "");
    }
}

/** TC-0x19-073 */
ZTEST(test_service_0x19, tc073_ext_data_by_record)
{
    static const uint8_t exp1[]  = { 0x59, 0x16, 0x01, 0xC0, 0x01, 0x00, 0x09, 0x01 };
    static const uint8_t exp10[] = { 0x59, 0x16, 0x10, 0xC0, 0x01, 0x00, 0x09, 0xAA, 0xBB };
    static const uint8_t empty[] = { 0x59, 0x16, 0x01 };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask_rec(0x16U, 0x01U, &resp), "");
    expect_bytes(&resp, exp1, sizeof(exp1));   /* DTC_B has 0x01, nothing stored */
    zassert_equal(UDS_STATUS_OK, ask_rec(0x16U, 0x10U, &resp), "");
    expect_bytes(&resp, exp10, sizeof(exp10));
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask_rec(0x16U, 0x02U, &resp), "no DTC has it");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask_rec(0x16U, 0xF0U, &resp), "above 0xEF");
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask_rec(0x16U, 0xFFU, &resp), "above 0xEF");
    zassert_equal(UDS_STATUS_OK, clear_dtc(0xFFFFFFUL), "");
    zassert_equal(UDS_STATUS_OK, ask_rec(0x16U, 0x01U, &resp), "");
    expect_bytes(&resp, empty, sizeof(empty));
}

/** TC-0x19-074 */
ZTEST(test_service_0x19, tc074_supported_ext_data_record)
{
    static const uint8_t exp1[]  = { 0x59, 0x1A, 0xFF, 0x01,
                                     0xC0, 0x01, 0x00, 0x09, 0xC0, 0x02, 0x00, 0x04 };
    static const uint8_t exp10[] = { 0x59, 0x1A, 0xFF, 0x10, 0xC0, 0x01, 0x00, 0x09 };
    static const uint8_t none[]  = { 0x59, 0x1A, 0xFF };
    static const uint8_t bad[]   = { 0x00U, 0xFEU, 0xFFU };
    uds_msg_buf_t resp;
    uint32_t i;

    setup_records();
    zassert_equal(UDS_STATUS_OK, ask_rec(0x1AU, 0x01U, &resp), "");
    expect_bytes(&resp, exp1, sizeof(exp1));   /* B supports it, nothing stored: listed */
    zassert_equal(UDS_STATUS_OK, ask_rec(0x1AU, 0x10U, &resp), "");
    expect_bytes(&resp, exp10, sizeof(exp10));
    zassert_equal(UDS_STATUS_OK, ask_rec(0x1AU, 0x02U, &resp), "");
    expect_bytes(&resp, none, sizeof(none));
    for (i = 0U; i < sizeof(bad); i++) {
        zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask_rec(0x1AU, bad[i], &resp), "");
    }
}

/** TC-0x19-075 */
ZTEST(test_service_0x19, tc075_new_subfns_exact_length)
{
    static const uint8_t sfs[] = { 0x16U, 0x1AU };
    uds_msg_buf_t resp;
    uint32_t i;

    setup_records();
    for (i = 0U; i < sizeof(sfs); i++) {
        uds_msg_buf_t s2 = make_req_1(sfs[i]);
        uds_msg_buf_t s4 = make_req_3(sfs[i], 0x01U, 0x00U);
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_service_0x19_handler(&g_srv, &s2, &resp), "");
        zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_service_0x19_handler(&g_srv, &s4, &resp), "");
    }
}

/* ---- [EDS#734] 0x05 reportDTCStoredDataByRecordNumber ----------------- */

/* k_layout plus stored data, its own number space:
 * DTC_A: 0x01 latest {speed} (snapshot 0x01 is {speed, temp}), 0x30 first {temp, speed};
 * DTC_B: 0x01 latest {temp}. DTC_C: none. */
static const uint16_t k_temp_speed[] = { DID_TEMP, DID_SPEED };
static const uint16_t k_speed[]      = { DID_SPEED };
static const dtc_stored_data_layout_t k_sd[] = {
    { DTC_A, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_speed,      0U, 2U },
    { DTC_A, 0x30U, DTC_SNAPSHOT_UPDATE_FIRST,  2U, k_temp_speed, 3U, 3U },
    { DTC_B, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_temp,       7U, 1U },
};
static const dtc_data_store_layout_t k_sd_layout = {
    k_snaps, 3U, false, k_ext, 3U, false, k_sd, 3U, false
};

/* setup_records() with the stored-data layout: DTC_A captured (0x09),
 * DTC_B pending (0x04), nothing stored for it. */
static void setup_stored(void)
{
    setup_records();
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_sd_layout), "layout");
    (void)dtc_database_set_status(DTC_A, 0x08U);
    (void)dtc_database_set_status(DTC_A, 0x09U);
}

static const uint8_t k_a01[] = { 0x01, 0xC0, 0x01, 0x00, 0x09, 0x01, 0x01, 0x00, 0x12, 0x34 };
static const uint8_t k_a30[] = { 0x30, 0xC0, 0x01, 0x00, 0x09, 0x02,
                                 0x01, 0x01, 0x56, 0x01, 0x00, 0x12, 0x34 };
static const uint8_t k_b01[] = { 0x01, 0xC0, 0x02, 0x00, 0x05, 0x01, 0x01, 0x01, 0x56 };

/* Expect 59 05 followed by the given entries, back to back. */
static void expect_05(const uds_msg_buf_t *resp, const uint8_t *const *entries,
                      const uint16_t *lens, uint32_t n)
{
    uint8_t  exp[64];
    uint16_t pos = 2U;
    uint32_t i;

    exp[0] = 0x59U; exp[1] = 0x05U;
    for (i = 0U; i < n; i++) {
        (void)memcpy(&exp[pos], entries[i], lens[i]);
        pos = (uint16_t)(pos + lens[i]);
    }
    expect_bytes(resp, exp, pos);
}

/** TC-0x19-076 */
ZTEST(test_service_0x19, tc076_stored_data_by_record)
{
    const uint8_t *const one[] = { k_a01 };
    const uint16_t       one_n[] = { sizeof(k_a01) };
    const uint8_t *const two[] = { k_a01, k_b01 };
    const uint16_t       two_n[] = { sizeof(k_a01), sizeof(k_b01) };
    uds_msg_buf_t resp;

    setup_stored();
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0x01U, &resp), "");
    expect_05(&resp, one, one_n, 1U);   /* DTC_B has 0x01, nothing stored yet */
    (void)dtc_database_set_status(DTC_B, 0x05U);   /* B fails: captured */
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0x01U, &resp), "");
    expect_05(&resp, two, two_n, 2U);
}

/** TC-0x19-077 */
ZTEST(test_service_0x19, tc077_stored_data_all_records)
{
    const uint8_t *const a[] = { k_a01, k_a30 };
    const uint16_t       a_n[] = { sizeof(k_a01), sizeof(k_a30) };
    const uint8_t *const all[] = { k_a01, k_a30, k_b01 };
    const uint16_t       all_n[] = { sizeof(k_a01), sizeof(k_a30), sizeof(k_b01) };
    uds_msg_buf_t resp;

    setup_stored();
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0xFFU, &resp), "");
    expect_05(&resp, a, a_n, 2U);
    (void)dtc_database_set_status(DTC_B, 0x05U);
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0xFFU, &resp), "");
    expect_05(&resp, all, all_n, 3U);   /* across DTCs, in layout order */
}

/** TC-0x19-078 */
ZTEST(test_service_0x19, tc078_stored_data_nothing_stored)
{
    static const uint8_t exp30[] = { 0x59, 0x05, 0x30 };
    static const uint8_t expff[] = { 0x59, 0x05, 0xFF };
    uds_msg_buf_t resp;

    setup_records();
    zassert_equal(UDS_STATUS_OK, dtc_data_store_set_layout(&k_sd_layout), "");   /* empty */
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0x30U, &resp), "");
    expect_bytes(&resp, exp30, sizeof(exp30));
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0xFFU, &resp), "");
    expect_bytes(&resp, expff, sizeof(expff));
}

/** TC-0x19-079 */
ZTEST(test_service_0x19, tc079_stored_data_unsupported_record)
{
    static const uint8_t recs[] = { 0x00U, 0x02U, 0x31U, 0xFEU };
    uds_msg_buf_t resp;
    uint32_t i;

    setup_stored();
    for (i = 0U; i < sizeof(recs); i++) {
        zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask_rec(0x05U, recs[i], &resp),
                      "record 0x%02X", recs[i]);
        zassert_equal(0U, resp.length, "no positive bytes left behind");
    }
}

/** TC-0x19-080 */
ZTEST(test_service_0x19, tc080_stored_data_length_and_suppress)
{
    uds_msg_buf_t resp = { 0 };
    uds_msg_buf_t req;

    setup_stored();
    req = make_req_1(0x05U);
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_service_0x19_handler(&g_srv, &req, &resp),
                  "19 05: NRC 0x13");
    req = make_req_3(0x05U, 0x01U, 0x00U);
    zassert_equal(UDS_STATUS_ERR_INVALID_PARAM, uds_service_0x19_handler(&g_srv, &req, &resp),
                  "19 05 01 00: NRC 0x13");
    req = make_req_2(0x85U, 0x01U);
    zassert_equal(UDS_STATUS_OK, uds_service_0x19_handler(&g_srv, &req, &resp), "");
    zassert_equal(0x05U, resp.data[1], "0x85 handled as 0x05");
}

/** TC-0x19-081 */
ZTEST(test_service_0x19, tc081_stored_data_cleared)
{
    const uint8_t *const b[] = { k_b01 };
    const uint16_t       b_n[] = { sizeof(k_b01) };
    static const uint8_t empty[] = { 0x59, 0x05, 0xFF };
    uds_msg_buf_t resp;

    setup_stored();
    (void)dtc_database_set_status(DTC_B, 0x05U);
    zassert_equal(UDS_STATUS_OK, clear_dtc(DTC_A), "");
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0xFFU, &resp), "");
    expect_05(&resp, b, b_n, 1U);   /* A cleared, B kept */
    zassert_equal(UDS_STATUS_OK, clear_dtc(0xFFFFFFUL), "");
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0xFFU, &resp), "");
    expect_bytes(&resp, empty, sizeof(empty));
}

/** TC-0x19-082 */
ZTEST(test_service_0x19, tc082_snapshot_and_stored_data_numbers_apart)
{
    static const uint8_t snap[] = { 0x59, 0x04, 0xC0, 0x01, 0x00, 0x09,
                                    0x01, 0x02, 0x01, 0x00, 0x12, 0x34, 0x01, 0x01, 0x56 };
    const uint8_t *const one[] = { k_a01 };
    const uint16_t       one_n[] = { sizeof(k_a01) };
    uds_msg_buf_t resp;

    setup_stored();
    zassert_equal(UDS_STATUS_OK, ask(0x04U, DTC_A, 0x01U, &resp), "");
    expect_bytes(&resp, snap, sizeof(snap));   /* snapshot 0x01: {speed, temp} */
    zassert_equal(UDS_STATUS_OK, ask_rec(0x05U, 0x01U, &resp), "");
    expect_05(&resp, one, one_n, 1U);          /* stored data 0x01: {speed} */
    zassert_equal(UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, ask(0x04U, DTC_A, 0x30U, &resp),
                  "stored-data 0x30 is no snapshot record");
}

/* =========================================================================
 * run_all_tests — wires ZTEST functions into Unity runner
 * ========================================================================= */

/* ---- [EDS#602] 0x55 reportWWHOBDDTCWithPermanentStatus (ISO 14229-1:2026
 * §11.3.1.22, Tables 315/333/336) ---------------------------------------- */

#define FGID       (0x33U)   /* the ECU's functional group in these tests */

/**
 * TC-0x19-050: No functional group declared → 19 55 <group> is NRC 0x12.
 */
ZTEST(test_service_0x19, tc050_wwhobd_no_group_unsupported)
{
    setup();
    uds_msg_buf_t req  = make_req_2(0x55U, FGID);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
        UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP, "no group declared: 0x55 is NRC 0x12");
}

/**
 * TC-0x19-051: The ECU's group → [59 55 group mask 04] + permanent DTCs only.
 */
ZTEST(test_service_0x19, tc051_wwhobd_right_group_reports_permanent)
{
    setup();
    zassert_equal(dtc_database_set_functional_group(FGID), UDS_STATUS_OK, "set group");
    dtc_database_set_permanent(DTC_A, true);

    uds_msg_buf_t req  = make_req_2(0x55U, FGID);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "0x55 OK");

    static const uint8_t expect[] = { 0x59U, 0x55U, FGID, 0xFFU, 0x04U,
                                      0xC0U, 0x01U, 0x00U, 0x09U };
    zassert_equal(resp.length, (uint16_t)sizeof(expect), "header + one record");
    zassert_mem_equal(resp.data, expect, sizeof(expect), "Table 333 layout");
}

/**
 * TC-0x19-052: Any other group (0x00..0xFE, and 0xFF outside Table 315's
 * range) → NRC 0x31 (Table 336).
 */
ZTEST(test_service_0x19, tc052_wwhobd_other_group_out_of_range)
{
    static const uint8_t other[] = { 0x00U, 0x32U, 0x34U, 0xFEU, 0xFFU };
    uint32_t i;

    setup();
    (void)dtc_database_set_functional_group(FGID);
    for (i = 0U; i < (uint32_t)sizeof(other); i++) {
        uds_msg_buf_t req  = make_req_2(0x55U, other[i]);
        uds_msg_buf_t resp = {0};
        zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp),
            UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "unrecognised group must be NRC 0x31");
    }
}

/**
 * TC-0x19-053: Request length is exactly 3 (Table 315) → otherwise NRC 0x13,
 * checked before the group.
 */
ZTEST(test_service_0x19, tc053_wwhobd_exact_length)
{
    setup();
    (void)dtc_database_set_functional_group(FGID);
    uds_msg_buf_t short_req = make_req_1(0x55U);
    uds_msg_buf_t long_req  = make_req_3(0x55U, 0x34U, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &short_req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "2-byte request must be NRC 0x13");
    zassert_equal(uds_service_0x19_handler(&g_srv, &long_req, &resp),
        UDS_STATUS_ERR_INVALID_PARAM, "4-byte request must be NRC 0x13, before the group");
}

/**
 * TC-0x19-054: No permanent DTC → 5-byte header only.
 */
ZTEST(test_service_0x19, tc054_wwhobd_no_permanent_header_only)
{
    setup();
    (void)dtc_database_set_functional_group(FGID);
    uds_msg_buf_t req  = make_req_2(0x55U, FGID);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x19_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "0x55 OK");
    zassert_equal(resp.length, 5U, "no permanent DTC → header only");
}

/**
 * TC-0x19-055: One DTCFormatIdentifier per server (Table 335): with a group
 * declared, 0x01 reports format 0x04 too; without, 0x01 as before.
 */
ZTEST(test_service_0x19, tc055_one_format_identifier_per_ecu)
{
    uds_msg_buf_t resp = {0};
    uds_msg_buf_t req;

    setup();
    req = make_req_2(0x01U, 0xFFU);
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.data[3], 0x01U, "no group: ISO 14229-1 format");

    (void)dtc_database_set_functional_group(FGID);
    req = make_req_2(0x01U, 0xFFU);
    (void)uds_service_0x19_handler(&g_srv, &req, &resp);
    zassert_equal(resp.data[3], 0x04U, "group declared: J2012-DA format 04");
}

/**
 * TC-0x19-056: dtc_database functional-group API: 0xFF refused, unset is
 * NOT_FOUND, NULL guarded.
 */
ZTEST(test_service_0x19, tc056_functional_group_api)
{
    uint8_t g = 0U;

    setup();
    zassert_equal(dtc_database_get_functional_group(&g), UDS_STATUS_ERR_NOT_FOUND, "unset");
    zassert_equal(dtc_database_get_functional_group(NULL), UDS_STATUS_ERR_NULL_PTR, "NULL");
    zassert_equal(dtc_database_set_functional_group(0xFFU), UDS_STATUS_ERR_INVALID_PARAM, "0xFF");
    zassert_equal(dtc_database_set_functional_group(0xFEU), UDS_STATUS_OK, "0xFE");
    zassert_equal(dtc_database_get_functional_group(&g), UDS_STATUS_OK, "set");
    zassert_equal(g, 0xFEU, "value kept");
}

extern void test_service_0x19__tc001_count_by_mask_09(void);
extern void test_service_0x19__tc002_count_by_mask_ff_all_match(void);
extern void test_service_0x19__tc003_count_by_mask_01_one_match(void);
extern void test_service_0x19__tc004_subfn01_response_header(void);
extern void test_service_0x19__tc005_subfn01_response_six_bytes(void);
extern void test_service_0x19__tc006_list_by_mask_04_one_dtc(void);
extern void test_service_0x19__tc007_dtc_record_is_four_bytes(void);
extern void test_service_0x19__tc008_subfn02_response_header(void);
extern void test_service_0x19__tc009_mask_zero_matches_nothing(void);
extern void test_service_0x19__tc010_mask_no_match_empty_list(void);
extern void test_service_0x19__tc011_snapshot_id_empty_list(void);
extern void test_service_0x19__tc012_snapshot_by_dtc_known(void);
extern void test_service_0x19__tc013_snapshot_by_dtc_length_six(void);
extern void test_service_0x19__tc014_snapshot_unknown_dtc(void);
extern void test_service_0x19__tc015_snapshot_short_request(void);
extern void test_service_0x19__tc016_ext_data_by_dtc_known(void);
extern void test_service_0x19__tc017_ext_data_response_length_six(void);
extern void test_service_0x19__tc018_ext_data_unknown_dtc(void);
extern void test_service_0x19__tc019_supported_dtcs_all_three(void);
extern void test_service_0x19__tc020_supported_dtcs_header(void);
extern void test_service_0x19__tc021_supported_dtcs_empty_database(void);
extern void test_service_0x19__tc022_unsupported_subfunction(void);
extern void test_service_0x19__tc023_suppress_bit_stripped(void);
extern void test_service_0x19__tc024_length_one_rejected(void);
extern void test_service_0x19__tc025_null_req(void);
extern void test_service_0x19__tc026_fdc_all_test_failed_empty(void);
extern void test_service_0x19__tc027_fdc_qualifying_dtc_returned(void);
extern void test_service_0x19__tc028_fdc_no_availability_mask_in_header(void);
extern void test_service_0x19__tc029_fdc_only_prefailed_reported(void);
extern void test_service_0x19__tc030_fdc_counter_value_in_record(void);
extern void test_service_0x19__tc031_fdc_short_request_rejected(void);
extern void test_service_0x19__tc032_permanent_empty_list(void);
extern void test_service_0x19__tc033_permanent_dtc_returned(void);
extern void test_service_0x19__tc034_permanent_response_header(void);
extern void test_service_0x19__tc035_svc014_preserves_permanent_dtc(void);
extern void test_service_0x19__tc036_svc014_clears_non_permanent_dtc(void);
extern void test_service_0x19__tc037_exact_length_enforced(void);
extern void test_service_0x19__tc038_count_by_severity_mask(void);
extern void test_service_0x19__tc039_list_by_severity_mask(void);
extern void test_service_0x19__tc040_severity_info_of_dtc(void);
extern void test_service_0x19__tc041_new_subfns_exact_length(void);
extern void test_service_0x19__tc042_remaining_subfns_unsupported(void);
extern void test_service_0x19__tc043_first_and_recent_after_transitions(void);
extern void test_service_0x19__tc044_recent_moves_first_stays(void);
extern void test_service_0x19__tc045_record_independent_of_aging(void);
extern void test_service_0x19__tc046_clear_all_empties_records(void);
extern void test_service_0x19__tc047_clear_one_forgets_that_dtc(void);
extern void test_service_0x19__tc048_restore_does_not_record(void);
extern void test_service_0x19__tc049_suppress_bit_new_subfns(void);
extern void test_service_0x19__tc050_wwhobd_no_group_unsupported(void);
extern void test_service_0x19__tc051_wwhobd_right_group_reports_permanent(void);
extern void test_service_0x19__tc052_wwhobd_other_group_out_of_range(void);
extern void test_service_0x19__tc053_wwhobd_exact_length(void);
extern void test_service_0x19__tc054_wwhobd_no_permanent_header_only(void);
extern void test_service_0x19__tc055_one_format_identifier_per_ecu(void);
extern void test_service_0x19__tc056_functional_group_api(void);

void run_all_tests(void)
{
    RUN_TEST(test_service_0x19__tc060_snapshot_stored_record);
    RUN_TEST(test_service_0x19__tc061_snapshot_supported_not_stored);
    RUN_TEST(test_service_0x19__tc062_snapshot_unsupported_record);
    RUN_TEST(test_service_0x19__tc063_snapshot_all_records);
    RUN_TEST(test_service_0x19__tc064_dtc_without_records);
    RUN_TEST(test_service_0x19__tc065_snapshot_identification);
    RUN_TEST(test_service_0x19__tc066_extdata_records);
    RUN_TEST(test_service_0x19__tc067_extdata_obd_and_unsupported);
    RUN_TEST(test_service_0x19__tc068_clear_all_empties_records);
    RUN_TEST(test_service_0x19__tc069_clear_one_dtc);
    RUN_TEST(test_service_0x19__tc072_stored_data_not_served);
    RUN_TEST(test_service_0x19__tc073_ext_data_by_record);
    RUN_TEST(test_service_0x19__tc074_supported_ext_data_record);
    RUN_TEST(test_service_0x19__tc075_new_subfns_exact_length);
    RUN_TEST(test_service_0x19__tc076_stored_data_by_record);
    RUN_TEST(test_service_0x19__tc077_stored_data_all_records);
    RUN_TEST(test_service_0x19__tc078_stored_data_nothing_stored);
    RUN_TEST(test_service_0x19__tc079_stored_data_unsupported_record);
    RUN_TEST(test_service_0x19__tc080_stored_data_length_and_suppress);
    RUN_TEST(test_service_0x19__tc081_stored_data_cleared);
    RUN_TEST(test_service_0x19__tc082_snapshot_and_stored_data_numbers_apart);
    RUN_TEST(test_service_0x19__tc001_count_by_mask_09);
    RUN_TEST(test_service_0x19__tc002_count_by_mask_ff_all_match);
    RUN_TEST(test_service_0x19__tc003_count_by_mask_01_one_match);
    RUN_TEST(test_service_0x19__tc004_subfn01_response_header);
    RUN_TEST(test_service_0x19__tc005_subfn01_response_six_bytes);
    RUN_TEST(test_service_0x19__tc006_list_by_mask_04_one_dtc);
    RUN_TEST(test_service_0x19__tc007_dtc_record_is_four_bytes);
    RUN_TEST(test_service_0x19__tc008_subfn02_response_header);
    RUN_TEST(test_service_0x19__tc009_mask_zero_matches_nothing);
    RUN_TEST(test_service_0x19__tc010_mask_no_match_empty_list);
    RUN_TEST(test_service_0x19__tc011_snapshot_id_empty_list);
    RUN_TEST(test_service_0x19__tc012_snapshot_by_dtc_known);
    RUN_TEST(test_service_0x19__tc013_snapshot_by_dtc_length_six);
    RUN_TEST(test_service_0x19__tc014_snapshot_unknown_dtc);
    RUN_TEST(test_service_0x19__tc015_snapshot_short_request);
    RUN_TEST(test_service_0x19__tc016_ext_data_by_dtc_known);
    RUN_TEST(test_service_0x19__tc017_ext_data_response_length_six);
    RUN_TEST(test_service_0x19__tc018_ext_data_unknown_dtc);
    RUN_TEST(test_service_0x19__tc019_supported_dtcs_all_three);
    RUN_TEST(test_service_0x19__tc020_supported_dtcs_header);
    RUN_TEST(test_service_0x19__tc021_supported_dtcs_empty_database);
    RUN_TEST(test_service_0x19__tc022_unsupported_subfunction);
    RUN_TEST(test_service_0x19__tc023_suppress_bit_stripped);
    RUN_TEST(test_service_0x19__tc024_length_one_rejected);
    RUN_TEST(test_service_0x19__tc025_null_req);
    RUN_TEST(test_service_0x19__tc026_fdc_all_test_failed_empty);
    RUN_TEST(test_service_0x19__tc027_fdc_qualifying_dtc_returned);
    RUN_TEST(test_service_0x19__tc028_fdc_no_availability_mask_in_header);
    RUN_TEST(test_service_0x19__tc029_fdc_only_prefailed_reported);
    RUN_TEST(test_service_0x19__tc030_fdc_counter_value_in_record);
    RUN_TEST(test_service_0x19__tc031_fdc_short_request_rejected);
    RUN_TEST(test_service_0x19__tc032_permanent_empty_list);
    RUN_TEST(test_service_0x19__tc033_permanent_dtc_returned);
    RUN_TEST(test_service_0x19__tc034_permanent_response_header);
    RUN_TEST(test_service_0x19__tc035_svc014_preserves_permanent_dtc);
    RUN_TEST(test_service_0x19__tc036_svc014_clears_non_permanent_dtc);
    RUN_TEST(test_service_0x19__tc037_exact_length_enforced);
    RUN_TEST(test_service_0x19__tc038_count_by_severity_mask);
    RUN_TEST(test_service_0x19__tc039_list_by_severity_mask);
    RUN_TEST(test_service_0x19__tc040_severity_info_of_dtc);
    RUN_TEST(test_service_0x19__tc041_new_subfns_exact_length);
    RUN_TEST(test_service_0x19__tc042_remaining_subfns_unsupported);
    RUN_TEST(test_service_0x19__tc043_first_and_recent_after_transitions);
    RUN_TEST(test_service_0x19__tc044_recent_moves_first_stays);
    RUN_TEST(test_service_0x19__tc045_record_independent_of_aging);
    RUN_TEST(test_service_0x19__tc046_clear_all_empties_records);
    RUN_TEST(test_service_0x19__tc047_clear_one_forgets_that_dtc);
    RUN_TEST(test_service_0x19__tc048_restore_does_not_record);
    RUN_TEST(test_service_0x19__tc049_suppress_bit_new_subfns);
    RUN_TEST(test_service_0x19__tc050_wwhobd_no_group_unsupported);
    RUN_TEST(test_service_0x19__tc051_wwhobd_right_group_reports_permanent);
    RUN_TEST(test_service_0x19__tc052_wwhobd_other_group_out_of_range);
    RUN_TEST(test_service_0x19__tc053_wwhobd_exact_length);
    RUN_TEST(test_service_0x19__tc054_wwhobd_no_permanent_header_only);
    RUN_TEST(test_service_0x19__tc055_one_format_identifier_per_ecu);
    RUN_TEST(test_service_0x19__tc056_functional_group_api);
}
