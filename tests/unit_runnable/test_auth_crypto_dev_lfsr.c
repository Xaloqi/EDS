// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_auth_crypto_dev_lfsr.c
 * MODULE UNDER TEST: core/eds_auth_crypto.c with the development option
 *                    EDS_AUTH_DEV_LFSR_CHALLENGE=1 (EDS#52, PR A1).
 *                    Compiled separately: see extra_flags_for_test() in
 *                    build_tests.sh.
 *
 * TEST CASES:
 *   TC-AUTHD-001  No RNG: the challenge is built from the 0x27 LFSR path,
 *                 returns OK, and the LFSR counter goes 0 -> 1.
 *   TC-AUTHD-002  RNG present and working: the RNG is used, counter unchanged.
 *   TC-AUTHD-003  RNG fails: LFSR path used, counter incremented.
 *   The production half (option + production build = #error) is the
 *   negative compile test in build_tests.sh.
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "eds_auth_crypto.h"
#include "uds_security_algo.h"
#include "uds_safety.h"

#if !EDS_AUTH_DEV_LFSR_CHALLENGE
#error "test_auth_crypto_dev_lfsr must be built with -DEDS_AUTH_DEV_LFSR_CHALLENGE=1"
#endif

ZTEST_SUITE(test_auth_crypto_dev_lfsr, NULL, NULL, NULL, NULL, NULL);

static uds_status_t rng_fill_0x3c(uint8_t *buf, uint8_t len)
{
    memset(buf, 0x3C, len);
    return UDS_STATUS_OK;
}

static uds_status_t rng_fails(uint8_t *buf, uint8_t len)
{
    (void)buf; (void)len;
    return UDS_STATUS_ERR_PLATFORM;
}

static void fresh(void)
{
    eds_auth_crypto_reset();
    uds_security_algo_reset();
    uds_security_algo_set_rng_cb(NULL);
    (void)uds_safety_init();
}

ZTEST(test_auth_crypto_dev_lfsr, tc001_no_rng_uses_lfsr_and_counts)
{
    uint8_t ch[16];

    fresh();
    zassert_equal(eds_auth_crypto_get_lfsr_challenge_count(), 0U, "");
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_OK,
                  "dev option: challenge built from the LFSR");
    zassert_equal(eds_auth_crypto_get_lfsr_challenge_count(), 1U, "");
}

ZTEST(test_auth_crypto_dev_lfsr, tc002_rng_preferred)
{
    uint8_t ch[8];

    fresh();
    uds_security_algo_set_rng_cb(rng_fill_0x3c);
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_OK, "");
    zassert_equal(ch[0], 0x3CU, "RNG bytes, not LFSR");
    zassert_equal(eds_auth_crypto_get_lfsr_challenge_count(), 0U, "");
    uds_security_algo_set_rng_cb(NULL);
}

ZTEST(test_auth_crypto_dev_lfsr, tc003_failing_rng_falls_back)
{
    uint8_t ch[8];

    fresh();
    uds_security_algo_set_rng_cb(rng_fails);
    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_OK, "");
    zassert_equal(eds_auth_crypto_get_lfsr_challenge_count(), 1U, "");
    uds_security_algo_set_rng_cb(NULL);
}

extern void test_auth_crypto_dev_lfsr__tc001_no_rng_uses_lfsr_and_counts(void);
extern void test_auth_crypto_dev_lfsr__tc002_rng_preferred(void);
extern void test_auth_crypto_dev_lfsr__tc003_failing_rng_falls_back(void);

void run_all_tests(void)
{
    RUN_TEST(test_auth_crypto_dev_lfsr__tc001_no_rng_uses_lfsr_and_counts);
    RUN_TEST(test_auth_crypto_dev_lfsr__tc002_rng_preferred);
    RUN_TEST(test_auth_crypto_dev_lfsr__tc003_failing_rng_falls_back);
}
