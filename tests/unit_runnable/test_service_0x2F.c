// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_service_0x2F.c
 *
 * MODULE UNDER TEST: core/uds_services/service_0x2F.c
 *                    SID 0x2F — InputOutputControlByIdentifier
 *
 * PURPOSE:
 *   Verify all branches of the 0x2F handler: controlParam dispatch, DID
 *   lookup, callback invocation, positive-response encoding, and all NRC
 *   rejection paths.
 *
 * TEST CASES:
 *   TC-0x2F-001  NULL ctx                                → ERR_NULL_PTR
 *   TC-0x2F-002  Request < 4 bytes                       → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x2F-003  controlParam == 0x04 (unknown)          → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x2F-004  DID not found in database               → ERR_DID_NOT_FOUND (NRC 0x31)
 *   TC-0x2F-005  DID found but io_control_cb == NULL     → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31)
 *   TC-0x2F-006  returnControlToECU (0x00) success       → [0x6F, DID_Hi, DID_Lo, 0x00, status...]
 *   TC-0x2F-007  resetToDefault (0x01) success           → positive response
 *   TC-0x2F-008  freezeCurrentState (0x02) success       → positive response
 *   TC-0x2F-009  shortTermAdjustment (0x03) success      → controlOptionRecord passed to cb
 *   TC-0x2F-010  shortTermAdjustment — request too short → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x2F-011  shortTermAdjustment — wrong data length → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x2F-012  io_control_cb returns ERR_CONDITIONS_NOT_MET → NRC 0x22
 *   TC-0x2F-013  0x00/0x01/0x02 with trailing bytes     → ERR_INVALID_PARAM (NRC 0x13)
 *   TC-0x2F-014  controlStatusRecord byte-exact in response
 *
 * FRAMEWORK: Zephyr Ztest (host shim in tests/runner/ztest_shim.h)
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
#include "did_database.h"
#include "did_handlers.h"
#include "uds_io_control.h"
#include "uds_access_table.h"
#include "uds_types.h"

/* =========================================================================
 * Test DIDs
 *
 * DID 0xA001: fully IO-controllable, data_length = 2.
 * DID 0xA002: DID_ACCESS_IO_CONTROL set but io_control_cb == NULL.
 * ========================================================================= */

#define TEST_DID_CTRL   (0xA001U)  /**< Fully IO-controllable DID. */
#define TEST_DID_NO_CB  (0xA002U)  /**< IO flag set but no callback. */
#define TEST_DATA_LEN   (2U)       /**< data_length for TEST_DID_CTRL. */
#define TEST_DID_EXT_ONLY  (0xA003U) /**< [EDS#467] IO-controllable in EXTENDED only. */
#define TEST_DID_NO_IO     (0xA004U) /**< [EDS#467] Readable, no IO control flag. */
#define TEST_DID_SEC_NO_CB (0xA005U) /**< [EDS#467] Secured, IO flag, no callback. */
#define TEST_DID_SECURED   (0xA006U) /**< [EDS#654] IO-controllable, needs security level 1. */

/* =========================================================================
 * Mock io_control_cb
 * ========================================================================= */

/* Last call parameters recorded by the mock callback. */
static uint8_t  s_last_ctrl_param;
static uint8_t  s_last_ctrl_record[DID_MAX_DATA_LEN];
static uint16_t s_last_ctrl_len;

/* Status the mock callback should return on next invocation. */
static uds_status_t s_mock_cb_return;

/* Status bytes written to the status_record output by the mock callback. */
static uint8_t  s_mock_status_bytes[DID_MAX_DATA_LEN];
static uint16_t s_mock_status_len;

/* [EDS#654] Every call, in order: the parameter, and the DID it was for. */
#define CB_LOG_MAX (16U)
static uint8_t  s_cb_log[CB_LOG_MAX];
static uint8_t  s_cb_n;
/* Status the mock returns for returnControlToECU (0x00) only; OK otherwise. */
static uds_status_t s_mock_return_for_0x00;

static uds_status_t mock_io_control_cb(
    uint8_t         control_param,
    const uint8_t  *control_record,
    uint16_t        control_len,
    uint8_t        *status_record,
    uint16_t       *status_len)
{
    uint16_t i;

    s_last_ctrl_param = control_param;
    s_last_ctrl_len   = control_len;
    if (s_cb_n < (uint8_t)CB_LOG_MAX) {
        s_cb_log[s_cb_n] = control_param;
        s_cb_n++;
    }
    if ((control_param == (uint8_t)0U) && (s_mock_return_for_0x00 != UDS_STATUS_OK)) {
        return s_mock_return_for_0x00;
    }

    if ((control_record != NULL) && (control_len > (uint16_t)0U)) {
        for (i = (uint16_t)0U; i < control_len && i < (uint16_t)DID_MAX_DATA_LEN; i++) {
            s_last_ctrl_record[i] = control_record[i];
        }
    }

    if (s_mock_cb_return == UDS_STATUS_OK) {
        for (i = (uint16_t)0U; i < s_mock_status_len; i++) {
            status_record[i] = s_mock_status_bytes[i];
        }
        *status_len = s_mock_status_len;
    }

    return s_mock_cb_return;
}

/* =========================================================================
 * Stub read/write callbacks for the test DID (required by did_entry_t)
 * ========================================================================= */

static uds_status_t stub_read_cb(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    (void)buf; (void)buf_len;
    *out_len = (uint16_t)0U;
    return UDS_STATUS_OK;
}

static uds_status_t stub_write_cb(const uint8_t *buf, uint16_t len)
{
    (void)buf; (void)len;
    return UDS_STATUS_OK;
}

/* =========================================================================
 * Stubs for security seed/key (required by uds_security_init)
 * ========================================================================= */

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l;
    for (uint8_t i = 0U; i < n && i < 4U; i++) { b[i] = (uint8_t)(0x10U + i); }
    *o = (n < 4U) ? n : 4U;
    return UDS_STATUS_OK;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl,
                  const uint8_t *k, uint8_t kl)
{
    (void)l;
    if (sl != kl) { return false; }
    for (uint8_t i = 0U; i < sl; i++) {
        if (k[i] != (uint8_t)(s[i] ^ (uint8_t)0xAAU)) { return false; }
    }
    return true;
}

/* =========================================================================
 * Context setup
 * ========================================================================= */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static bool               g_stack_ready = false;

