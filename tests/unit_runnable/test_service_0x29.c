// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_service_0x29.c
 * MODULE UNDER TEST: core/uds_services/service_0x29.c (SID 0x29
 *                    Authentication, APCE unidirectional) and its hooks in
 *                    uds_server.c / uds_security.c (EDS#52, PR A3).
 *
 * BUILD: with -DEDS_AUTH_ENABLED=1 (build_tests.sh extra_flags_for_test). The
 * default build, without 0x29, is test_service_0x29_absent.
 *
 * CRYPTO: a stub provider. Certificates are A2's real fixtures
 * (tests/auth_cert/test_cert_fixtures.h); the stub accepts a certificate
 * signature only if it is exactly the one in a fixture the test root signed,
 * and a proof only if it is the stub "signature" of the expected digest made
 * with the tester key of that certificate. Real ECDSA end to end is T1's
 * campaign against native_sim (A5).
 *
 * TEST CASES (requests go through uds_server_process_request_src()):
 *   TC-29-001  29 08 -> 69 08 02 (fail-first: 7F 29 11 before this PR)
 *   TC-29-002  0x01 -> 69 01 11 0020 challenge 0000; 0x03 -> 69 03 12 0000
 *   TC-29-003  locked 0x2E answers 0x34; after the proof it passes
 *   TC-29-004  role -> level: a DID needing level 3 is 0x34 before, 0x33 with
 *              a level-1 role (authenticated, not granted), positive with a
 *              level-3 role
 *   TC-29-005  deAuthenticate -> 69 00 10 and re-locks (0x34 again)
 *   TC-29-006  a replayed proof -> 0x24
 *   TC-29-007  a proof for an old challenge -> 0x58
 *   TC-29-008  the signed data is challengeS || challengeC
 *   TC-29-009  session change keeps the role; 0x27 is re-locked
 *   TC-29-010  inactivity timeout, restarted by every request of the source
 *   TC-29-011  ECUReset ends every state
 *   TC-29-012  a source's disconnect ends its state only
 *   TC-29-013  per source: one source's role does not serve the other
 *   TC-29-014  NRC 0x13 (every length rule), 0x12 (sub-functions outside v1)
 *   TC-29-015  NRC 0x22 (not configured, no provider), 0x24 (no 0x01)
 *   TC-29-016  NRC 0x5C (CC, ephemeral key), 0x31 (client challenge > 32)
 *   TC-29-017  NRC 0x54, 0x52, 0x51, 0x55 (missing / unmapped role)
 *   TC-29-018  NRC 0x58 (bad proof, wrong length), 0x59 (no RNG)
 *   TC-29-019  lockout shared with 0x27: 3rd failure 0x36, then 0x37 for
 *              0x29 and 0x27, persisted, expires
 *   TC-29-020  re-authentication keeps the old role until the new proof
 *   TC-29-021  0x27 unlock at another level, not authenticated -> 0x33
 *   TC-29-022  suppress bit; eds_auth_configure() argument checks
 *   TC-29-023  EDS_AUTH_NRC_GENERAL_REJECT is off by default: detailed NRCs
 *   TC-29-024  [EDS#708] deferred provider: 0x01 and 0x03 answer 0x78 at once,
 *              nothing is verified inside the request, then the result
 *   TC-29-025  refusals from the job: 0x51, 0x58, counted; other requests 0x21
 *   TC-29-026  disconnect drops the job; no state; 0x21 while the abandoned
 *              verification still runs, then a new one starts
 *   TC-29-027  functional 0x01 is refused 0x22 and starts nothing
 *   TC-29-028  a provider with only one of verify_start/verify_poll is refused
 *   TC-29-029  [EDS#739] deAuthenticate ends the I/O control the role allowed
 *   TC-29-030  [EDS#739] so does the role's inactivity timeout
 *   TC-29-031  [EDS#739] so does a DoIP disconnect without a session end
 *   TC-29-032  [EDS#739] a refusal at the hand-back is counted, control forgotten
 *   TC-29-033  [EDS#739] a 0x27 level that still allows the DID keeps control
 *   TC-29-034  [EDS#739] another source's live role keeps control
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stdbool.h>

#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "did_database.h"
#include "did_handlers.h"
#include "eds_auth.h"
#include "eds_auth_cert.h"
#include "eds_auth_crypto.h"
#include "uds_io_control.h"
#include "uds_types.h"
#include "../auth_cert/test_cert_fixtures.h"

#if !EDS_AUTH_ENABLED
#error "test_service_0x29 needs -DEDS_AUTH_ENABLED=1 (build_tests.sh)"
#endif

ZTEST_SUITE(test_service_0x29, NULL, NULL, NULL, NULL, NULL);

#define SRC_CAN   (0U)
#define SRC_DOIP  (1U)
#define DID_L3    (0xA029U)   /* read needs level 0x03 */
#define DID_W1    (0xA02AU)   /* write needs level 0x01 */
#define DID_IO    (0xA02BU)   /* [EDS#739] I/O control, needs level 0x01 */

/* -------------------------------------------------------------------------
 * Stub crypto provider
 * ------------------------------------------------------------------------- */

#define ROOT_SIGNED_MAX (4U)
static uint8_t  s_root_digest[ROOT_SIGNED_MAX][EDS_AUTH_SHA256_LEN];
static uint8_t  s_root_sig[ROOT_SIGNED_MAX][EDS_AUTH_P256_SIG_LEN];
static uint8_t  s_root_signed;
static uint8_t  s_tester_pub[EDS_AUTH_P256_PUBKEY_LEN];
static bool     s_rng_fails;
static uint8_t  s_rng_counter;
static uint32_t s_verify_calls;

/* The stub "signature" of a digest under the tester key. */
static void stub_sign(const uint8_t *digest, uint8_t *sig)
{
    for (uint8_t i = 0U; i < 32U; i++) {
        sig[i]       = digest[i];
        sig[32U + i] = (uint8_t)(digest[i] ^ 0x5AU);
    }
}

static uds_status_t stub_verify(const uint8_t *pub, const uint8_t *digest, const uint8_t *sig)
{
    s_verify_calls++;
    if (memcmp(pub, k_test_root_pub, EDS_AUTH_P256_PUBKEY_LEN) == 0) {
        for (uint8_t i = 0U; i < s_root_signed; i++) {
            if ((memcmp(digest, s_root_digest[i], EDS_AUTH_SHA256_LEN) == 0) &&
                (memcmp(sig, s_root_sig[i], EDS_AUTH_P256_SIG_LEN) == 0)) {
                return UDS_STATUS_OK;
            }
        }
        return UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    }
    if (memcmp(pub, s_tester_pub, EDS_AUTH_P256_PUBKEY_LEN) == 0) {
        uint8_t want[EDS_AUTH_P256_SIG_LEN];
        stub_sign(digest, want);
        return (memcmp(sig, want, sizeof(want)) == 0) ? UDS_STATUS_OK
                                                       : UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    }
    return UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
}

/* [EDS#708] A deferred provider: the "worker" finishes when s_done is set. */
static const uint8_t *s_def_pub;
static const uint8_t *s_def_digest;
static const uint8_t *s_def_sig;
static bool           s_def_done;
static uint32_t       s_def_starts;

static uds_status_t stub_verify_start(const uint8_t *pub, const uint8_t *digest, const uint8_t *sig)
{
    s_def_pub = pub;
    s_def_digest = digest;
    s_def_sig = sig;
    s_def_done = false;
    s_def_starts++;
    return UDS_STATUS_OK;
}

static bool stub_verify_poll(uds_status_t *result)
{
    if (!s_def_done) {
        return false;
    }
    *result = stub_verify(s_def_pub, s_def_digest, s_def_sig);
    return true;
}

static uds_status_t stub_rng(uint8_t *buf, uint8_t len)
{
    if (s_rng_fails) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    s_rng_counter++;
    for (uint8_t i = 0U; i < len; i++) {
        buf[i] = (uint8_t)(s_rng_counter * 31U + i);
    }
    return UDS_STATUS_OK;
}

static const eds_auth_crypto_ops_t k_ops = {
    .ecdsa_p256_verify = stub_verify,
    .sha256            = NULL,       /* EDS's own SHA-256 */
    .rng               = stub_rng,
};

/* Record a fixture's TBS digest and signature as "signed by the test root". */
static void root_signed(const uint8_t *der, size_t len)
{
    eds_cert_t c;
    zassert_equal(eds_cert_parse(der, len, k_test_role_oid, sizeof(k_test_role_oid), &c),
                  UDS_STATUS_OK, "fixture parses");
    (void)eds_auth_crypto_sha256(c.tbs, c.tbs_len, s_root_digest[s_root_signed]);
    memcpy(s_root_sig[s_root_signed], c.sig, EDS_AUTH_P256_SIG_LEN);
    s_root_signed++;
}

/* -------------------------------------------------------------------------
 * Stack
 * ------------------------------------------------------------------------- */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uds_msg_buf_t      g_req;
static uds_msg_buf_t      g_resp;
static bool               g_ready;
static uint32_t           s_nvm_saves;
static uint8_t            s_nvm_attempts;
static uint32_t           s_nvm_lockout;
static uint8_t            s_root_subject[128];
static size_t             s_root_subject_len;

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l;
    for (uint8_t i = 0U; i < n; i++) { b[i] = (uint8_t)(0x10U + i); }
    *o = n;
    return UDS_STATUS_OK;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)sl;
    for (uint8_t i = 0U; i < kl; i++) {
        if (k[i] != (uint8_t)(s[i] ^ 0xAAU)) { return false; }
    }
    return true;
}

static uds_status_t t_nvm_save(uint8_t attempts, uint32_t lockout_ms)
{
    s_nvm_saves++;
    s_nvm_attempts = attempts;
    s_nvm_lockout  = lockout_ms;
    return UDS_STATUS_OK;
}

static uds_status_t did_read_cb(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    (void)buf_len;
    buf[0] = 0x29U;
    *out_len = 1U;
    return UDS_STATUS_OK;
}

static uds_status_t did_write_cb(const uint8_t *buf, uint16_t len)
{
    (void)buf; (void)len;
    return UDS_STATUS_OK;
}

/* [EDS#739] I/O control mock: every call is counted by controlParam. */
static uint32_t     s_io_returns;      /* returnControlToECU (0x00) calls */
static uds_status_t s_io_return_00;    /* what the mock answers to 0x00   */

static uds_status_t did_io_cb(uint8_t param, const uint8_t *rec, uint16_t rlen,
                              uint8_t *status, uint16_t *slen)
{
    (void)rec; (void)rlen; (void)status;
    *slen = 0U;
    if (param == 0x00U) {
        s_io_returns++;
        return s_io_return_00;
    }
    return UDS_STATUS_OK;
}

static const eds_auth_role_t k_roles[] = {
    { "calibration", 0x01U },
};
static const eds_auth_role_t k_roles_l3[] = {
    { "calibration", 0x03U },
};
static eds_auth_cfg_t s_cfg;

static void configure(const eds_auth_role_t *roles, uint8_t n, bool with_subject)
{
    s_cfg.root_pubkey      = k_test_root_pub;
    s_cfg.root_subject     = with_subject ? s_root_subject : NULL;
    s_cfg.root_subject_len = with_subject ? s_root_subject_len : 0U;
    s_cfg.role_oid         = k_test_role_oid;
    s_cfg.role_oid_len     = sizeof(k_test_role_oid);
    s_cfg.roles            = roles;
    s_cfg.role_count       = n;
    zassert_equal(eds_auth_configure(&s_cfg), UDS_STATUS_OK, "configure");
}

static void setup(void)
{
    if (!g_ready) {
        static const uds_security_cfg_t sc = {
            .max_attempts     = 3U,
            .lockout_ms       = 10U,
            .key_validate_cb  = t_key,
            .seed_generate_cb = t_seed,
            .nvm_save_cb      = t_nvm_save,
        };
        static const uds_server_cfg_t svc = {
            .p2_server_max_ms      = 25U,
            .p2_star_server_max_ms = 5000U,
            .session_ctx           = &g_sess,
            .security_ctx          = &g_sec,
            .service_table         = g_uds_service_table,
            .service_table_count   = (uint8_t)UDS_SERVICE_TABLE_COUNT,
        };
        did_entry_t e;

        uds_session_init(&g_sess, 5000U);
        uds_security_init(&g_sec, &sc);
        (void)did_database_init();
        (void)did_handlers_register_all();
        memset(&e, 0, sizeof(e));
        e.did_id            = DID_L3;
        e.access_flags      = (uint8_t)DID_ACCESS_READ;
        e.min_session       = (uint8_t)UDS_SESSION_DEFAULT;
        e.read_access_level = (uint8_t)0x03U;
        e.data_length       = 1U;
        e.read_cb           = did_read_cb;
        e.description       = "0x29 test DID, read needs level 3";
        (void)did_database_register(&e);
        memset(&e, 0, sizeof(e));
        e.did_id             = DID_W1;
        e.access_flags       = (uint8_t)(DID_ACCESS_READ | DID_ACCESS_WRITE);
        e.min_session        = (uint8_t)UDS_SESSION_DEFAULT;
        e.write_access_level = (uint8_t)0x01U;
        e.data_length        = 1U;
        e.read_cb            = did_read_cb;
        e.write_cb           = did_write_cb;
        e.description        = "0x29 test DID, write needs level 1";
        (void)did_database_register(&e);
        memset(&e, 0, sizeof(e));
        e.did_id             = DID_IO;
        e.access_flags       = (uint8_t)DID_ACCESS_IO_CONTROL;
        e.min_session        = (uint8_t)UDS_SESSION_DEFAULT;
        e.write_access_level = (uint8_t)0x01U;
        e.data_length        = 1U;
        e.io_control_cb      = did_io_cb;
        e.description        = "0x29 test DID, I/O control needs level 1";
        (void)did_database_register(&e);
        uds_server_init(&g_srv, &svc);

        {   /* the root's subject = the issuer of a root-signed fixture */
            eds_cert_t c;
            (void)eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok),
                                 k_test_role_oid, sizeof(k_test_role_oid), &c);
            memcpy(s_root_subject, c.issuer, c.issuer_len);
            s_root_subject_len = c.issuer_len;
            memcpy(s_tester_pub, c.pubkey, EDS_AUTH_P256_PUBKEY_LEN);
        }
        g_ready = true;
    }

    uds_server_pending_abort(&g_srv);
    eds_auth_crypto_reset();
    s_def_starts = 0U;
    zassert_equal(eds_auth_crypto_register(&k_ops), UDS_STATUS_OK, "");
    s_root_signed = 0U;
    root_signed(k_valid_tester_ok, sizeof(k_valid_tester_ok));
    root_signed(k_valid_tester_no_role, sizeof(k_valid_tester_no_role));
    root_signed(k_valid_tester_role_max_len, sizeof(k_valid_tester_role_max_len));
    s_rng_fails    = false;
    s_verify_calls = 0U;
    s_nvm_saves    = 0U;

    eds_auth_reset();
    configure(k_roles, 1U, true);

    (void)uds_session_transition(&g_sess, UDS_SESSION_DEFAULT);
    (void)uds_security_reset(&g_sec);
    g_sec.failed_attempts  = 0U;
    g_sec.locked_out       = false;
    g_sec.lockout_timer_ms = 0U;
    g_srv.session_owner    = (uint8_t)UDS_SERVER_SRC_NONE;
    g_sess.s3_timeout_cfg_ms = 5000U;
    uds_io_control_init();                 /* [EDS#739] nothing under control */
    s_io_returns   = 0U;
    s_io_return_00 = UDS_STATUS_OK;
}

static void do_send(uint8_t src, const uint8_t *pdu, uint16_t len)
{
    memset(&g_resp, 0, sizeof(g_resp));
    memcpy(g_req.data, pdu, len);
    g_req.length = len;
    zassert_equal(uds_server_process_request_src(&g_srv, &g_req, &g_resp,
                                                 UDS_ADDRESSING_PHYSICAL, src),
                  UDS_STATUS_OK, "process");
}

/* Send a request from src; return the response length. */
static uint16_t send_src(uint8_t src, const uint8_t *pdu, uint16_t len)
{
    do_send(src, pdu, len);
    return g_resp.length;
}

static void expect_nrc(uint8_t sid, uint8_t nrc)
{
    zassert_equal(g_resp.length, 3U, "negative response length");
    zassert_equal(g_resp.data[0], 0x7FU, "negative response");
    zassert_equal(g_resp.data[1], sid, "");
    zassert_equal(g_resp.data[2], nrc, "NRC");
}

/* Build 29 01 CC Lcert cert Lch chc and send it. */
static void send_cert(uint8_t src, uint8_t cc, const uint8_t *cert, uint16_t clen,
                      const uint8_t *chc, uint16_t chlen)
{
    static uint8_t pdu[1200];
    uint16_t n = 0U;
    pdu[n++] = 0x29U; pdu[n++] = 0x01U; pdu[n++] = cc;
    pdu[n++] = (uint8_t)(clen >> 8); pdu[n++] = (uint8_t)clen;
    memcpy(&pdu[n], cert, clen); n = (uint16_t)(n + clen);
    pdu[n++] = (uint8_t)(chlen >> 8); pdu[n++] = (uint8_t)chlen;
    if (chlen > 0U) { memcpy(&pdu[n], chc, chlen); n = (uint16_t)(n + chlen); }
    (void)send_src(src, pdu, n);
}

static void send_ok_cert(uint8_t src)
{
    send_cert(src, 0x00U, k_valid_tester_ok, sizeof(k_valid_tester_ok), NULL, 0U);
}

/* The proof the tester would send for the last 0x01 response, + chc. */
static void make_proof(const uint8_t *chs, const uint8_t *chc, uint8_t chlen, uint8_t *proof)
{
    uint8_t msg[64];
    uint8_t digest[32];
    memcpy(msg, chs, 32U);
    if (chlen > 0U) { memcpy(&msg[32], chc, chlen); }
    (void)eds_auth_crypto_sha256(msg, (size_t)(32U + chlen), digest);
    stub_sign(digest, proof);
}

static void send_proof_raw(uint8_t src, const uint8_t *proof, uint16_t plen, uint16_t lepk)
{
    static uint8_t pdu[200];
    uint16_t n = 0U;
    pdu[n++] = 0x29U; pdu[n++] = 0x03U;
    pdu[n++] = (uint8_t)(plen >> 8); pdu[n++] = (uint8_t)plen;
    memcpy(&pdu[n], proof, plen); n = (uint16_t)(n + plen);
    pdu[n++] = (uint8_t)(lepk >> 8); pdu[n++] = (uint8_t)lepk;
    for (uint16_t i = 0U; i < lepk; i++) { pdu[n++] = 0x04U; }
    (void)send_src(src, pdu, n);
}

/* Full exchange from src with tester_ok; asserts success. */
static void authenticate(uint8_t src)
{
    uint8_t chs[32];
    uint8_t proof[64];
    send_ok_cert(src);
    zassert_equal(g_resp.length, 39U, "0x01 positive");
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    send_proof_raw(src, proof, 64U, 0U);
    zassert_equal(g_resp.length, 5U, "0x03 positive");
    zassert_equal(g_resp.data[2], 0x12U, "");
}

static void extended(uint8_t src)
{
    static const uint8_t r[] = { 0x10U, 0x03U };
    (void)send_src(src, r, sizeof(r));
    zassert_equal(g_resp.data[0], 0x50U, "extended session");
}

/* 2E A0 2A 01: the 0x2E ACL row and the DID both need level 1. */
static void write_vin(uint8_t src)
{
    static const uint8_t r[] = { 0x2EU, 0xA0U, 0x2AU, 0x01U };
    (void)send_src(src, r, sizeof(r));
}

static void read_l3(uint8_t src)
{
    static const uint8_t r[] = { 0x22U, 0xA0U, 0x29U };
    (void)send_src(src, r, sizeof(r));
}

/* ------------------------------------------------------------------------- */

/* -- [EDS#708] deferred verification -------------------------------------- */

static const eds_auth_crypto_ops_t k_ops_deferred = {
    .ecdsa_p256_verify = stub_verify,
    .sha256            = NULL,
    .rng               = stub_rng,
    .verify_start      = stub_verify_start,
    .verify_poll       = stub_verify_poll
};

static void setup_deferred(void)
{
    setup();
    zassert_equal(eds_auth_crypto_register(&k_ops_deferred), UDS_STATUS_OK, "");
}

/* Let the "worker" finish and take the job's final frame into g_resp. */
static void finish_job(void)
{
    s_def_done = true;
    memset(&g_resp, 0, sizeof(g_resp));
    zassert_equal(uds_server_poll(&g_srv, &g_resp), UDS_POLL_FRAME, "final frame");
    uds_server_frame_sent(&g_srv);
}

ZTEST(test_service_0x29, tc001_configuration_apce)
{
    static const uint8_t r[] = { 0x29U, 0x08U };
    static const uint8_t want[] = { 0x69U, 0x08U, 0x02U };
    setup();
    zassert_equal(send_src(SRC_CAN, r, sizeof(r)), 3U, "");
    zassert_mem_equal(g_resp.data, want, 3U, "69 08 02 (APCE)");
}

ZTEST(test_service_0x29, tc002_exchange_layout)
{
    uint8_t chs[32];
    uint8_t proof[64];
    static const uint8_t want01[] = { 0x69U, 0x01U, 0x11U, 0x00U, 0x20U };
    static const uint8_t want03[] = { 0x69U, 0x03U, 0x12U, 0x00U, 0x00U };
    setup();
    send_ok_cert(SRC_CAN);
    zassert_equal(g_resp.length, 39U, "69 01 11 0020 chs(32) 0000");
    zassert_mem_equal(g_resp.data, want01, 5U, "");
    zassert_equal(g_resp.data[37], 0x00U, "Lepk MSB");
    zassert_equal(g_resp.data[38], 0x00U, "Lepk LSB");
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "not before the proof");
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    zassert_mem_equal(g_resp.data, want03, 5U, "");
    zassert_equal(eds_auth_level(SRC_CAN), 0x01U, "calibration -> level 1");
}

ZTEST(test_service_0x29, tc003_locked_service_0x34_then_granted)
{
    setup();
    extended(SRC_CAN);
    write_vin(SRC_CAN);
    expect_nrc(0x2EU, 0x34U);
    authenticate(SRC_CAN);
    write_vin(SRC_CAN);
    zassert_equal(g_resp.data[0], 0x6EU, "write passes with the role");
    zassert_equal(g_sec.active_level, 0U, "0x27 untouched");
}

ZTEST(test_service_0x29, tc004_role_level_and_did)
{
    setup();
    read_l3(SRC_CAN);
    expect_nrc(0x22U, 0x34U);
    authenticate(SRC_CAN);              /* level 1 */
    read_l3(SRC_CAN);
    expect_nrc(0x22U, 0x33U);           /* authenticated, the role does not grant it */
    configure(k_roles_l3, 1U, true);
    authenticate(SRC_CAN);              /* level 3 */
    read_l3(SRC_CAN);
    zassert_equal(g_resp.data[0], 0x62U, "level-3 role reads it");
    extended(SRC_CAN);
    write_vin(SRC_CAN);
    expect_nrc(0x2EU, 0x33U);           /* level 3 is not level 1 */
}

ZTEST(test_service_0x29, tc005_deauthenticate)
{
    static const uint8_t r[] = { 0x29U, 0x00U };
    static const uint8_t want[] = { 0x69U, 0x00U, 0x10U };
    setup();
    extended(SRC_CAN);
    authenticate(SRC_CAN);
    zassert_equal(send_src(SRC_CAN, r, sizeof(r)), 3U, "");
    zassert_mem_equal(g_resp.data, want, 3U, "69 00 10");
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "");
    write_vin(SRC_CAN);
    expect_nrc(0x2EU, 0x34U);
    /* deAuthenticate when not authenticated is still positive */
    zassert_equal(send_src(SRC_CAN, r, sizeof(r)), 3U, "");
    zassert_equal(g_resp.data[2], 0x10U, "");
}

ZTEST(test_service_0x29, tc006_replayed_proof)
{
    uint8_t chs[32];
    uint8_t proof[64];
    setup();
    send_ok_cert(SRC_CAN);
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    zassert_equal(g_resp.data[0], 0x69U, "first proof accepted");
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x24U);           /* the challenge is used up */
}

ZTEST(test_service_0x29, tc007_proof_for_old_challenge)
{
    uint8_t old[32];
    uint8_t proof[64];
    setup();
    send_ok_cert(SRC_CAN);
    memcpy(old, &g_resp.data[5], 32U);
    send_ok_cert(SRC_CAN);              /* new challenge replaces it */
    zassert_true(memcmp(old, &g_resp.data[5], 32U) != 0, "a fresh challenge");
    make_proof(old, NULL, 0U, proof);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x58U);
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "");
}

