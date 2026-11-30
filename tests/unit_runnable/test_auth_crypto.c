// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_auth_crypto.c
 * MODULE UNDER TEST: core/eds_auth_crypto.c — the SID 0x29 crypto provider
 *                    dispatch (EDS#52, PR A1), linked into the full stack.
 *
 * PURPOSE:
 *   The provider logic with a scripted ECDSA provider (the real ECDSA is
 *   tested against the NIST CAVP vectors in tests/auth_crypto_psa/):
 *   registration, length/encoding checks, result normalisation, SHA-256
 *   default, and the fail-closed challenge. Default (development)
 *   configuration — the configuration in which 0x27 WOULD fall back to its
 *   LFSR, which is exactly why the challenge refusal is tested here.
 *
 * TEST CASES:
 *   TC-AUTH-001  Nothing registered: verify -> ERR_AUTH_PROVIDER_ABSENT,
 *                provider never called.
 *   TC-AUTH-002  register(ops without verify) -> ERR_INVALID_PARAM and the
 *                earlier registration is kept; register(NULL) unregisters.
 *   TC-AUTH-003  Lengths and encoding checked before the provider: 64/66-byte
 *                key, prefix 0x02, 63/65-byte signature, NULL arguments.
 *   TC-AUTH-004  Normalisation: provider OK -> OK; SIGNATURE_INVALID ->
 *                SIGNATURE_INVALID; any other value (incl. a stray positive
 *                status) -> ERR_PLATFORM, never OK.
 *   TC-AUTH-005  SHA-256: no provider sha256 -> EDS's own ("abc" vector);
 *                provider sha256 is used when given; NULL handling.
 *   TC-AUTH-006  Challenge, no RNG registered (dev build): refused with
 *                ERR_SEC_SEED_UNAVAILABLE, buffer zeroed, one platform
 *                violation recorded — while 0x27 in the same build still
 *                falls back to its LFSR (uds_security_algo_fill_random OK).
 *   TC-AUTH-007  Challenge, RNG callback fails: refused, buffer zeroed.
 *   TC-AUTH-008  Challenge, 0x27 RNG callback works: its bytes are returned.
 *   TC-AUTH-009  Challenge, provider rng overrides the 0x27 callback.
 *   TC-AUTH-010  LFSR counter stays 0 without the development option.
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stdbool.h>

#include "eds_auth_crypto.h"
#include "uds_security_algo.h"
#include "uds_safety.h"
#include "uds_types.h"

ZTEST_SUITE(test_auth_crypto, NULL, NULL, NULL, NULL, NULL);

static int          s_calls;
static uds_status_t s_result;

static uds_status_t fake_verify(const uint8_t *pub, const uint8_t *digest,
                                const uint8_t *sig)
{
    (void)pub; (void)digest; (void)sig;
    s_calls++;
    return s_result;
}

static void fake_sha256(const uint8_t *data, size_t len, uint8_t *digest)
{
    (void)data; (void)len;
    memset(digest, 0xA5, EDS_AUTH_SHA256_LEN);
}

static uds_status_t rng_fill_0x3c(uint8_t *buf, uint8_t len)
{
    memset(buf, 0x3C, len);
    return UDS_STATUS_OK;
}

static uds_status_t rng_fill_0x77(uint8_t *buf, uint8_t len)
{
    memset(buf, 0x77, len);
    return UDS_STATUS_OK;
}

static uds_status_t rng_fails(uint8_t *buf, uint8_t len)
{
    memset(buf, 0xEE, len);   /* partial garbage the caller must not see */
    return UDS_STATUS_ERR_PLATFORM;
}

static const eds_auth_crypto_ops_t k_ops        = { fake_verify, NULL, NULL };
static const eds_auth_crypto_ops_t k_ops_sha    = { fake_verify, fake_sha256, NULL };
static const eds_auth_crypto_ops_t k_ops_rng    = { fake_verify, NULL, rng_fill_0x77 };
static const eds_auth_crypto_ops_t k_ops_no_ver = { NULL, NULL, NULL };

static uint8_t s_pub[EDS_AUTH_P256_PUBKEY_LEN];
static uint8_t s_sig[EDS_AUTH_P256_SIG_LEN];
static uint8_t s_dig[EDS_AUTH_SHA256_LEN];

static void fresh(void)
{
    eds_auth_crypto_reset();
    uds_security_algo_reset();
    uds_security_algo_set_rng_cb(NULL);
    (void)uds_safety_init();
    (void)uds_safety_reset_counters();
    s_calls = 0;
    s_result = UDS_STATUS_OK;
    memset(s_pub, 0x11, sizeof(s_pub));
    s_pub[0] = EDS_AUTH_SEC1_UNCOMPRESSED;
    memset(s_sig, 0x22, sizeof(s_sig));
    memset(s_dig, 0x33, sizeof(s_dig));
}

static bool all_zero(const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0U; i < n; i++) {
        if (b[i] != 0U) {
            return false;
        }
    }
    return true;
}