static void setup(void)
{
    if (!g_stack_ready) {
        did_entry_t entry;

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

        (void)did_database_init();
        (void)did_handlers_register_all();

        /* Register DID 0xA001: IO-controllable, data_length = 2. */
        memset(&entry, 0, sizeof(entry));
        entry.did_id             = TEST_DID_CTRL;
        entry.access_flags       = (uint8_t)(DID_ACCESS_READ |
                                             DID_ACCESS_WRITE |
                                             DID_ACCESS_IO_CONTROL);
        entry.min_session        = (uint8_t)UDS_SESSION_DEFAULT;
        entry.read_access_level  = (uint8_t)0U;
        entry.write_access_level = (uint8_t)0U;
        entry.data_length        = (uint16_t)TEST_DATA_LEN;
        entry.read_cb            = stub_read_cb;
        entry.write_cb           = stub_write_cb;
        entry.io_control_cb      = mock_io_control_cb;
        entry.description        = "Test IO-control DID";
        (void)did_database_register(&entry);

        /* Register DID 0xA002: IO flag set but no callback. */
        memset(&entry, 0, sizeof(entry));
        entry.did_id             = TEST_DID_NO_CB;
        entry.access_flags       = (uint8_t)DID_ACCESS_IO_CONTROL;
        entry.min_session        = (uint8_t)UDS_SESSION_DEFAULT;
        entry.read_access_level  = (uint8_t)0U;
        entry.write_access_level = (uint8_t)0U;
        entry.data_length        = (uint16_t)TEST_DATA_LEN;
        entry.read_cb            = NULL;
        entry.write_cb           = NULL;
        entry.io_control_cb      = NULL;
        entry.description        = "Test DID no cb";
        (void)did_database_register(&entry);

        /* [EDS#467] Figure 30 cases. */
        {
            static const struct { uint16_t id; uint8_t flags; uint8_t sess; uint8_t lvl; bool cb; } k[] = {
                { TEST_DID_EXT_ONLY,  (uint8_t)DID_ACCESS_IO_CONTROL, (uint8_t)UDS_SESSION_EXTENDED, 0U, true  },
                { TEST_DID_NO_IO,     (uint8_t)DID_ACCESS_READ,       (uint8_t)UDS_SESSION_DEFAULT,  0U, true  },
                { TEST_DID_SEC_NO_CB, (uint8_t)DID_ACCESS_IO_CONTROL, (uint8_t)UDS_SESSION_DEFAULT,  1U, false },
                { TEST_DID_SECURED,   (uint8_t)DID_ACCESS_IO_CONTROL, (uint8_t)UDS_SESSION_DEFAULT,  1U, true  },
            };
            for (uint8_t i = 0U; i < 4U; i++) {
                memset(&entry, 0, sizeof(entry));
                entry.did_id             = k[i].id;
                entry.access_flags       = k[i].flags;
                entry.min_session        = k[i].sess;
                entry.write_access_level = k[i].lvl;
                entry.data_length        = (uint16_t)TEST_DATA_LEN;
                entry.io_control_cb      = k[i].cb ? mock_io_control_cb : NULL;
                entry.description        = "Test DID (Figure 30)";
                (void)did_database_register(&entry);
            }
        }

        static const uds_server_cfg_t svc = {
            .p2_server_max_ms      = 25U,
            .p2_star_server_max_ms = 5000U,
            .session_ctx           = &g_sess,
            .security_ctx          = &g_sec,
            .service_table         = g_uds_service_table,
            .service_table_count   = (uint8_t)UDS_SERVICE_TABLE_COUNT,
        };
        uds_server_init(&g_srv, &svc);
        g_stack_ready = true;
    }

    /* Reset session and clear mock state before each test. */
    s_mock_return_for_0x00  = UDS_STATUS_OK;
    /* What an earlier test left under control ends here (a no-op on a stack
     * that does not track it); then the session and the logs start clean. */
    (void)uds_server_end_session(&g_srv, (uint8_t)UDS_SERVER_SRC_DEFAULT);
    uds_session_transition(&g_sess, UDS_SESSION_DEFAULT);
    g_sec.active_level      = 0U;
    uds_io_control_init();   /* [EDS#654] counter and record start clean */
    s_cb_n                  = 0U;
    s_last_ctrl_param       = (uint8_t)0xFFU;
    s_last_ctrl_len         = (uint16_t)0U;
    s_mock_cb_return        = UDS_STATUS_OK;
    s_mock_status_bytes[0]  = (uint8_t)0xCAU;
    s_mock_status_bytes[1]  = (uint8_t)0xFEU;
    s_mock_status_len       = (uint16_t)TEST_DATA_LEN;
    memset(s_last_ctrl_record, 0, sizeof(s_last_ctrl_record));
}

/** Build a minimal 0x2F request for a given DID and controlParam. */
static uds_msg_buf_t make_req(uint16_t did, uint8_t ctrl_param)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL;
    r.data[1] = (uint8_t)((did >> 8U) & (uint8_t)0xFFU);
    r.data[2] = (uint8_t)(did & (uint8_t)0xFFU);
    r.data[3] = ctrl_param;
    r.length  = 4U;
    return r;
}

/** Build a 0x03 shortTermAdjustment request with a 2-byte control record. */
static uds_msg_buf_t make_sta_req(uint16_t did, uint8_t b0, uint8_t b1)
{
    uds_msg_buf_t r;
    memset(&r, 0, sizeof(r));
    r.data[0] = (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL;
    r.data[1] = (uint8_t)((did >> 8U) & (uint8_t)0xFFU);
    r.data[2] = (uint8_t)(did & (uint8_t)0xFFU);
    r.data[3] = (uint8_t)0x03U;  /* shortTermAdjustment */
    r.data[4] = b0;
    r.data[5] = b1;
    r.length  = 6U;
    return r;
}

/* =========================================================================
 * Test suite
 * ========================================================================= */

ZTEST_SUITE(test_service_0x2F, NULL, NULL, NULL, NULL, NULL);

/* ---------------------------------------------------------------------- */

/**
 * TC-0x2F-001: NULL ctx → ERR_NULL_PTR.
 */
ZTEST(test_service_0x2F, tc001_null_ctx)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x00U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(NULL, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_NULL_PTR, "NULL ctx must return ERR_NULL_PTR");
}

/**
 * TC-0x2F-002: Request < 4 bytes → ERR_INVALID_PARAM (NRC 0x13).
 */