ZTEST(test_service_0x29, tc008_signed_data_includes_client_challenge)
{
    static const uint8_t chc[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    uint8_t chs[32];
    uint8_t proof[64];
    setup();
    send_cert(SRC_CAN, 0U, k_valid_tester_ok, sizeof(k_valid_tester_ok), chc, sizeof(chc));
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);   /* omits challengeC */
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x58U);
    send_cert(SRC_CAN, 0U, k_valid_tester_ok, sizeof(k_valid_tester_ok), chc, sizeof(chc));
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, chc, sizeof(chc), proof);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    zassert_equal(g_resp.data[0], 0x69U, "challengeS || challengeC");
}

ZTEST(test_service_0x29, tc009_session_change_keeps_role)
{
    static const uint8_t def[] = { 0x10U, 0x01U };
    static const uint8_t seed[] = { 0x27U, 0x01U };
    uint8_t key[6] = { 0x27U, 0x02U };
    setup();
    extended(SRC_CAN);
    (void)send_src(SRC_CAN, seed, sizeof(seed));
    for (uint8_t i = 0U; i < 4U; i++) { key[2U + i] = (uint8_t)(g_resp.data[2U + i] ^ 0xAAU); }
    (void)send_src(SRC_CAN, key, sizeof(key));
    zassert_equal(g_sec.active_level, 0x01U, "0x27 unlocked");
    authenticate(SRC_CAN);
    (void)send_src(SRC_CAN, def, sizeof(def));
    zassert_equal(g_sec.active_level, 0U, "0x27 re-locked by the session change");
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "the role stays (§5.1 ⚠c)");
    extended(SRC_CAN);
    write_vin(SRC_CAN);
    zassert_equal(g_resp.data[0], 0x6EU, "the role still grants level 1");
}

