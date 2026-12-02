// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_auth_cert.c
 * MODULE UNDER TEST: core/eds_auth_cert.c — the bounded X.509 DER parser for
 *                    the SID 0x29 profile (EDS#52, PR A2).
 *
 * Fixtures: tests/auth_cert/test_cert_fixtures.h, generated with openssl by
 * tests/auth_cert/gen_cert_fixtures.py (test-only PKI). The signature check
 * itself needs real ECDSA and runs in tests/auth_crypto_psa/ and
 * tests/zephyr_auth_crypto/.
 *
 * TEST CASES:
 *   TC-CERT-001  tester_ok: accepted; serial, issuer/subject spans, both
 *                dates, the 65-byte key and the role "calibration" are where
 *                the certificate has them.
 *   TC-CERT-002  Every other valid fixture is accepted (no role, no
 *                extensions, GeneralizedTime, a non-critical extension outside
 *                the profile, a 32-byte role, an expired certificate — dates
 *                are not checked — and one signed by another root, which
 *                parses and fails only the chain check).
 *   TC-CERT-003  The malformed corpus (46 certificates): each is refused
 *                with the reason its EXPECTED line names.
 *   TC-CERT-004  Every truncation of tester_ok (lengths 0 .. n-1) is refused.
 *   TC-CERT-005  The role OID is the caller's: with another OID the role
 *                extension is an ordinary non-critical one (accepted, no role).
 *   TC-CERT-006  Argument checks: NULLs, role OID length 0 and 33.
 *   TC-CERT-007  eds_cert_verify() refuses a certificate the parser refused,
 *                and with no provider registered.
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "eds_auth_cert.h"
#include "eds_auth_crypto.h"
#include "../auth_cert/test_cert_fixtures.h"

ZTEST_SUITE(test_auth_cert, NULL, NULL, NULL, NULL, NULL);

static eds_cert_t s_cert;

static uds_status_t parse(const uint8_t *der, size_t len)
{
    return eds_cert_parse(der, len, k_test_role_oid, sizeof(k_test_role_oid), &s_cert);
}

static bool within(const uint8_t *p, size_t n, const uint8_t *buf, size_t len)
{
    return (p >= buf) && (n <= len) && ((size_t)(p - buf) <= (len - n));
}

static const char *reject_name(eds_cert_reject_t r)
{
    static const char *const names[] = {
        "OK", "TOO_LARGE", "DER", "TRAILING", "VERSION", "SERIAL", "SIG_ALG", "NAME",
        "TIME", "KEY_ALG", "CURVE", "KEY_FORMAT", "UNIQUE_ID", "EXTENSION",
        "EXT_DUPLICATE", "EXT_CRITICAL", "KEY_USAGE", "CA", "ROLE", "SIG_FORMAT",
        "SIGNATURE" };
    return ((size_t)r < (sizeof(names) / sizeof(names[0]))) ? names[r] : "?";
}

ZTEST(test_auth_cert, tc001_tester_ok_fields)
{
    static const uint8_t serial[] = { 0x10U, 0x20U, 0x30U, 0x40U };
    const uint8_t *d = k_valid_tester_ok;
    size_t n = sizeof(k_valid_tester_ok);

    zassert_equal(parse(d, n), UDS_STATUS_OK, "tester_ok must parse");
    zassert_equal(s_cert.reject, EDS_CERT_OK, "");
    zassert_true(within(s_cert.tbs, s_cert.tbs_len, d, n), "tbs inside the buffer");
    zassert_equal(s_cert.tbs[0], 0x30U, "");
    zassert_equal(s_cert.serial_len, 4U, "");
    zassert_mem_equal(s_cert.serial, serial, 4U, "");
    zassert_true(within(s_cert.issuer, s_cert.issuer_len, d, n), "");
    zassert_true(within(s_cert.subject, s_cert.subject_len, d, n), "");
    zassert_equal(s_cert.issuer[0], 0x30U, "issuer is the whole Name TLV");
    zassert_equal(s_cert.not_before.year, 2026U, "");
    zassert_equal(s_cert.not_before.month, 12U, "");
    zassert_equal(s_cert.not_before.day, 1U, "");
    zassert_equal(s_cert.not_after.year, 2036U, "");
    zassert_true(within(s_cert.pubkey, 65U, d, n), "");
    zassert_equal(s_cert.pubkey[0], 0x04U, "");
    zassert_true(s_cert.has_role, "");
    zassert_equal(s_cert.role_len, 11U, "");
    zassert_mem_equal(s_cert.role, "calibration", 11U, "");
}

ZTEST(test_auth_cert, tc002_other_valid_fixtures)
{
    zassert_equal(parse(k_valid_tester_no_role, sizeof(k_valid_tester_no_role)), UDS_STATUS_OK, "");
    zassert_false(s_cert.has_role, "no role extension, no role");
    zassert_equal(parse(k_valid_tester_no_extensions, sizeof(k_valid_tester_no_extensions)),
                  UDS_STATUS_OK, "");
    zassert_equal(parse(k_valid_tester_gentime, sizeof(k_valid_tester_gentime)), UDS_STATUS_OK, "");
    zassert_equal(s_cert.not_after.year, 2060U, "GeneralizedTime year");
    zassert_equal(parse(k_valid_tester_noncritical_other_ext,
                        sizeof(k_valid_tester_noncritical_other_ext)), UDS_STATUS_OK, "");
    zassert_true(s_cert.has_role, "");
    zassert_equal(parse(k_valid_tester_role_max_len, sizeof(k_valid_tester_role_max_len)),
                  UDS_STATUS_OK, "");
    zassert_equal(s_cert.role_len, (size_t)EDS_CERT_ROLE_MAX_LEN, "");
    zassert_equal(parse(k_valid_tester_expired, sizeof(k_valid_tester_expired)), UDS_STATUS_OK,
                  "dates are parsed, not checked");
    zassert_equal(s_cert.not_after.year, 2001U, "");
    zassert_equal(parse(k_valid_tester_other_root, sizeof(k_valid_tester_other_root)),
                  UDS_STATUS_OK, "parses; only the chain check refuses it");
}

ZTEST(test_auth_cert, tc003_malformed_corpus)
{
    size_t i;
    int wrong = 0;

    for (i = 0U; i < TEST_MALFORMED_COUNT; i++) {
        const test_cert_case_t *c = &k_malformed[i];
        uds_status_t st = parse(c->der, c->len);
        const char *got = reject_name(s_cert.reject);
        if ((st != UDS_STATUS_ERR_AUTH_CERT_INVALID) || (strcmp(got, c->expect) != 0)) {
            printf("    malformed/%s: expected refusal %s, got status 0x%02X reject %s\n",
                   c->name, c->expect, (unsigned)st, got);
            wrong++;
        }
    }
    zassert_equal(wrong, 0, "every malformed certificate refused for its own reason");
}

ZTEST(test_auth_cert, tc004_every_truncation_refused)
{
    size_t n;
    int accepted = 0;

    for (n = 0U; n < sizeof(k_valid_tester_ok); n++) {
        if (parse(k_valid_tester_ok, n) == UDS_STATUS_OK) {
            accepted++;
        }
    }
    zassert_equal(accepted, 0, "no prefix of a certificate is a certificate");
}

ZTEST(test_auth_cert, tc005_role_oid_is_the_callers)
{
    static const uint8_t other_oid[] = { 0x2AU, 0x03U, 0x04U };

    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), other_oid,
                                 sizeof(other_oid), &s_cert), UDS_STATUS_OK, "");
    zassert_false(s_cert.has_role, "a different role OID finds no role");
}