ZTEST(test_service_0x2F, tc002_request_too_short)
{
    setup();
    uds_msg_buf_t req;
    uds_msg_buf_t resp = {0};
    memset(&req, 0, sizeof(req));
    req.data[0] = (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL;
    req.data[1] = (uint8_t)0xA0U;
    req.data[2] = (uint8_t)0x01U;
    req.length  = 3U;

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
                  "Request < 4 bytes must return ERR_INVALID_PARAM (NRC 0x13)");
}

/**
 * TC-0x2F-003: controlParam == 0x04 (unknown) → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31).
 */
ZTEST(test_service_0x2F, tc003_unknown_control_param)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x04U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  "Unsupported IOCP must be NRC 0x31 (no SubFunction, EDS#467)");
}

/**
 * TC-0x2F-004: DID not found in database → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31).
 */
ZTEST(test_service_0x2F, tc004_did_not_found)
{
    setup();
    uds_msg_buf_t req  = make_req(0xDEADU, 0x00U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  "Unknown DID must return NRC 0x31");
}

/**
 * TC-0x2F-005: DID found but io_control_cb == NULL → ERR_REQUEST_OUT_OF_RANGE (NRC 0x31).
 */
ZTEST(test_service_0x2F, tc005_no_io_control_cb)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_NO_CB, 0x00U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE,
                  "NULL io_control_cb must return ERR_REQUEST_OUT_OF_RANGE (→ NRC 0x31)");
}

/**
 * TC-0x2F-006: returnControlToECU (0x00) success → [0x6F, DID_Hi, DID_Lo, 0x00, status...].
 */
ZTEST(test_service_0x2F, tc006_return_control_to_ecu_ok)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x00U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK,          "returnControlToECU must succeed");
    zassert_equal(resp.data[0], 0x6FU,        "Response SID must be 0x6F");
    zassert_equal(resp.data[1], 0xA0U,        "DID high byte echoed");
    zassert_equal(resp.data[2], 0x01U,        "DID low  byte echoed");
    zassert_equal(resp.data[3], 0x00U,        "controlParam echoed");
    zassert_equal(s_last_ctrl_param, 0x00U,   "Callback received controlParam 0x00");
    zassert_equal(s_last_ctrl_len, (uint16_t)0U, "No control record for 0x00");
}

/**
 * TC-0x2F-007: resetToDefault (0x01) success → positive response.
 */
ZTEST(test_service_0x2F, tc007_reset_to_default_ok)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x01U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK,        "resetToDefault must succeed");
    zassert_equal(resp.data[0], 0x6FU,      "Response SID must be 0x6F");
    zassert_equal(resp.data[3], 0x01U,      "controlParam 0x01 echoed");
    zassert_equal(s_last_ctrl_param, 0x01U, "Callback received controlParam 0x01");
}

/**
 * TC-0x2F-008: freezeCurrentState (0x02) success → positive response.
 */
ZTEST(test_service_0x2F, tc008_freeze_current_state_ok)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x02U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK,        "freezeCurrentState must succeed");
    zassert_equal(resp.data[0], 0x6FU,      "Response SID must be 0x6F");
    zassert_equal(resp.data[3], 0x02U,      "controlParam 0x02 echoed");
    zassert_equal(s_last_ctrl_param, 0x02U, "Callback received controlParam 0x02");
    zassert_equal(s_last_ctrl_len, (uint16_t)0U, "No control record for 0x02");
}

/**
 * TC-0x2F-009: shortTermAdjustment (0x03) success → controlOptionRecord
 *              bytes passed correctly to callback.
 */
ZTEST(test_service_0x2F, tc009_short_term_adjustment_ok)
{
    setup();
    uds_msg_buf_t req  = make_sta_req(TEST_DID_CTRL, 0xABU, 0xCDU);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK,          "shortTermAdjustment must succeed");
    zassert_equal(resp.data[0], 0x6FU,        "Response SID must be 0x6F");
    zassert_equal(resp.data[3], 0x03U,        "controlParam 0x03 echoed");
    zassert_equal(s_last_ctrl_param, 0x03U,   "Callback received controlParam 0x03");
    zassert_equal(s_last_ctrl_len, (uint16_t)TEST_DATA_LEN,
                  "Control record length must equal data_length");
    zassert_equal(s_last_ctrl_record[0], 0xABU, "Byte 0 of controlOptionRecord correct");
    zassert_equal(s_last_ctrl_record[1], 0xCDU, "Byte 1 of controlOptionRecord correct");
}

/**
 * TC-0x2F-010: shortTermAdjustment — request is exactly 4 bytes (no
 *              controlOptionRecord present) → ERR_INVALID_PARAM (NRC 0x13).
 */
ZTEST(test_service_0x2F, tc010_sta_no_data_record)
{
    setup();
    /* 4-byte request: [SID, DID_Hi, DID_Lo, 0x03] — missing controlOptionRecord. */
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x03U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    /* control_len = 0 != entry->data_length (2) → ERR_INVALID_PARAM. */
    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
                  "STA with no controlOptionRecord must return ERR_INVALID_PARAM");
}

/**
 * TC-0x2F-011: shortTermAdjustment — controlOptionRecord has wrong length
 *              (1 byte instead of data_length = 2) → ERR_INVALID_PARAM (NRC 0x13).
 */
ZTEST(test_service_0x2F, tc011_sta_wrong_data_length)
{
    setup();
    uds_msg_buf_t req;
    uds_msg_buf_t resp = {0};
    memset(&req, 0, sizeof(req));
    req.data[0] = (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL;
    req.data[1] = (uint8_t)((TEST_DID_CTRL >> 8U) & (uint8_t)0xFFU);
    req.data[2] = (uint8_t)(TEST_DID_CTRL & (uint8_t)0xFFU);
    req.data[3] = (uint8_t)0x03U;
    req.data[4] = (uint8_t)0x11U;  /* Only 1 byte; data_length = 2. */
    req.length  = 5U;

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
                  "STA with wrong controlOptionRecord length must return ERR_INVALID_PARAM");
}

/**
 * TC-0x2F-012: io_control_cb returns ERR_CONDITIONS_NOT_MET → NRC 0x22.
 */