ZTEST(test_service_0x29, tc010_inactivity_timeout)
{
    static const uint8_t tp[] = { 0x3EU, 0x00U };
    setup();
    authenticate(SRC_CAN);
    for (uint32_t i = 0U; i < (EDS_AUTH_TIMEOUT_MS - 1U); i++) { (void)uds_server_tick_1ms(&g_srv); }
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "1 ms before the timeout");
    (void)send_src(SRC_CAN, tp, sizeof(tp));               /* restarts it */
    for (uint32_t i = 0U; i < (EDS_AUTH_TIMEOUT_MS - 1U); i++) { (void)uds_server_tick_1ms(&g_srv); }
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "restarted by 3E 00");
    (void)send_src(SRC_DOIP, tp, sizeof(tp));              /* another source: no restart */
    (void)uds_server_tick_1ms(&g_srv);
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "timed out");
    read_l3(SRC_CAN);
    expect_nrc(0x22U, 0x34U);
}

ZTEST(test_service_0x29, tc011_ecu_reset_ends_states)
{
    static const uint8_t rst[] = { 0x11U, 0x01U };
    uint8_t type = 0U;
    setup();
    authenticate(SRC_CAN);
    authenticate(SRC_DOIP);
    (void)send_src(SRC_CAN, rst, sizeof(rst));
    zassert_equal(g_resp.data[0], 0x51U, "");
    zassert_equal(uds_server_take_pending_reset(&g_srv, &type), UDS_STATUS_OK, "");
    zassert_equal(type, 0x01U, "");
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "");
    zassert_false(eds_auth_is_authenticated(SRC_DOIP), "");
}

