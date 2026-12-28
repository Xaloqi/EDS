// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_service_0x29_absent.c
 * MODULE UNDER TEST: the default build, without SID 0x29 (EDS#52, PR A3).
 *
 * A build without CONFIG_EDS_AUTH / EDS_AUTH_ENABLED must behave exactly as
 * before 0x29 existed: the service is not registered and a refused secured
 * request keeps NRC 0x33 (0x34 is only for builds with 0x29, §5.1 ⚠e).
 *
 * TEST CASES:
 *   TC-29A-001  29 08 -> 7F 29 11; the tables keep 19 entries
 *   TC-29A-002  a locked 0x2E in the extended session -> 7F 2E 33
 *   TC-29A-003  [EDS#828] also without SID 0x86 (CONFIG_EDS_ROE, off by
 *               default): 86 05 02 -> 7F 86 11 in every session
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_access_table.h"
#include "did_database.h"
#include "did_handlers.h"
#include "uds_types.h"

#if EDS_AUTH_ENABLED || EDS_ROE_ENABLED
#error "test_service_0x29_absent is the build without 0x29 and 0x86"
#endif

ZTEST_SUITE(test_service_0x29_absent, NULL, NULL, NULL, NULL, NULL);

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uds_msg_buf_t      g_req;
static uds_msg_buf_t      g_resp;

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l;
    for (uint8_t i = 0U; i < n; i++) { b[i] = (uint8_t)(0x10U + i); }
    *o = n;
    return UDS_STATUS_OK;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl;
    return false;
}

static void setup(void)
{
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 10U,
        .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms = 25U, .p2_star_server_max_ms = 5000U,
        .session_ctx = &g_sess, .security_ctx = &g_sec,
        .service_table = g_uds_service_table,
        .service_table_count = (uint8_t)UDS_SERVICE_TABLE_COUNT,
    };
    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec, 0, sizeof(g_sec));
    memset(&g_srv, 0, sizeof(g_srv));
    uds_session_init(&g_sess, 5000U);
    uds_security_init(&g_sec, &sc);
    (void)did_database_init();
    (void)did_handlers_register_all();
    uds_server_init(&g_srv, &svc);
}

static void send(const uint8_t *pdu, uint16_t len)
{
    memset(&g_resp, 0, sizeof(g_resp));
    memcpy(g_req.data, pdu, len);
    g_req.length = len;
    zassert_equal(uds_server_process_request(&g_srv, &g_req, &g_resp), UDS_STATUS_OK, "");
}

ZTEST(test_service_0x29_absent, tc001_not_registered)
{
    static const uint8_t r[] = { 0x29U, 0x08U };
    static const uint8_t want[] = { 0x7FU, 0x29U, 0x11U };
    setup();
    send(r, sizeof(r));
    zassert_equal(g_resp.length, 3U, "");
    zassert_mem_equal(g_resp.data, want, 3U, "7F 29 11");
    zassert_equal(UDS_SERVICE_TABLE_COUNT, 19U, "");
    zassert_equal(UDS_ACCESS_TABLE_DEFAULT_COUNT, 19U, "");
}

ZTEST(test_service_0x29_absent, tc002_locked_keeps_0x33)
{
    static const uint8_t ext[] = { 0x10U, 0x03U };
    uint8_t wr[20] = { 0x2EU, 0xF1U, 0x90U };
    static const uint8_t want[] = { 0x7FU, 0x2EU, 0x33U };
    setup();
    send(ext, sizeof(ext));
    memset(&wr[3], 'A', 17U);
    send(wr, sizeof(wr));
    zassert_mem_equal(g_resp.data, want, 3U, "7F 2E 33 without 0x29");
}

ZTEST(test_service_0x29_absent, tc003_0x86_not_registered)
{
    static const uint8_t r[] = { 0x86U, 0x05U, 0x02U };
    static const uint8_t ext[] = { 0x10U, 0x03U };
    static const uint8_t want[] = { 0x7FU, 0x86U, 0x11U };
    setup();
    send(r, sizeof(r));
    zassert_equal(g_resp.length, 3U, "");
    zassert_mem_equal(g_resp.data, want, 3U, "7F 86 11");
    send(ext, sizeof(ext));
    send(r, sizeof(r));
    zassert_mem_equal(g_resp.data, want, 3U, "7F 86 11 in extended");
}

extern void test_service_0x29_absent__tc001_not_registered(void);
extern void test_service_0x29_absent__tc002_locked_keeps_0x33(void);
extern void test_service_0x29_absent__tc003_0x86_not_registered(void);

void run_all_tests(void)
{
    RUN_TEST(test_service_0x29_absent__tc001_not_registered);
    RUN_TEST(test_service_0x29_absent__tc002_locked_keeps_0x33);
    RUN_TEST(test_service_0x29_absent__tc003_0x86_not_registered);
}