ZTEST(test_service_0x2F, tc012_cb_conditions_not_met)
{
    setup();
    s_mock_cb_return = UDS_STATUS_ERR_CONDITIONS_NOT_MET;

    /* resetToDefault: a refusal is the tester's NRC 0x22. (For returnControlToECU
     * on a DID the tester does not control, the answer is positive: tc025.) */
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x01U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  "Callback ERR_CONDITIONS_NOT_MET must propagate (→ NRC 0x22)");
}

/**
 * TC-0x2F-013: returnControlToECU (0x00) with one extra trailing byte →
 *              ERR_INVALID_PARAM (NRC 0x13). Exact length = 4 required.
 */
ZTEST(test_service_0x2F, tc013_trailing_bytes_rejected)
{
    setup();
    uds_msg_buf_t req;
    uds_msg_buf_t resp = {0};
    memset(&req, 0, sizeof(req));
    req.data[0] = (uint8_t)UDS_SID_INPUT_OUTPUT_CONTROL;
    req.data[1] = (uint8_t)((TEST_DID_CTRL >> 8U) & (uint8_t)0xFFU);
    req.data[2] = (uint8_t)(TEST_DID_CTRL & (uint8_t)0xFFU);
    req.data[3] = (uint8_t)0x00U;  /* returnControlToECU */
    req.data[4] = (uint8_t)0xFFU;  /* Unexpected trailing byte. */
    req.length  = 5U;

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_ERR_INVALID_PARAM,
                  "Trailing bytes for 0x00/0x01/0x02 must return ERR_INVALID_PARAM (NRC 0x13)");
}

/**
 * TC-0x2F-014: controlStatusRecord bytes written correctly to response.
 *              Verifies byte-exact copy from status_buf to response.
 */
ZTEST(test_service_0x2F, tc014_status_record_in_response)
{
    setup();
    s_mock_status_bytes[0] = (uint8_t)0xBEU;
    s_mock_status_bytes[1] = (uint8_t)0xEFU;
    s_mock_status_len      = (uint16_t)TEST_DATA_LEN;

    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x01U);
    uds_msg_buf_t resp = {0};

    uds_status_t rc = uds_service_0x2F_handler(&g_srv, &req, &resp);

    zassert_equal(rc, UDS_STATUS_OK, "resetToDefault must succeed");
    /* Response: [0x6F, DID_Hi, DID_Lo, controlParam, status[0], status[1]] */
    zassert_equal(resp.length, (uint16_t)(4U + TEST_DATA_LEN),
                  "Response length must be 4 + data_length");
    zassert_equal(resp.data[4], (uint8_t)0xBEU,
                  "controlStatusRecord byte 0 must be 0xBE");
    zassert_equal(resp.data[5], (uint8_t)0xEFU,
                  "controlStatusRecord byte 1 must be 0xEF");
}

/* ---- [EDS#467] ISO 14229-1:2026 §12.2, Figure 30 ---------------------- */

/** TC-0x2F-015: DID not IO-controllable in the active session → NRC 0x31
 *  (was 0x22); controllable once in EXTENDED. */
ZTEST(test_service_0x2F, tc015_not_in_session_is_0x31)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_EXT_ONLY, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp),
                  UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "not in session → 0x31 (EDS#467)");
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp), UDS_STATUS_OK,
                  "controllable in EXTENDED");
}

/** TC-0x2F-016: DID without the IO control flag → NRC 0x31 (was 0x22). */
ZTEST(test_service_0x2F, tc016_no_io_flag_is_0x31)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_NO_IO, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp),
                  UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "no IO flag → 0x31 (EDS#467)");
}

/** TC-0x2F-017: a secured DID with no IO callback, security locked → 0x31,
 *  not 0x33: "DID supported" precedes security. */
ZTEST(test_service_0x2F, tc017_unsupported_before_security)
{
    setup();
    uds_msg_buf_t req  = make_req(TEST_DID_SEC_NO_CB, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp),
                  UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "0x31 before 0x33 (EDS#467)");
}

/** TC-0x2F-018: unknown DID with a wrong total length → 0x31, not 0x13:
 *  "DID supported" precedes the total length check. */
ZTEST(test_service_0x2F, tc018_unsupported_before_length)
{
    setup();
    uds_msg_buf_t req  = make_req(0xDEADU, 0x00U);
    req.data[4] = 0x55U;
    req.length  = 5U;
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp),
                  UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE, "0x31 before 0x13 (EDS#467)");
}

/* =========================================================================
 * [EDS#654] The server ends I/O control itself
 * ========================================================================= */

static void dispatch(const uint8_t *bytes, uint16_t n)
{
    uds_msg_buf_t req;
    static uds_msg_buf_t resp;
    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    memcpy(req.data, bytes, n);
    req.length = n;
    (void)uds_server_process_request(&g_srv, &req, &resp);
}

static uint8_t count_0x00_calls(void)
{
    uint8_t n = 0U;
    for (uint8_t i = 0U; i < s_cb_n; i++) {
        if (s_cb_log[i] == 0U) { n++; }
    }
    return n;
}

/** Take control of @p did (0x03, two bytes) in the extended session, level 1 unlocked. */
static void take_control(uint16_t did)
{
    uds_msg_buf_t req = make_sta_req(did, 0x12U, 0x34U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp), UDS_STATUS_OK, "control taken");
}

/** TC-0x2F-019: an S3 timeout hands control back. (Red on main: never called.) */
ZTEST(test_service_0x2F, tc019_s3_timeout_ends_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    zassert_equal(count_0x00_calls(), 0U, "no 0x00 yet");
    for (uint32_t t = 0U; t < 5100U; t++) { (void)uds_server_tick_1ms(&g_srv); }
    zassert_equal(count_0x00_calls(), 1U, "S3 expiry: io_control_cb(0x00) once");
    zassert_equal(s_last_ctrl_len, 0U, "no control record");
    for (uint32_t t = 0U; t < 5100U; t++) { (void)uds_server_tick_1ms(&g_srv); }
    zassert_equal(count_0x00_calls(), 1U, "and not again: the record is gone");
}

/** TC-0x2F-020: 10 01 hands control back. */
ZTEST(test_service_0x2F, tc020_return_to_default_ends_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    static const uint8_t dsc_default[2] = { 0x10U, 0x01U };
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 1U, "10 01: io_control_cb(0x00) once");
}