ZTEST(test_service_0x29, tc012_disconnect_ends_that_source)
{
    setup();
    authenticate(SRC_CAN);
    authenticate(SRC_DOIP);
    uds_server_source_disconnected(&g_srv, SRC_DOIP);
    zassert_false(eds_auth_is_authenticated(SRC_DOIP), "");
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "CAN keeps its role");
}

ZTEST(test_service_0x29, tc013_state_per_source)
{
    setup();
    configure(k_roles_l3, 1U, true);
    authenticate(SRC_DOIP);
    read_l3(SRC_CAN);
    expect_nrc(0x22U, 0x34U);           /* DoIP's role does not serve CAN */
    read_l3(SRC_DOIP);
    zassert_equal(g_resp.data[0], 0x62U, "");
    zassert_equal(g_sec.auth_level, 0U, "the level lives only during a request");
}

ZTEST(test_service_0x29, tc014_length_and_subfunction)
{
    static const uint8_t sid_only[] = { 0x29U };
    static const uint8_t de_long[]  = { 0x29U, 0x00U, 0x00U };
    static const uint8_t cfg_long[] = { 0x29U, 0x08U, 0x00U };
    static const uint8_t c_short[]  = { 0x29U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U };
    static const uint8_t c_lcert[]  = { 0x29U, 0x01U, 0x00U, 0x00U, 0x05U, 0x00U, 0x00U };
    static const uint8_t c_extra[]  = { 0x29U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0xAAU };
    static const uint8_t p_short[]  = { 0x29U, 0x03U, 0x00U, 0x00U, 0x00U };
    static const uint8_t p_lpown[]  = { 0x29U, 0x03U, 0x00U, 0x40U, 0x00U, 0x00U };
    static const uint8_t p_extra[]  = { 0x29U, 0x03U, 0x00U, 0x00U, 0x00U, 0x00U, 0xAAU };
    static const uint8_t sf[]       = { 0x02U, 0x04U, 0x05U, 0x06U, 0x07U, 0x09U, 0x7FU };
    setup();
    (void)send_src(SRC_CAN, sid_only, sizeof(sid_only)); expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, de_long, sizeof(de_long));   expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, cfg_long, sizeof(cfg_long)); expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, c_short, sizeof(c_short));   expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, c_lcert, sizeof(c_lcert));   expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, c_extra, sizeof(c_extra));   expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, p_short, sizeof(p_short));   expect_nrc(0x29U, 0x13U);
    (void)send_src(SRC_CAN, p_lpown, sizeof(p_lpown));   expect_nrc(0x29U, 0x13U);
    /* length before sequence: 0x13 although no 0x01 came first */
    (void)send_src(SRC_CAN, p_extra, sizeof(p_extra));   expect_nrc(0x29U, 0x13U);
    for (uint8_t i = 0U; i < sizeof(sf); i++) {
        uint8_t r[2] = { 0x29U, sf[i] };
        (void)send_src(SRC_CAN, r, 2U);
        expect_nrc(0x29U, 0x12U);
    }
    zassert_equal(g_sec.failed_attempts, 0U, "format errors are not attempts");
}

