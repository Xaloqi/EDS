// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — host test
 * FILE: tests/auth_crypto_psa/test_auth_crypto_psa.c
 *
 * MODULE UNDER TEST: the SID 0x29 crypto provider (core/eds_auth_crypto.c)
 *   with the FreeRTOS reference binding (platform/freertos/
 *   freertos_auth_crypto.c -> platform/crypto/eds_auth_crypto_psa.c), linked
 *   against mbedTLS 3.6.0 built with platform/freertos/eds_mbedtls_config.h.
 *   The Zephyr binding runs the same verify (eds_auth_crypto_psa.c) under
 *   Zephyr's own mbedTLS configuration: tests/zephyr_auth_crypto/.
 *
 * CASES (EDS#52 A1):
 *   TC-AUTHC-001  NIST CAVP SigVer [P-256,SHA-256], all 15 vectors: digest =
 *                 SHA-256(Msg) with EDS's SHA-256, verify through the
 *                 provider; pass exactly the 3 "P" vectors and refuse the 12
 *                 "F" ones — wrong key (Q changed), modified digest (Message
 *                 changed), modified signature (R or S changed).
 *   TC-AUTHC-002  Malformed signatures on a valid vector: r = 0, s = 0,
 *                 r = n, s = n, all 0xFF, one bit flipped in s — all refused.
 *   TC-AUTHC-003  Malformed keys: compressed prefix 0x02, Y off the curve,
 *                 all-zero point, 64-byte key, 63-byte signature — refused.
 *   TC-AUTHC-004  Memory: after every verify above, mbedTLS holds 0 bytes
 *                 of its arena, and no single verify used more than one
 *                 block of at most 68 bytes (65 requested, rounded to the
 *                 allocator alignment; MBEDTLS_MEMORY_DEBUG counters).
 *   TC-AUTHC-005  No provider registered: a valid vector is refused with
 *                 UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT.
 *   TC-AUTHC-006  [A2] One-level chain check (core/eds_auth_cert.c): the
 *                 test tester certificate verifies with the test root key;
 *                 one signed by another root, and one with a TBS byte
 *                 changed after signing, are refused (EDS_CERT_REJ_SIGNATURE).
 *
 * Built and run by tests/auth_crypto_psa/run.sh.
 * =============================================================================
 */

#include <stdio.h>
#include <string.h>

#include "eds_auth_crypto.h"
#include "eds_auth_crypto_psa.h"
#include "freertos_auth_crypto.h"
#include "uds_safety.h"
#include "p256_sigver_vectors.h"
#include "eds_auth_cert.h"
#include "../auth_cert/test_cert_fixtures.h"

#include <mbedtls/memory_buffer_alloc.h>

/* ---- link stubs: this test links only the provider, not the whole stack.
 *      The provider's RNG/LFSR logic is tested against the real stack in
 *      tests/unit_runnable/test_auth_crypto.c. ---- */
uds_algo_rng_cb_t uds_security_algo_get_rng_cb(void) { return NULL; }
uds_status_t uds_security_algo_fill_random(uint8_t *b, uint8_t l)
{ (void)b; (void)l; return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE; }
void uds_safety_record_platform_violation(uds_status_t c) { (void)c; }

static int g_fail;
static int g_checks;

#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* P-256 group order n, big-endian. */
static const uint8_t k_n[32] = {
    0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xBC,0xE6,0xFA,0xAD,0xA7,0x17,0x9E,0x84,0xF3,0xB9,0xCA,0xC2,0xFC,0x63,0x25,0x51 };

/* Verify, and check the arena afterwards (TC-AUTHC-004). */
static uds_status_t verify_counted(const uint8_t *pub, size_t pub_len,
                                   const uint8_t *digest,
                                   const uint8_t *sig, size_t sig_len)
{
    size_t cur, blocks, peak, peak_blocks;
    uds_status_t st;

    mbedtls_memory_buffer_alloc_max_reset();
    st = eds_auth_crypto_verify_p256(pub, pub_len, digest, sig, sig_len);
    mbedtls_memory_buffer_alloc_cur_get(&cur, &blocks);
    mbedtls_memory_buffer_alloc_max_get(&peak, &peak_blocks);
    CHECK(cur == 0U && blocks == 0U, "arena not released: %zu bytes in %zu blocks", cur, blocks);
    CHECK(peak <= 68U && peak_blocks <= 1U,
          "verify used %zu bytes in %zu blocks (expected <= 68 in <= 1)", peak, peak_blocks);
    return st;
}

static const uint8_t *first_valid(size_t *idx)
{
    for (size_t i = 0; i < P256_SIGVER_COUNT; i++) {
        if (k_p256_sigver[i].valid) { *idx = i; return k_p256_sigver[i].pub; }
    }
    return NULL;
}

int main(void)
{
    uint8_t digest[EDS_AUTH_SHA256_LEN];
    uint8_t sig[EDS_AUTH_P256_SIG_LEN];
    uint8_t pub[EDS_AUTH_P256_PUBKEY_LEN];
    size_t vi = 0;
    unsigned passed = 0, refused = 0;

    CHECK(eds_auth_crypto_freertos_init() == UDS_STATUS_OK, "binding init failed");

    /* TC-AUTHC-001 */
    for (size_t i = 0; i < P256_SIGVER_COUNT; i++) {
        const p256_sigver_t *v = &k_p256_sigver[i];
        CHECK(eds_auth_crypto_sha256(v->msg, sizeof(v->msg), digest) == UDS_STATUS_OK, "sha");
        uds_status_t st = verify_counted(v->pub, sizeof(v->pub), digest, v->sig, sizeof(v->sig));
        if (v->valid) {
            CHECK(st == UDS_STATUS_OK, "vector %zu (%s): expected pass, got 0x%02X", i, v->result, (unsigned)st);
            passed += (st == UDS_STATUS_OK);
        } else {
            CHECK(st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID,
                  "vector %zu (%s): expected refusal 0x6A, got 0x%02X", i, v->result, (unsigned)st);
            refused += (st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID);
        }
    }
    printf("TC-AUTHC-001 CAVP [P-256,SHA-256]: %u valid accepted, %u invalid refused (of %zu)\n",
           passed, refused, (size_t)P256_SIGVER_COUNT);

    /* TC-AUTHC-002: malformed signatures on a valid vector. */
    (void)first_valid(&vi);
    const p256_sigver_t *ok = &k_p256_sigver[vi];
    (void)eds_auth_crypto_sha256(ok->msg, sizeof(ok->msg), digest);
    CHECK(verify_counted(ok->pub, 65, digest, ok->sig, 64) == UDS_STATUS_OK, "baseline vector must pass");
    struct { const char *name; int which; int kind; } mods[] = {
        { "r = 0", 0, 0 }, { "s = 0", 1, 0 }, { "r = n", 0, 1 }, { "s = n", 1, 1 },
        { "r,s = 0xFF..", 2, 2 }, { "s bit flip", 1, 3 },
    };
    for (size_t m = 0; m < sizeof(mods) / sizeof(mods[0]); m++) {
        memcpy(sig, ok->sig, 64);
        uint8_t *part = &sig[mods[m].which == 1 ? 32 : 0];
        switch (mods[m].kind) {
        case 0: memset(part, 0, 32); break;
        case 1: memcpy(part, k_n, 32); break;
        case 2: memset(sig, 0xFF, 64); break;
        default: part[31] ^= 0x01U; break;
        }
        uds_status_t st = verify_counted(ok->pub, 65, digest, sig, 64);
        CHECK(st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "signature %s: got 0x%02X", mods[m].name, (unsigned)st);
    }

    /* TC-AUTHC-003: malformed keys and lengths. */
    memcpy(pub, ok->pub, 65); pub[0] = 0x02U;
    CHECK(verify_counted(pub, 65, digest, ok->sig, 64) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "prefix 0x02");
    memcpy(pub, ok->pub, 65); pub[64] ^= 0x01U;
    CHECK(verify_counted(pub, 65, digest, ok->sig, 64) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "Y off curve");
    memset(pub, 0, 65); pub[0] = 0x04U;
    CHECK(verify_counted(pub, 65, digest, ok->sig, 64) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "zero point");
    CHECK(verify_counted(&ok->pub[1], 64, digest, ok->sig, 64) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "64-byte key");
    CHECK(verify_counted(ok->pub, 65, digest, ok->sig, 63) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "63-byte sig");

    /* TC-AUTHC-006: one-level chain check with the test PKI. */
    {
        static uint8_t tampered[sizeof(k_valid_tester_ok)];
        eds_cert_t c;
        const uint8_t *cn;

        CHECK(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), k_test_role_oid,
                             sizeof(k_test_role_oid), &c) == UDS_STATUS_OK, "parse tester_ok");
        CHECK(eds_cert_verify(&c, k_test_root_pub) == UDS_STATUS_OK, "tester_ok must verify with the root");
        CHECK(eds_cert_parse(k_valid_tester_other_root, sizeof(k_valid_tester_other_root),
                             k_test_role_oid, sizeof(k_test_role_oid), &c) == UDS_STATUS_OK, "parse");
        CHECK(eds_cert_verify(&c, k_test_root_pub) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID &&
              c.reject == EDS_CERT_REJ_SIGNATURE, "another root's certificate must be refused");
        memcpy(tampered, k_valid_tester_ok, sizeof(tampered));
        CHECK(eds_cert_parse(tampered, sizeof(tampered), k_test_role_oid, sizeof(k_test_role_oid),
                             &c) == UDS_STATUS_OK, "parse");
        cn = c.subject;   /* change one character of the subject name */
        tampered[(size_t)(cn - tampered) + c.subject_len - 1U] ^= 0x01U;
        CHECK(eds_cert_parse(tampered, sizeof(tampered), k_test_role_oid, sizeof(k_test_role_oid),
                             &c) == UDS_STATUS_OK, "tampered still parses");
        CHECK(eds_cert_verify(&c, k_test_root_pub) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID,
              "a changed subject must fail the chain check");
        printf("TC-AUTHC-006 chain: tester_ok verified; other root and changed subject refused\n");
    }

    /* TC-AUTHC-005 */
    eds_auth_crypto_reset();
    CHECK(eds_auth_crypto_verify_p256(ok->pub, 65, digest, ok->sig, 64) == UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT,
          "no provider must refuse");

    printf("%d checks, %d failed\n", g_checks, g_fail);
    printf(g_fail == 0 ? "PASS\n" : "FAIL\n");
    return g_fail == 0 ? 0 : 1;
}