/** TC-0x2F-021: ECUReset hands control back before the reset is performed. */
ZTEST(test_service_0x2F, tc021_ecu_reset_ends_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    static const uint8_t reset[2] = { 0x11U, 0x01U };
    dispatch(reset, 2U);
    zassert_equal(count_0x00_calls(), 1U, "11 01: io_control_cb(0x00) once");
}

/** TC-0x2F-022: a DID that was never controlled is not called; a DID the tester
 *  returned itself is not called twice. */
ZTEST(test_service_0x2F, tc022_only_controlled_dids_are_called)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    uds_msg_buf_t ret = make_req(TEST_DID_CTRL, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &ret, &resp), UDS_STATUS_OK, "tester returns control");
    zassert_equal(count_0x00_calls(), 1U, "the tester's own 0x00");
    static const uint8_t dsc_default[2] = { 0x10U, 0x01U };
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 1U, "no second call for a DID already returned");
}

/** TC-0x2F-023: a refusal at the end is not an error to anyone: the record is
 *  gone, and the next end does not call again. */
ZTEST(test_service_0x2F, tc023_refused_end_still_forgets)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    s_mock_return_for_0x00 = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    static const uint8_t dsc_default[2] = { 0x10U, 0x01U };
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 1U, "called once, refused");
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 1U, "forgotten whatever it returned");
}

/** TC-0x2F-024: a change between two non-default sessions ends only control that
 *  needed a security level (ISO 14229-1:2026 clause 9.2.1). */
ZTEST(test_service_0x2F, tc024_nondefault_change_ends_only_secured_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);      /* write_access_level 0 */
    take_control(TEST_DID_SECURED);   /* write_access_level 1 */
    static const uint8_t dsc_programming[2] = { 0x10U, 0x02U };
    dispatch(dsc_programming, 2U);
    zassert_equal(count_0x00_calls(), 1U, "only the secured DID is handed back");
    static const uint8_t dsc_default[2] = { 0x10U, 0x01U };
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 2U, "the other one ends with the return to default");
}

/** TC-0x2F-025: returnControlToECU on a DID the tester does not control is
 *  positive, even if the application would refuse (clause 12.2.1); on a DID it
 *  does control, the refusal is the tester's NRC 0x22 and the control stays. */
ZTEST(test_service_0x2F, tc025_return_control_when_not_controlled_is_positive)
{
    setup();
    s_mock_return_for_0x00 = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    uds_msg_buf_t req  = make_req(TEST_DID_CTRL, 0x00U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp), UDS_STATUS_OK,
                  "not controlled: positive despite the refusal (red on main: NRC 0x22)");
    zassert_equal(resp.data[0], 0x6FU, "6F");
    zassert_equal(resp.length, 4U, "no status record");

    s_mock_return_for_0x00 = UDS_STATUS_OK;
    take_control(TEST_DID_CTRL);
    s_mock_return_for_0x00 = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    memset(&resp, 0, sizeof(resp));
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp), UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  "controlled: the application's refusal is the answer");
    s_cb_n = 0U;
    s_mock_return_for_0x00 = UDS_STATUS_OK;
    static const uint8_t dsc_default[2] = { 0x10U, 0x01U };
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    dispatch(dsc_default, 2U);
    zassert_equal(count_0x00_calls(), 1U, "a refused return leaves the control to be ended with the session");
}

/* [EDS#731] Unlock @p seed_level through the real 0x27 handler. */
static void unlock(uint8_t seed_level)
{
    uint8_t seed_req[2] = { 0x27U, seed_level };
    uint8_t key_req[2U + 4U] = { 0x27U, (uint8_t)(seed_level + 1U), 0U, 0U, 0U, 0U };

    dispatch(seed_req, 2U);
    for (uint8_t i = 0U; i < 4U; i++) {
        key_req[2U + i] = (uint8_t)((0x10U + i) ^ 0xAAU);
    }
    dispatch(key_req, (uint16_t)sizeof(key_req));
}

/* -------------------------------------------------------------------------
 * [EDS#654] The control record itself: bound, hand-back, refusals
 * ------------------------------------------------------------------------- */

static uint16_t     s_notified[8];
static uds_status_t s_notified_rc[8];
static uint8_t      s_nn;

static void notify(uint16_t did, uds_status_t rc)
{
    if (s_nn < 8U) { s_notified[s_nn] = did; s_notified_rc[s_nn] = rc; s_nn++; }
}

/** TC-0x2F-026: set / is_controlled / clear / count. */
ZTEST(test_service_0x2F, tc026_record_set_clear_count)
{
    setup();
    zassert_equal(uds_io_control_count(), 0U, "empty at start");
    zassert_true(uds_io_control_set(TEST_DID_CTRL), "set");
    zassert_true(uds_io_control_set(TEST_DID_CTRL), "set again: no duplicate");
    zassert_true(uds_io_control_set(TEST_DID_SECURED), "set second");
    zassert_equal(uds_io_control_count(), 2U, "two DIDs");
    uds_io_control_clear(TEST_DID_CTRL);
    zassert_false(uds_io_control_is_controlled(TEST_DID_CTRL), "cleared");
    zassert_true(uds_io_control_is_controlled(TEST_DID_SECURED), "the other stays");
    uds_io_control_clear(TEST_DID_CTRL);   /* no-op */
    zassert_equal(uds_io_control_count(), 1U, "one DID");
}

/** TC-0x2F-027: the bound. A 0x2F that would exceed it is NRC 0x22 and the
 *  callback is not called, so no control exists that the stack cannot end. */
ZTEST(test_service_0x2F, tc027_bound_refuses_before_the_callback)
{
    setup();
    for (uint16_t i = 0U; i < (uint16_t)EDS_IO_CONTROL_MAX_DIDS; i++) {
        zassert_true(uds_io_control_set((uint16_t)(0xC000U + i)), "set #%u", i);
    }
    zassert_false(uds_io_control_set(0xD000U), "one more does not fit, nothing recorded");
    zassert_true(uds_io_control_has_room(0xC000U), "a DID already recorded still has room");

    uds_msg_buf_t req  = make_sta_req(TEST_DID_CTRL, 0x01U, 0x02U);
    uds_msg_buf_t resp = {0};
    zassert_equal(uds_service_0x2F_handler(&g_srv, &req, &resp), UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  "full: NRC 0x22");
    zassert_equal(s_cb_n, 0U, "the callback was not called");
    uds_msg_buf_t ret = make_req(TEST_DID_CTRL, 0x00U);
    zassert_equal(uds_service_0x2F_handler(&g_srv, &ret, &resp), UDS_STATUS_OK,
                  "returnControlToECU is never refused for want of a slot");
    uds_io_control_init();
}