ZTEST(test_service_0x29, tc015_conditions_and_sequence)
{
    uint8_t proof[64] = { 0 };
    setup();
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x24U);           /* no 0x01 before */
    eds_auth_reset();                   /* not configured */
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x22U);
    configure(k_roles, 1U, true);
    eds_auth_crypto_reset();            /* no provider */
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x22U);
    zassert_equal(g_sec.failed_attempts, 0U, "a missing provider is not an attempt");
}

ZTEST(test_service_0x29, tc016_config_and_client_challenge)
{
    static uint8_t chc[33];
    uint8_t chs[32];
    uint8_t proof[64];
    setup();
    send_cert(SRC_CAN, 0x01U, k_valid_tester_ok, sizeof(k_valid_tester_ok), NULL, 0U);
    expect_nrc(0x29U, 0x5CU);
    send_cert(SRC_CAN, 0U, k_valid_tester_ok, sizeof(k_valid_tester_ok), chc, 33U);
    expect_nrc(0x29U, 0x31U);
    send_ok_cert(SRC_CAN);
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    send_proof_raw(SRC_CAN, proof, 64U, 65U);   /* an ephemeral key */
    expect_nrc(0x29U, 0x5CU);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x24U);           /* that attempt ended the exchange */
    zassert_equal(g_sec.failed_attempts, 0U, "configuration refusals are not attempts");
}

ZTEST(test_service_0x29, tc017_certificate_nrcs)
{
    static uint8_t bad_sig[sizeof(k_valid_tester_ok)];
    static const uint8_t other_name[] = { 0x30U, 0x00U };
    setup();
    send_cert(SRC_CAN, 0U, k_bad_truncated_by_1, sizeof(k_bad_truncated_by_1), NULL, 0U);
    expect_nrc(0x29U, 0x54U);
    send_cert(SRC_CAN, 0U, k_bad_role_empty, sizeof(k_bad_role_empty), NULL, 0U);
    expect_nrc(0x29U, 0x54U);           /* a malformed role is a format error */
    g_sec.failed_attempts = 0U;
    /* signed by another root, same issuer name: the signature tells */
    send_cert(SRC_CAN, 0U, k_valid_tester_other_root, sizeof(k_valid_tester_other_root), NULL, 0U);
    expect_nrc(0x29U, 0x51U);
    memcpy(bad_sig, k_valid_tester_ok, sizeof(bad_sig));
    bad_sig[sizeof(bad_sig) - 1U] ^= 0x01U;     /* last byte of s */
    send_cert(SRC_CAN, 0U, bad_sig, sizeof(bad_sig), NULL, 0U);
    expect_nrc(0x29U, 0x51U);
    g_sec.failed_attempts = 0U;
    /* issuer is not the configured root's subject */
    s_cfg.root_subject = other_name;
    s_cfg.root_subject_len = sizeof(other_name);
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x52U);
    configure(k_roles, 1U, false);      /* bare root key: no issuer check */
    send_ok_cert(SRC_CAN);
    zassert_equal(g_resp.data[0], 0x69U, "");
    g_sec.failed_attempts = 0U;
    send_cert(SRC_CAN, 0U, k_valid_tester_no_role, sizeof(k_valid_tester_no_role), NULL, 0U);
    expect_nrc(0x29U, 0x55U);           /* no role */
    send_cert(SRC_CAN, 0U, k_valid_tester_role_max_len, sizeof(k_valid_tester_role_max_len), NULL, 0U);
    expect_nrc(0x29U, 0x55U);           /* a role not in the map */
    zassert_equal(g_sec.failed_attempts, 2U, "each certificate refusal counts");
}

ZTEST(test_service_0x29, tc018_proof_and_challenge_nrcs)
{
    uint8_t proof[64] = { 0 };
    setup();
    send_ok_cert(SRC_CAN);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x58U);
    send_ok_cert(SRC_CAN);
    send_proof_raw(SRC_CAN, proof, 63U, 0U);
    expect_nrc(0x29U, 0x58U);
    zassert_equal(g_sec.failed_attempts, 2U, "refused proofs count");
    g_sec.failed_attempts = 0U;
    s_rng_fails = true;
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x59U);
    zassert_equal(g_sec.failed_attempts, 0U, "no RNG is not the tester's attempt");
}

ZTEST(test_service_0x29, tc019_lockout_shared_with_0x27)
{
    uint8_t proof[64] = { 0 };
    static const uint8_t seed[] = { 0x27U, 0x01U };
    setup();
    send_cert(SRC_CAN, 0U, k_valid_tester_no_role, sizeof(k_valid_tester_no_role), NULL, 0U);
    expect_nrc(0x29U, 0x55U);
    zassert_equal(s_nvm_attempts, 1U, "persisted like 0x27");
    send_ok_cert(SRC_CAN);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x58U);
    send_cert(SRC_CAN, 0U, k_valid_tester_no_role, sizeof(k_valid_tester_no_role), NULL, 0U);
    expect_nrc(0x29U, 0x36U);           /* the third failure starts the lockout */
    zassert_true(g_sec.locked_out, "");
    zassert_equal(s_nvm_lockout, 10U, "lockout persisted");
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x37U);           /* even a good certificate */
    extended(SRC_CAN);
    (void)send_src(SRC_CAN, seed, sizeof(seed));
    expect_nrc(0x27U, 0x37U);           /* and 0x27 */
    for (uint8_t i = 0U; i < 10U; i++) { (void)uds_server_tick_1ms(&g_srv); }
    authenticate(SRC_CAN);
    zassert_equal(g_sec.failed_attempts, 0U, "");
}