ZTEST(test_auth_cert, tc006_argument_checks)
{
    uint8_t long_oid[EDS_CERT_OID_MAX_LEN + 1U];

    memset(long_oid, 0x01, sizeof(long_oid));
    zassert_equal(eds_cert_parse(NULL, 10U, k_test_role_oid, sizeof(k_test_role_oid), &s_cert),
                  UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), NULL, 3U, &s_cert),
                  UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), k_test_role_oid,
                                 sizeof(k_test_role_oid), NULL), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), k_test_role_oid, 0U,
                                 &s_cert), UDS_STATUS_ERR_INVALID_PARAM, "");
    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), long_oid,
                                 sizeof(long_oid), &s_cert), UDS_STATUS_ERR_INVALID_PARAM, "");
}

ZTEST(test_auth_cert, tc007_verify_preconditions)
{
    eds_auth_crypto_reset();
    (void)parse(k_bad_truncated_by_1, sizeof(k_bad_truncated_by_1));
    zassert_equal(eds_cert_verify(&s_cert, k_test_root_pub), UDS_STATUS_ERR_AUTH_CERT_INVALID,
                  "a refused certificate cannot be verified");
    zassert_equal(parse(k_valid_tester_ok, sizeof(k_valid_tester_ok)), UDS_STATUS_OK, "");
    zassert_equal(eds_cert_verify(&s_cert, k_test_root_pub), UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT,
                  "no provider, no verification");
    zassert_equal(eds_cert_verify(NULL, k_test_root_pub), UDS_STATUS_ERR_NULL_PTR, "");
    zassert_equal(eds_cert_verify(&s_cert, NULL), UDS_STATUS_ERR_NULL_PTR, "");
}

extern void test_auth_cert__tc001_tester_ok_fields(void);
extern void test_auth_cert__tc002_other_valid_fixtures(void);
extern void test_auth_cert__tc003_malformed_corpus(void);
extern void test_auth_cert__tc004_every_truncation_refused(void);
extern void test_auth_cert__tc005_role_oid_is_the_callers(void);
extern void test_auth_cert__tc006_argument_checks(void);
extern void test_auth_cert__tc007_verify_preconditions(void);

void run_all_tests(void)
{
    RUN_TEST(test_auth_cert__tc001_tester_ok_fields);
    RUN_TEST(test_auth_cert__tc002_other_valid_fixtures);
    RUN_TEST(test_auth_cert__tc003_malformed_corpus);
    RUN_TEST(test_auth_cert__tc004_every_truncation_refused);
    RUN_TEST(test_auth_cert__tc005_role_oid_is_the_callers);
    RUN_TEST(test_auth_cert__tc006_argument_checks);
    RUN_TEST(test_auth_cert__tc007_verify_preconditions);
}