/** TC-0x2F-028: end(false) calls io_control_cb(0x00, NULL, 0) once per DID,
 *  forgets them, and does not call twice. */
ZTEST(test_service_0x2F, tc028_end_all)
{
    setup();
    (void)uds_io_control_set(TEST_DID_CTRL);
    (void)uds_io_control_set(TEST_DID_SECURED);
    uds_io_control_end(false);
    zassert_equal(count_0x00_calls(), 2U, "one 0x00 per DID");
    zassert_equal(s_last_ctrl_len, 0U, "no control record");
    zassert_equal(uds_io_control_count(), 0U, "emptied");
    zassert_equal(uds_io_control_end_refusals(), 0U, "no refusals");
    uds_io_control_end(false);
    zassert_equal(count_0x00_calls(), 2U, "nothing left to call");
}

/** TC-0x2F-029: end(true) leaves a DID whose write_access_level is 0 under control. */
ZTEST(test_service_0x2F, tc029_end_secured_only)
{
    setup();
    (void)uds_io_control_set(TEST_DID_CTRL);
    (void)uds_io_control_set(TEST_DID_SECURED);
    uds_io_control_end(true);
    zassert_equal(count_0x00_calls(), 1U, "one call");
    zassert_true(uds_io_control_is_controlled(TEST_DID_CTRL), "the unsecured one continues");
    zassert_false(uds_io_control_is_controlled(TEST_DID_SECURED), "the secured one is forgotten");
}

/** TC-0x2F-030: a refusal is counted, notified, and the DID is forgotten anyway. */
ZTEST(test_service_0x2F, tc030_refusal_counted_notified_forgotten)
{
    setup();
    s_nn = 0U;
    uds_io_control_set_end_notify(notify);
    s_mock_return_for_0x00 = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    (void)uds_io_control_set(TEST_DID_CTRL);
    uds_io_control_end(false);
    uds_io_control_set_end_notify(NULL);
    zassert_equal(uds_io_control_end_refusals(), 1U, "counted");
    zassert_equal(s_nn, 1U, "notified");
    zassert_equal(s_notified[0], TEST_DID_CTRL, "which DID");
    zassert_equal(s_notified_rc[0], UDS_STATUS_ERR_CONDITIONS_NOT_MET, "what it said");
    zassert_false(uds_io_control_is_controlled(TEST_DID_CTRL), "forgotten anyway");
}

/** TC-0x2F-031: a DID that left the database is forgotten and counted, no call. */
ZTEST(test_service_0x2F, tc031_vanished_did)
{
    setup();
    (void)uds_io_control_set(0xB0FFU);   /* never registered */
    uds_io_control_end(false);
    zassert_equal(s_cb_n, 0U, "no callback to call");
    zassert_equal(uds_io_control_end_refusals(), 1U, "counted");
    zassert_false(uds_io_control_is_controlled(0xB0FFU), "forgotten");
}

/** TC-0x2F-032: uds_io_control_init() (and so uds_server_init()) forgets everything. */
ZTEST(test_service_0x2F, tc032_init_forgets)
{
    setup();
    (void)uds_io_control_set(TEST_DID_CTRL);
    uds_io_control_init();
    zassert_equal(uds_io_control_count(), 0U, "forgotten");
    zassert_equal(uds_io_control_end_refusals(), 0U, "counter zeroed");
}

/* -------------------------------------------------------------------------
 * [EDS#731] A new session or security level that no longer allows 0x2F
 * ------------------------------------------------------------------------- */

/** TC-0x2F-033: an unsecured DID that needs the extended session ends when the
 *  session changes to programming, where 0x2F could not start it. */
ZTEST(test_service_0x2F, tc033_new_session_does_not_allow_the_did)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_EXT_ONLY);
    static const uint8_t dsc_programming[2] = { 0x10U, 0x02U };
    dispatch(dsc_programming, 2U);
    zassert_equal(count_0x00_calls(), 1U, "handed back (red on main: still controlled)");
    zassert_false(uds_io_control_is_controlled(TEST_DID_EXT_ONLY), "forgotten");
}

/** TC-0x2F-034: re-entering the same session keeps unsecured control. */
ZTEST(test_service_0x2F, tc034_same_session_keeps_unsecured_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_EXT_ONLY);
    static const uint8_t dsc_extended[2] = { 0x10U, 0x03U };
    dispatch(dsc_extended, 2U);
    zassert_equal(count_0x00_calls(), 0U, "still allowed: not handed back");
    zassert_true(uds_io_control_is_controlled(TEST_DID_EXT_ONLY), "still controlled");
    uds_io_control_init();
}

/** TC-0x2F-035: an integrator's access table that allows 0x2F in the extended
 *  session only ends control on a change to programming. */
ZTEST(test_service_0x2F, tc035_access_table_forbids_0x2F_in_new_session)
{
    static const uds_access_entry_t table[] = {
        { .service_id = 0x10U, .session_mask = UDS_ACL_SESSION_ALL },
        { .service_id = 0x2FU, .session_mask = UDS_ACL_SESSION_EXTENDED },
    };
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    take_control(TEST_DID_CTRL);
    g_srv.cfg.access_table       = table;
    g_srv.cfg.access_table_count = 2U;
    static const uint8_t dsc_programming[2] = { 0x10U, 0x02U };
    dispatch(dsc_programming, 2U);
    g_srv.cfg.access_table       = NULL;
    g_srv.cfg.access_table_count = 0U;
    zassert_equal(count_0x00_calls(), 1U, "handed back (red on main: still controlled)");
}

/** TC-0x2F-036: unlocking another level inside a session ends control that the
 *  new level does not allow. */
ZTEST(test_service_0x2F, tc036_second_unlock_level_ends_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_SECURED);   /* needs level 1 */
    unlock(0x03U);
    zassert_equal(g_sec.active_level, 3U, "level 3 is now the unlocked one");
    zassert_equal(count_0x00_calls(), 1U, "handed back (red on main: still controlled)");
    zassert_false(uds_io_control_is_controlled(TEST_DID_SECURED), "forgotten");
}

/* =========================================================================
 * Survivor tests (weekly Mull run, E2): the checks that keep I/O control
 * after a session or security event (srv_io_control_still_allowed)
 * ========================================================================= */