ZTEST(test_service_0x29, tc020_reauthentication_keeps_old_role)
{
    uint8_t proof[64] = { 0 };
    setup();
    authenticate(SRC_CAN);
    send_ok_cert(SRC_CAN);
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "kept while the new one runs");
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x58U);
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "a failed re-authentication keeps it");
    configure(k_roles_l3, 1U, true);    /* also ends every state */
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "");
}

ZTEST(test_service_0x29, tc021_unlocked_elsewhere_keeps_0x33)
{
    static const uint8_t seed[] = { 0x27U, 0x01U };
    uint8_t key[6] = { 0x27U, 0x02U };
    setup();
    extended(SRC_CAN);
    (void)send_src(SRC_CAN, seed, sizeof(seed));
    for (uint8_t i = 0U; i < 4U; i++) { key[2U + i] = (uint8_t)(g_resp.data[2U + i] ^ 0xAAU); }
    (void)send_src(SRC_CAN, key, sizeof(key));
    read_l3(SRC_CAN);
    expect_nrc(0x22U, 0x33U);           /* unlocked (level 1): not "authentication required" */
}

ZTEST(test_service_0x29, tc022_suppress_and_configure_args)
{
    static const uint8_t r[] = { 0x29U, 0x80U };
    static const uint8_t bad_key[65] = { 0x02U };
    static const eds_auth_role_t even[] = { { "x", 0x02U } };
    static const eds_auth_role_t zero[] = { { "x", 0x00U } };
    static const eds_auth_role_t empty[] = { { "", 0x01U } };
    static const eds_auth_role_t longn[] = { { "123456789012345678901234567890123", 0x01U } };
    eds_auth_cfg_t c;
    setup();
    authenticate(SRC_CAN);
    zassert_equal(send_src(SRC_CAN, r, sizeof(r)), 0U, "29 80: no response");
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "but deauthenticated");

    zassert_equal(eds_auth_configure(NULL), UDS_STATUS_ERR_NULL_PTR, "");
    c = s_cfg; c.root_pubkey = bad_key;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "key prefix");
    c = s_cfg; c.role_oid_len = 0U;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "OID length");
    c = s_cfg; c.role_count = 0U;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "no roles");
    c = s_cfg; c.roles = even;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "even level");
    c = s_cfg; c.roles = zero;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "level 0");
    c = s_cfg; c.roles = empty;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "empty name");
    c = s_cfg; c.roles = longn;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "33-byte name");
    c = s_cfg; c.root_subject_len = 0U;
    zassert_equal(eds_auth_configure(&c), UDS_STATUS_ERR_INVALID_PARAM, "subject without length");
}

ZTEST(test_service_0x29, tc023_detailed_nrcs_by_default)
{
    setup();
    zassert_equal(EDS_AUTH_NRC_GENERAL_REJECT, 0, "detailed NRCs unless chosen");
    send_cert(SRC_CAN, 0U, k_valid_tester_no_role, sizeof(k_valid_tester_no_role), NULL, 0U);
    zassert_equal(g_resp.data[2], 0x55U, "");
}

ZTEST(test_service_0x29, tc024_deferred_exchange)
{
    uint8_t chs[32];
    uint8_t proof[64];
    setup_deferred();
    extended(SRC_CAN);
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x78U);
    zassert_equal(s_def_starts, 1U, "one verification started");
    zassert_equal(s_verify_calls, 0U, "nothing verified inside the request");
    zassert_equal(uds_server_poll(&g_srv, &g_resp), UDS_POLL_NOTHING_NOW, "still running");
    finish_job();
    zassert_equal(g_resp.length, 39U, "0x01 positive after 0x78");
    zassert_equal(g_resp.data[1], 0x01U, "");
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x78U);
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "not before the result");
    finish_job();
    zassert_equal(g_resp.length, 5U, "0x03 positive");
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "authenticated");
    zassert_equal(uds_server_poll(&g_srv, &g_resp), UDS_POLL_IDLE, "job released");
    write_vin(SRC_CAN);
    zassert_equal(g_resp.data[0], 0x6EU, "the role grants the write");
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x24U);                 /* replay */
}

ZTEST(test_service_0x29, tc025_deferred_refusals_and_busy)
{
    uint8_t chs[32];
    uint8_t proof[64];
    static const uint8_t tp[] = { 0x3EU, 0x00U };
    setup_deferred();
    s_root_signed = 0U;                       /* the root "never signed" it */
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x78U);
    (void)send_src(SRC_DOIP, tp, sizeof(tp));
    expect_nrc(0x3EU, 0x21U);                 /* busy while the job runs */
    finish_job();
    expect_nrc(0x29U, 0x51U);
    zassert_equal(g_sec.failed_attempts, 1U, "counted");
    root_signed(k_valid_tester_ok, sizeof(k_valid_tester_ok));
    send_ok_cert(SRC_CAN);
    finish_job();
    zassert_equal(g_resp.length, 39U, "");
    memcpy(chs, &g_resp.data[5], 32U);
    make_proof(chs, NULL, 0U, proof);
    proof[0] ^= 0x01U;
    send_proof_raw(SRC_CAN, proof, 64U, 0U);
    expect_nrc(0x29U, 0x78U);
    finish_job();
    expect_nrc(0x29U, 0x58U);
    zassert_equal(g_sec.failed_attempts, 2U, "counted");
}

ZTEST(test_service_0x29, tc026_deferred_dropped_on_disconnect)
{
    setup_deferred();
    send_ok_cert(SRC_DOIP);
    expect_nrc(0x29U, 0x78U);
    (void)uds_server_end_session(&g_srv, SRC_DOIP);      /* as the DoIP server does */
    uds_server_source_disconnected(&g_srv, SRC_DOIP);
    zassert_equal(uds_server_poll(&g_srv, &g_resp), UDS_POLL_IDLE, "job dropped");
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x21U);                 /* the abandoned one still runs */
    s_def_done = true;
    send_ok_cert(SRC_CAN);
    expect_nrc(0x29U, 0x78U);                 /* a new one starts */
    zassert_equal(s_def_starts, 2U, "");
    zassert_false(eds_auth_is_authenticated(SRC_DOIP), "no state from the dropped one");
    finish_job();
    zassert_equal(g_resp.length, 39U, "");
}

ZTEST(test_service_0x29, tc027_deferred_functional_refused)
{
    static uint8_t pdu[1200];
    uint16_t clen = (uint16_t)sizeof(k_valid_tester_ok);
    uint16_t n = 0U;
    setup_deferred();
    pdu[n++] = 0x29U; pdu[n++] = 0x01U; pdu[n++] = 0x00U;
    pdu[n++] = (uint8_t)(clen >> 8); pdu[n++] = (uint8_t)clen;
    memcpy(&pdu[n], k_valid_tester_ok, clen); n = (uint16_t)(n + clen);
    pdu[n++] = 0x00U; pdu[n++] = 0x00U;
    memset(&g_resp, 0, sizeof(g_resp));
    memcpy(g_req.data, pdu, n);
    g_req.length = n;
    (void)uds_server_process_request_src(&g_srv, &g_req, &g_resp,
                                         UDS_ADDRESSING_FUNCTIONAL, SRC_CAN);
    zassert_equal(s_def_starts, 0U, "nothing started");
    zassert_equal(uds_server_poll(&g_srv, &g_resp), UDS_POLL_IDLE, "no job");
}