ZTEST(test_auth_crypto, tc001_no_provider_refuses)
{
    fresh();
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT, "no provider must refuse");
    zassert_is_null(eds_auth_crypto_get_ops(), "");
}

ZTEST(test_auth_crypto, tc002_registration)
{
    fresh();
    zassert_equal(eds_auth_crypto_register(&k_ops), UDS_STATUS_OK, "");
    zassert_equal(eds_auth_crypto_register(&k_ops_no_ver), UDS_STATUS_ERR_INVALID_PARAM,
                  "ops without ecdsa_p256_verify must be rejected");
    zassert_true(eds_auth_crypto_get_ops() == &k_ops, "rejected ops must not replace the registered ones");
    zassert_equal(eds_auth_crypto_register(NULL), UDS_STATUS_OK, "");
    zassert_is_null(eds_auth_crypto_get_ops(), "NULL unregisters");
}

ZTEST(test_auth_crypto, tc003_lengths_checked_before_provider)
{
    fresh();
    (void)eds_auth_crypto_register(&k_ops);
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 64U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "64-byte key");
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 66U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "66-byte key");
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 63U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "63-byte signature");
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 65U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "65-byte signature");
    s_pub[0] = 0x02U;
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "compressed prefix");
    zassert_equal(eds_auth_crypto_verify_p256(NULL, 65U, s_dig, s_sig, 64U), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, NULL, s_sig, 64U), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, NULL, 64U), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(s_calls, 0, "the provider must not be called for malformed input");
}

ZTEST(test_auth_crypto, tc004_normalisation)
{
    fresh();
    (void)eds_auth_crypto_register(&k_ops);
    s_result = UDS_STATUS_OK;
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U), UDS_STATUS_OK, "");
    s_result = UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "");
    s_result = UDS_STATUS_ERR_OS_RESOURCE;
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_PLATFORM, "provider failure must not pass");
    s_result = UDS_STATUS_ERR_GENERIC;
    zassert_equal(eds_auth_crypto_verify_p256(s_pub, 65U, s_dig, s_sig, 64U),
                  UDS_STATUS_ERR_PLATFORM, "an unexpected status (0x01) must not pass");
    zassert_equal(s_calls, 4, "");
}

ZTEST(test_auth_crypto, tc005_sha256)
{
    static const uint8_t abc_digest[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad };
    uint8_t d[32];

    fresh();
    zassert_equal(eds_auth_crypto_sha256((const uint8_t *)"abc", 3U, d), UDS_STATUS_OK, "");
    zassert_mem_equal(d, abc_digest, 32U, "no provider: EDS's own SHA-256");
    (void)eds_auth_crypto_register(&k_ops);
    (void)eds_auth_crypto_sha256((const uint8_t *)"abc", 3U, d);
    zassert_mem_equal(d, abc_digest, 32U, "provider without sha256: EDS's own");
    (void)eds_auth_crypto_register(&k_ops_sha);
    (void)eds_auth_crypto_sha256((const uint8_t *)"abc", 3U, d);
    zassert_equal(d[0], 0xA5U, "provider sha256 is used when given");
    zassert_equal(eds_auth_crypto_sha256(NULL, 1U, d), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_auth_crypto_sha256(NULL, 0U, NULL), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_auth_crypto_sha256(NULL, 0U, d), UDS_STATUS_OK, "empty message");
}