ZTEST_SUITE(test_service_0x2F_keep, NULL, NULL, NULL, NULL, NULL);

#define TEST_DID_LVL3 (0xA0F3U)   /* IO-controllable, write level 3 */

static void register_lvl3(void)
{
    did_entry_t e;
    (void)memset(&e, 0, sizeof(e));
    e.did_id             = TEST_DID_LVL3;
    e.access_flags       = (uint8_t)DID_ACCESS_IO_CONTROL;
    e.min_session        = (uint8_t)UDS_SESSION_DEFAULT;
    e.write_access_level = 3U;
    e.data_length        = (uint16_t)TEST_DATA_LEN;
    e.io_control_cb      = mock_io_control_cb;
    e.description        = "level 3 IO";
    (void)did_database_register(&e);   /* a repeat is refused, which is fine */
}

/* The access table's level for 0x2F is asked after an unlock event: locked means handed back. */
ZTEST(test_service_0x2F_keep, test_table_level_not_unlocked_ends_control)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);            /* the DID has no level of its own */
    g_sec.active_level = 0U;                /* the table's Level 1 for 0x2F is gone */
    uds_server_end_disallowed_io_control(&g_srv, false);
    zassert_equal(count_0x00_calls(), 1U, "handed back");
    zassert_false(uds_io_control_is_controlled(TEST_DID_CTRL), "");
}

/* A DID with no level of its own is not asked for one: level 0 is not 'unlocked at level 0'. */
ZTEST(test_service_0x2F_keep, test_did_without_level_keeps_control_when_table_level_holds)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);
    uds_server_end_disallowed_io_control(&g_srv, false);
    zassert_equal(count_0x00_calls(), 0U, "kept");
    zassert_true(uds_io_control_is_controlled(TEST_DID_CTRL), "");
    uds_io_control_init();
}

/* The DID's own level is asked too: Level 1 satisfies the table but not a Level 3 DID. */
ZTEST(test_service_0x2F_keep, test_did_level_not_unlocked_ends_control)
{
    setup();
    register_lvl3();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    zassert_true(uds_io_control_set(TEST_DID_LVL3), "control recorded");
    uds_server_end_disallowed_io_control(&g_srv, false);
    zassert_false(uds_io_control_is_controlled(TEST_DID_LVL3), "the DID's level 3 is not unlocked");
}

/* The access table's session mask for 0x2F: extended is not in it. */
ZTEST(test_service_0x2F_keep, test_table_mask_without_the_active_session_ends_control)
{
    static const uds_access_entry_t table[] = {
        { .service_id = 0x10U, .session_mask = UDS_ACL_SESSION_ALL },
        { .service_id = 0x2FU,
          .session_mask = (uint8_t)(UDS_ACL_SESSION_DEFAULT | UDS_ACL_SESSION_PROGRAMMING) },
    };
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);
    g_srv.cfg.access_table       = table;
    g_srv.cfg.access_table_count = 2U;
    uds_server_end_disallowed_io_control(&g_srv, false);
    g_srv.cfg.access_table       = NULL;
    g_srv.cfg.access_table_count = 0U;
    zassert_equal(count_0x00_calls(), 1U, "extended is not allowed for 0x2F by that table");
}

/* A table pointer with a count of 0 is no table: the default one applies. */
ZTEST(test_service_0x2F_keep, test_empty_custom_table_means_the_default_table)
{
    static const uds_access_entry_t table[] = {
        { .service_id = 0x10U, .session_mask = UDS_ACL_SESSION_ALL },
    };
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);
    g_srv.cfg.access_table       = table;
    g_srv.cfg.access_table_count = 0U;
    uds_server_end_disallowed_io_control(&g_srv, false);
    g_srv.cfg.access_table       = NULL;
    zassert_equal(count_0x00_calls(), 0U, "kept under the default table");
    uds_io_control_init();
}

#if EDS_AUTH_ENABLED
/* The auth level of the current request counts as an unlock, and is put back. */
ZTEST(test_service_0x2F_keep, test_auth_level_allows_and_is_restored_after_role_end)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);
    g_sec.active_level = 0U;
    g_sec.auth_level   = 1U;      /* the request in hand holds a role mapped to Level 1 */
    uds_server_end_disallowed_io_control(&g_srv, false);
    zassert_equal(count_0x00_calls(), 0U, "the role allows it: kept");
    uds_server_end_io_control_after_role_end(&g_srv);
    zassert_equal(g_sec.auth_level, 1U, "auth_level is put back");
    /* The role has ended and no other role holds one: nothing allows the DID. */
    zassert_equal(count_0x00_calls(), 1U, "handed back after the role ended");
    g_sec.auth_level = 0U;
}

ZTEST(test_service_0x2F_keep, test_role_end_keeps_what_the_level_alone_allows)
{
    setup();
    uds_session_transition(&g_sess, UDS_SESSION_EXTENDED);
    g_sec.active_level = 1U;
    take_control(TEST_DID_CTRL);
    g_sec.auth_level = 0U;
    uds_server_end_io_control_after_role_end(&g_srv);
    zassert_equal(count_0x00_calls(), 0U, "the 0x27 level still allows it");
    uds_io_control_init();
}
#endif


/* =========================================================================
 * AUTO-GENERATED: run_all_tests — wires ZTEST functions into Unity runner
 * ========================================================================= */