ZTEST(test_service_0x29, tc028_half_a_deferred_provider_refused)
{
    static const eds_auth_crypto_ops_t half = {
        .ecdsa_p256_verify = stub_verify,
        .verify_start      = stub_verify_start
    };
    setup();
    zassert_equal(eds_auth_crypto_register(&half), UDS_STATUS_ERR_INVALID_PARAM, "");
    zassert_false(eds_auth_crypto_verify_is_deferred(), "the synchronous one stays");
}

/* -- [EDS#739] I/O control ends with the 0x29 role that allowed it --------- */

/* 2F A0 2B 02: freezeCurrentState on DID_IO; needs the extended session. */
static void take_io(uint8_t src)
{
    static const uint8_t r[] = { 0x2FU, 0xA0U, 0x2BU, 0x02U };
    (void)send_src(src, r, sizeof(r));
    zassert_equal(g_resp.data[0], 0x6FU, "0x2F accepted under the role");
    zassert_true(uds_io_control_is_controlled(DID_IO), "under control");
}

static void expect_handed_back(void)
{
    zassert_equal(s_io_returns, 1U, "io_control_cb(0x00) called once (red on main: 0)");
    zassert_false(uds_io_control_is_controlled(DID_IO), "forgotten (red on main: still controlled)");
}

static void expect_kept(void)
{
    zassert_equal(s_io_returns, 0U, "no hand-back");
    zassert_true(uds_io_control_is_controlled(DID_IO), "control stays");
}

static void unlock_0x27_level1(uint8_t src)
{
    static const uint8_t seed[] = { 0x27U, 0x01U };
    uint8_t key[6] = { 0x27U, 0x02U };
    (void)send_src(src, seed, sizeof(seed));
    for (uint8_t i = 0U; i < 4U; i++) { key[2U + i] = (uint8_t)(g_resp.data[2U + i] ^ 0xAAU); }
    (void)send_src(src, key, sizeof(key));
    zassert_equal(g_sec.active_level, 0x01U, "0x27 level 1 unlocked");
}

ZTEST(test_service_0x29, tc029_deauthenticate_ends_io_control)
{
    static const uint8_t deauth[] = { 0x29U, 0x00U };
    setup();
    authenticate(SRC_CAN);
    extended(SRC_CAN);
    take_io(SRC_CAN);
    (void)send_src(SRC_CAN, deauth, sizeof(deauth));
    zassert_equal(g_resp.data[0], 0x69U, "deAuthenticate answered");
    expect_handed_back();
}

ZTEST(test_service_0x29, tc030_role_timeout_ends_io_control)
{
    setup();
    authenticate(SRC_CAN);
    extended(SRC_CAN);
    take_io(SRC_CAN);
    /* S3 would hand control back at the same tick as the role timeout: keep it
     * longer, so only the role's end can be what ends control. */
    g_sess.s3_timeout_cfg_ms = 60000U;
    g_sess.s3_timer_ms       = 60000U;
    for (uint32_t i = 0U; i < (EDS_AUTH_TIMEOUT_MS - 1U); i++) { (void)uds_server_tick_1ms(&g_srv); }
    expect_kept();
    (void)uds_server_tick_1ms(&g_srv);
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "role timed out");
    expect_handed_back();
}

ZTEST(test_service_0x29, tc031_disconnect_ends_io_control)
{
    setup();
    authenticate(SRC_DOIP);
    extended(SRC_DOIP);
    take_io(SRC_DOIP);
    uds_server_source_disconnected(&g_srv, SRC_DOIP);   /* no uds_server_end_session() */
    zassert_false(eds_auth_is_authenticated(SRC_DOIP), "role ended");
    expect_handed_back();
}

ZTEST(test_service_0x29, tc032_refusal_counted_and_forgotten)
{
    static const uint8_t deauth[] = { 0x29U, 0x00U };
    uint32_t before;
    setup();
    authenticate(SRC_CAN);
    extended(SRC_CAN);
    take_io(SRC_CAN);
    s_io_return_00 = UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    before = uds_io_control_end_refusals();
    (void)send_src(SRC_CAN, deauth, sizeof(deauth));
    expect_handed_back();
    zassert_equal(uds_io_control_end_refusals(), before + 1U, "the refusal is counted");
}

ZTEST(test_service_0x29, tc033_0x27_level_that_still_allows_keeps_control)
{
    static const uint8_t deauth[] = { 0x29U, 0x00U };
    setup();
    extended(SRC_CAN);
    unlock_0x27_level1(SRC_CAN);
    authenticate(SRC_CAN);
    take_io(SRC_CAN);
    (void)send_src(SRC_CAN, deauth, sizeof(deauth));
    zassert_false(eds_auth_is_authenticated(SRC_CAN), "role ended");
    expect_kept();
}

ZTEST(test_service_0x29, tc034_other_live_role_keeps_control)
{
    static const uint8_t deauth[] = { 0x29U, 0x00U };
    setup();
    authenticate(SRC_DOIP);
    authenticate(SRC_CAN);
    extended(SRC_CAN);
    take_io(SRC_CAN);
    (void)send_src(SRC_CAN, deauth, sizeof(deauth));
    zassert_true(eds_auth_is_authenticated(SRC_DOIP), "DoIP keeps its role");
    expect_kept();
    uds_server_source_disconnected(&g_srv, SRC_DOIP);   /* the last role ends */
    expect_handed_back();
}

/* [EDS#795] A verified proof clears the failure counter and persists the
 * cleared value, as 0x27's correct key does: without the NVM write, a reset
 * brings the old count back (GHSA-2hrj-mpvq-96pc area). The scoping sample's
 * mutant that dropped the write survived: tc019 checked only the RAM value. */
ZTEST(test_service_0x29, tc035_success_persists_cleared_counter)
{
    uint32_t saves;
    setup();
    send_cert(SRC_CAN, 0U, k_valid_tester_no_role, sizeof(k_valid_tester_no_role), NULL, 0U);
    expect_nrc(0x29U, 0x55U);
    zassert_equal(g_sec.failed_attempts, 1U, "one refusal counted");
    zassert_equal(s_nvm_attempts, 1U, "and persisted");
    saves = s_nvm_saves;
    authenticate(SRC_CAN);
    zassert_equal(g_sec.failed_attempts, 0U, "cleared in RAM");
    zassert_equal(s_nvm_saves, saves + 1U, "one NVM write for the clear");
    zassert_equal(s_nvm_attempts, 0U, "the cleared count is persisted");
    zassert_equal(s_nvm_lockout, 0U, "with no lockout");
}