ZTEST(test_auth_crypto, tc006_no_rng_refuses_even_in_dev_build)
{
    uint8_t ch[16];
    uint8_t lfsr[16];
    const uds_safety_ctx_t *ctx;

    fresh();
    ctx = uds_safety_get_ctx();
    zassert_not_null(ctx, "");

    /* Same build: 0x27's path still falls back to the LFSR (dev build). */
    zassert_equal(uds_security_algo_fill_random(lfsr, sizeof(lfsr)), UDS_STATUS_OK,
                  "precondition: this is a development build where 0x27 uses the LFSR");
    (void)uds_safety_reset_counters();

    memset(ch, 0xCC, sizeof(ch));
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE,
                  "0x29 challenge must refuse without an RNG, unlike 0x27");
    zassert_true(all_zero(ch, sizeof(ch)), "buffer must be zeroed on refusal");
    zassert_equal(ctx->platform_violations, 1U, "");
    zassert_equal(ctx->last_violation_code, UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE, "");
}

ZTEST(test_auth_crypto, tc007_failing_rng_refuses)
{
    uint8_t ch[16];

    fresh();
    uds_security_algo_set_rng_cb(rng_fails);
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE, "");
    zassert_true(all_zero(ch, sizeof(ch)), "no partial RNG output may reach the caller");
    uds_security_algo_set_rng_cb(NULL);
}

ZTEST(test_auth_crypto, tc008_rng_bytes_used)
{
    uint8_t ch[32];
    size_t i;

    fresh();
    uds_security_algo_set_rng_cb(rng_fill_0x3c);
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_OK, "");
    for (i = 0U; i < sizeof(ch); i++) {
        zassert_equal(ch[i], 0x3CU, "0x27 TRNG bytes expected");
    }
    zassert_equal(eds_auth_crypto_challenge(ch, 0U), UDS_STATUS_ERR_INVALID_PARAM, "");
    zassert_equal(eds_auth_crypto_challenge(NULL, 4U), UDS_STATUS_ERR_NULL_PTR, "");
    uds_security_algo_set_rng_cb(NULL);
}

ZTEST(test_auth_crypto, tc009_provider_rng_overrides)
{
    uint8_t ch[8];

    fresh();
    uds_security_algo_set_rng_cb(rng_fill_0x3c);
    (void)eds_auth_crypto_register(&k_ops_rng);
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_OK, "");
    zassert_equal(ch[0], 0x77U, "provider rng must win over the 0x27 callback");
    uds_security_algo_set_rng_cb(NULL);
}

ZTEST(test_auth_crypto, tc010_lfsr_counter_zero_without_option)
{
    uint8_t ch[8];

    fresh();
    (void)eds_auth_crypto_challenge(ch, sizeof(ch));
    zassert_equal(eds_auth_crypto_get_lfsr_challenge_count(), 0U, "");
    zassert_equal(EDS_AUTH_DEV_LFSR_CHALLENGE, 0, "this module runs without the dev option");
}

/* run_all_tests shim */
extern void test_auth_crypto__tc001_no_provider_refuses(void);
extern void test_auth_crypto__tc002_registration(void);
extern void test_auth_crypto__tc003_lengths_checked_before_provider(void);
extern void test_auth_crypto__tc004_normalisation(void);
extern void test_auth_crypto__tc005_sha256(void);
extern void test_auth_crypto__tc006_no_rng_refuses_even_in_dev_build(void);
extern void test_auth_crypto__tc007_failing_rng_refuses(void);
extern void test_auth_crypto__tc008_rng_bytes_used(void);
extern void test_auth_crypto__tc009_provider_rng_overrides(void);
extern void test_auth_crypto__tc010_lfsr_counter_zero_without_option(void);

void run_all_tests(void)
{
    RUN_TEST(test_auth_crypto__tc001_no_provider_refuses);
    RUN_TEST(test_auth_crypto__tc002_registration);
    RUN_TEST(test_auth_crypto__tc003_lengths_checked_before_provider);
    RUN_TEST(test_auth_crypto__tc004_normalisation);
    RUN_TEST(test_auth_crypto__tc005_sha256);
    RUN_TEST(test_auth_crypto__tc006_no_rng_refuses_even_in_dev_build);
    RUN_TEST(test_auth_crypto__tc007_failing_rng_refuses);
    RUN_TEST(test_auth_crypto__tc008_rng_bytes_used);
    RUN_TEST(test_auth_crypto__tc009_provider_rng_overrides);
    RUN_TEST(test_auth_crypto__tc010_lfsr_counter_zero_without_option);
}