extern void test_service_0x2F__tc001_null_ctx(void);
extern void test_service_0x2F__tc002_request_too_short(void);
extern void test_service_0x2F__tc003_unknown_control_param(void);
extern void test_service_0x2F__tc004_did_not_found(void);
extern void test_service_0x2F__tc005_no_io_control_cb(void);
extern void test_service_0x2F__tc006_return_control_to_ecu_ok(void);
extern void test_service_0x2F__tc007_reset_to_default_ok(void);
extern void test_service_0x2F__tc008_freeze_current_state_ok(void);
extern void test_service_0x2F__tc009_short_term_adjustment_ok(void);
extern void test_service_0x2F__tc010_sta_no_data_record(void);
extern void test_service_0x2F__tc011_sta_wrong_data_length(void);
extern void test_service_0x2F__tc012_cb_conditions_not_met(void);
extern void test_service_0x2F__tc013_trailing_bytes_rejected(void);
extern void test_service_0x2F__tc014_status_record_in_response(void);
extern void test_service_0x2F__tc015_not_in_session_is_0x31(void);
extern void test_service_0x2F__tc016_no_io_flag_is_0x31(void);
extern void test_service_0x2F__tc017_unsupported_before_security(void);
extern void test_service_0x2F__tc018_unsupported_before_length(void);
extern void test_service_0x2F__tc019_s3_timeout_ends_control(void);
extern void test_service_0x2F__tc020_return_to_default_ends_control(void);
extern void test_service_0x2F__tc021_ecu_reset_ends_control(void);
extern void test_service_0x2F__tc022_only_controlled_dids_are_called(void);
extern void test_service_0x2F__tc023_refused_end_still_forgets(void);
extern void test_service_0x2F__tc024_nondefault_change_ends_only_secured_control(void);
extern void test_service_0x2F__tc025_return_control_when_not_controlled_is_positive(void);
extern void test_service_0x2F__tc026_record_set_clear_count(void);
extern void test_service_0x2F__tc027_bound_refuses_before_the_callback(void);
extern void test_service_0x2F__tc028_end_all(void);
extern void test_service_0x2F__tc029_end_secured_only(void);
extern void test_service_0x2F__tc030_refusal_counted_notified_forgotten(void);
extern void test_service_0x2F__tc031_vanished_did(void);
extern void test_service_0x2F__tc032_init_forgets(void);
extern void test_service_0x2F__tc033_new_session_does_not_allow_the_did(void);
extern void test_service_0x2F__tc034_same_session_keeps_unsecured_control(void);
extern void test_service_0x2F__tc035_access_table_forbids_0x2F_in_new_session(void);
extern void test_service_0x2F__tc036_second_unlock_level_ends_control(void);

extern void test_service_0x2F_keep__test_table_level_not_unlocked_ends_control(void);
extern void test_service_0x2F_keep__test_did_without_level_keeps_control_when_table_level_holds(void);
extern void test_service_0x2F_keep__test_did_level_not_unlocked_ends_control(void);
extern void test_service_0x2F_keep__test_table_mask_without_the_active_session_ends_control(void);
extern void test_service_0x2F_keep__test_empty_custom_table_means_the_default_table(void);
#if EDS_AUTH_ENABLED
extern void test_service_0x2F_keep__test_auth_level_allows_and_is_restored_after_role_end(void);
#endif
#if EDS_AUTH_ENABLED
extern void test_service_0x2F_keep__test_role_end_keeps_what_the_level_alone_allows(void);
#endif

void run_all_tests(void)
{
    RUN_TEST(test_service_0x2F__tc001_null_ctx);
    RUN_TEST(test_service_0x2F__tc002_request_too_short);
    RUN_TEST(test_service_0x2F__tc003_unknown_control_param);
    RUN_TEST(test_service_0x2F__tc004_did_not_found);
    RUN_TEST(test_service_0x2F__tc005_no_io_control_cb);
    RUN_TEST(test_service_0x2F__tc006_return_control_to_ecu_ok);
    RUN_TEST(test_service_0x2F__tc007_reset_to_default_ok);
    RUN_TEST(test_service_0x2F__tc008_freeze_current_state_ok);
    RUN_TEST(test_service_0x2F__tc009_short_term_adjustment_ok);
    RUN_TEST(test_service_0x2F__tc010_sta_no_data_record);
    RUN_TEST(test_service_0x2F__tc011_sta_wrong_data_length);
    RUN_TEST(test_service_0x2F__tc012_cb_conditions_not_met);
    RUN_TEST(test_service_0x2F__tc013_trailing_bytes_rejected);
    RUN_TEST(test_service_0x2F__tc014_status_record_in_response);
    RUN_TEST(test_service_0x2F__tc015_not_in_session_is_0x31);
    RUN_TEST(test_service_0x2F__tc016_no_io_flag_is_0x31);
    RUN_TEST(test_service_0x2F__tc017_unsupported_before_security);
    RUN_TEST(test_service_0x2F__tc018_unsupported_before_length);
    RUN_TEST(test_service_0x2F__tc019_s3_timeout_ends_control);
    RUN_TEST(test_service_0x2F__tc020_return_to_default_ends_control);
    RUN_TEST(test_service_0x2F__tc021_ecu_reset_ends_control);
    RUN_TEST(test_service_0x2F__tc022_only_controlled_dids_are_called);
    RUN_TEST(test_service_0x2F__tc023_refused_end_still_forgets);
    RUN_TEST(test_service_0x2F__tc024_nondefault_change_ends_only_secured_control);
    RUN_TEST(test_service_0x2F__tc025_return_control_when_not_controlled_is_positive);
    RUN_TEST(test_service_0x2F__tc026_record_set_clear_count);
    RUN_TEST(test_service_0x2F__tc027_bound_refuses_before_the_callback);
    RUN_TEST(test_service_0x2F__tc028_end_all);
    RUN_TEST(test_service_0x2F__tc029_end_secured_only);
    RUN_TEST(test_service_0x2F__tc030_refusal_counted_notified_forgotten);
    RUN_TEST(test_service_0x2F__tc031_vanished_did);
    RUN_TEST(test_service_0x2F__tc032_init_forgets);
    RUN_TEST(test_service_0x2F__tc033_new_session_does_not_allow_the_did);
    RUN_TEST(test_service_0x2F__tc034_same_session_keeps_unsecured_control);
    RUN_TEST(test_service_0x2F__tc035_access_table_forbids_0x2F_in_new_session);
    RUN_TEST(test_service_0x2F__tc036_second_unlock_level_ends_control);
    RUN_TEST(test_service_0x2F_keep__test_table_level_not_unlocked_ends_control);
    RUN_TEST(test_service_0x2F_keep__test_did_without_level_keeps_control_when_table_level_holds);
    RUN_TEST(test_service_0x2F_keep__test_did_level_not_unlocked_ends_control);
    RUN_TEST(test_service_0x2F_keep__test_table_mask_without_the_active_session_ends_control);
    RUN_TEST(test_service_0x2F_keep__test_empty_custom_table_means_the_default_table);
#if EDS_AUTH_ENABLED
    RUN_TEST(test_service_0x2F_keep__test_auth_level_allows_and_is_restored_after_role_end);
#endif
#if EDS_AUTH_ENABLED
    RUN_TEST(test_service_0x2F_keep__test_role_end_keeps_what_the_level_alone_allows);
#endif
}