extern void test_service_0x29__tc001_configuration_apce(void);
extern void test_service_0x29__tc002_exchange_layout(void);
extern void test_service_0x29__tc003_locked_service_0x34_then_granted(void);
extern void test_service_0x29__tc004_role_level_and_did(void);
extern void test_service_0x29__tc005_deauthenticate(void);
extern void test_service_0x29__tc006_replayed_proof(void);
extern void test_service_0x29__tc007_proof_for_old_challenge(void);
extern void test_service_0x29__tc008_signed_data_includes_client_challenge(void);
extern void test_service_0x29__tc009_session_change_keeps_role(void);
extern void test_service_0x29__tc010_inactivity_timeout(void);
extern void test_service_0x29__tc011_ecu_reset_ends_states(void);
extern void test_service_0x29__tc012_disconnect_ends_that_source(void);
extern void test_service_0x29__tc013_state_per_source(void);
extern void test_service_0x29__tc014_length_and_subfunction(void);
extern void test_service_0x29__tc015_conditions_and_sequence(void);
extern void test_service_0x29__tc016_config_and_client_challenge(void);
extern void test_service_0x29__tc017_certificate_nrcs(void);
extern void test_service_0x29__tc018_proof_and_challenge_nrcs(void);
extern void test_service_0x29__tc019_lockout_shared_with_0x27(void);
extern void test_service_0x29__tc020_reauthentication_keeps_old_role(void);
extern void test_service_0x29__tc021_unlocked_elsewhere_keeps_0x33(void);
extern void test_service_0x29__tc022_suppress_and_configure_args(void);
extern void test_service_0x29__tc023_detailed_nrcs_by_default(void);
extern void test_service_0x29__tc024_deferred_exchange(void);
extern void test_service_0x29__tc025_deferred_refusals_and_busy(void);
extern void test_service_0x29__tc026_deferred_dropped_on_disconnect(void);
extern void test_service_0x29__tc027_deferred_functional_refused(void);
extern void test_service_0x29__tc028_half_a_deferred_provider_refused(void);
extern void test_service_0x29__tc029_deauthenticate_ends_io_control(void);
extern void test_service_0x29__tc030_role_timeout_ends_io_control(void);
extern void test_service_0x29__tc031_disconnect_ends_io_control(void);
extern void test_service_0x29__tc032_refusal_counted_and_forgotten(void);
extern void test_service_0x29__tc033_0x27_level_that_still_allows_keeps_control(void);
extern void test_service_0x29__tc034_other_live_role_keeps_control(void);
extern void test_service_0x29__tc035_success_persists_cleared_counter(void);

/* -- Survivor tests (weekly Mull run, E2): the checks after a role ends ---- */

/* Another source's role (source 0) keeps control when the acting source's role ends. */
ZTEST(test_service_0x29, tc036_role_of_source_zero_keeps_control)
{
    static const uint8_t deauth[] = { 0x29U, 0x00U };
    setup();
    authenticate(SRC_CAN);
    authenticate(SRC_DOIP);
    extended(SRC_DOIP);
    take_io(SRC_DOIP);
    (void)send_src(SRC_DOIP, deauth, sizeof(deauth));
    zassert_true(eds_auth_is_authenticated(SRC_CAN), "CAN keeps its role");
    expect_kept();
}

/* The auth level set for the request in hand is put back after the role-end check,
 * and counts as an unlock when no role ended. */
ZTEST(test_service_0x29, tc037_auth_level_counts_and_is_restored)
{
    setup();
    extended(SRC_CAN);
    g_sec.active_level = 0x01U;          /* control is taken under the 0x27 level; no role is live */
    take_io(SRC_CAN);
    g_sec.active_level = 0U;
    g_sec.auth_level   = 0x01U;          /* the request in hand carries a role mapped to Level 1 */
    uds_server_end_disallowed_io_control(&g_srv, false);
    expect_kept();                       /* no role ended: that level allows it */
    uds_server_end_io_control_after_role_end(&g_srv);
    zassert_equal(g_sec.auth_level, 0x01U, "auth_level is put back");
    expect_handed_back();                /* a role ended and none is live: nothing allows it now */
    g_sec.auth_level = 0U;
}

/* The failure counting of the 0x29 path ends in the same lockout as a wrong key. */
ZTEST(test_service_0x29, tc038_count_failed_attempt_lockout)
{
    setup();
    g_sec.failed_attempts = 0U;
    g_sec.locked_out      = false;
    zassert_equal(uds_security_count_failed_attempt(&g_sec), UDS_STATUS_OK, "");
    zassert_equal(g_sec.failed_attempts, 1U, "");
    zassert_equal(uds_security_count_failed_attempt(&g_sec), UDS_STATUS_OK, "");
    zassert_equal(uds_security_count_failed_attempt(&g_sec), UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED, "");
    zassert_true(g_sec.locked_out, "");
    zassert_equal(g_sec.lockout_timer_ms, g_sec.lockout_duration_ms, "");
    zassert_equal(g_sec.failed_attempts, 0U, "the counter restarts after the lockout");
    g_sec.locked_out       = false;
    g_sec.lockout_timer_ms = 0U;
}


extern void test_service_0x29__tc036_role_of_source_zero_keeps_control(void);
extern void test_service_0x29__tc037_auth_level_counts_and_is_restored(void);
extern void test_service_0x29__tc038_count_failed_attempt_lockout(void);

void run_all_tests(void)
{
    RUN_TEST(test_service_0x29__tc001_configuration_apce);
    RUN_TEST(test_service_0x29__tc002_exchange_layout);
    RUN_TEST(test_service_0x29__tc003_locked_service_0x34_then_granted);
    RUN_TEST(test_service_0x29__tc004_role_level_and_did);
    RUN_TEST(test_service_0x29__tc005_deauthenticate);
    RUN_TEST(test_service_0x29__tc006_replayed_proof);
    RUN_TEST(test_service_0x29__tc007_proof_for_old_challenge);
    RUN_TEST(test_service_0x29__tc008_signed_data_includes_client_challenge);
    RUN_TEST(test_service_0x29__tc009_session_change_keeps_role);
    RUN_TEST(test_service_0x29__tc010_inactivity_timeout);
    RUN_TEST(test_service_0x29__tc011_ecu_reset_ends_states);
    RUN_TEST(test_service_0x29__tc012_disconnect_ends_that_source);
    RUN_TEST(test_service_0x29__tc013_state_per_source);
    RUN_TEST(test_service_0x29__tc014_length_and_subfunction);
    RUN_TEST(test_service_0x29__tc015_conditions_and_sequence);
    RUN_TEST(test_service_0x29__tc016_config_and_client_challenge);
    RUN_TEST(test_service_0x29__tc017_certificate_nrcs);
    RUN_TEST(test_service_0x29__tc018_proof_and_challenge_nrcs);
    RUN_TEST(test_service_0x29__tc019_lockout_shared_with_0x27);
    RUN_TEST(test_service_0x29__tc020_reauthentication_keeps_old_role);
    RUN_TEST(test_service_0x29__tc021_unlocked_elsewhere_keeps_0x33);
    RUN_TEST(test_service_0x29__tc022_suppress_and_configure_args);
    RUN_TEST(test_service_0x29__tc023_detailed_nrcs_by_default);
    RUN_TEST(test_service_0x29__tc024_deferred_exchange);
    RUN_TEST(test_service_0x29__tc025_deferred_refusals_and_busy);
    RUN_TEST(test_service_0x29__tc026_deferred_dropped_on_disconnect);
    RUN_TEST(test_service_0x29__tc027_deferred_functional_refused);
    RUN_TEST(test_service_0x29__tc028_half_a_deferred_provider_refused);
    RUN_TEST(test_service_0x29__tc029_deauthenticate_ends_io_control);
    RUN_TEST(test_service_0x29__tc030_role_timeout_ends_io_control);
    RUN_TEST(test_service_0x29__tc031_disconnect_ends_io_control);
    RUN_TEST(test_service_0x29__tc032_refusal_counted_and_forgotten);
    RUN_TEST(test_service_0x29__tc033_0x27_level_that_still_allows_keeps_control);
    RUN_TEST(test_service_0x29__tc034_other_live_role_keeps_control);
    RUN_TEST(test_service_0x29__tc035_success_persists_cleared_counter);
    RUN_TEST(test_service_0x29__tc036_role_of_source_zero_keeps_control);
    RUN_TEST(test_service_0x29__tc037_auth_level_counts_and_is_restored);
    RUN_TEST(test_service_0x29__tc038_count_failed_attempt_lockout);
}
