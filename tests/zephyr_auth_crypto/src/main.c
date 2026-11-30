// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Zephyr test
 * FILE: tests/zephyr_auth_crypto/src/main.c
 *
 * [EDS#52 A1] The Zephyr binding of the SID 0x29 crypto provider
 * (platform/zephyr/zephyr_auth_crypto.c) on native_sim, built with
 * CONFIG_EDS_AUTH_CRYPTO_PSA=y — Zephyr v3.7.0's mbedTLS 3.6.0 module, its
 * own configuration, the p256-m driver, the static arena
 * (CONFIG_MBEDTLS_HEAP_SIZE).
 *
 *   test_init_registers_provider     eds_auth_crypto_zephyr_init() succeeds with
 *                                    no RNG registered (verify needs none)
 *   test_cavp_p256_sha256            NIST CAVP SigVer [P-256,SHA-256]: the 3
 *                                    "P" vectors pass, the 12 "F" fail
 *   test_arena_released              after every verify the arena holds 0
 *                                    bytes; one verify uses <= 1 block, <= 68 B
 *   test_challenge_refused_without_rng  no RNG callback: refused
 *   test_cert_chain                  [A2] the test tester certificate verifies
 *                                    with the root key the build generated
 *                                    from the PEM (cmake/eds_auth_root_key.cmake);
 *                                    another root's is refused
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "eds_auth_crypto.h"
#include "zephyr_auth_crypto.h"
#include "uds_safety.h"
#include "p256_sigver_vectors.h"
#include "eds_auth_cert.h"
#include "../../auth_cert/test_cert_fixtures.h"
#include "eds_auth_root_key.h"   /* generated at build time from the test root PEM */

#include <mbedtls/memory_buffer_alloc.h>

/* Link stubs: this test links only the provider, not the whole stack. */
uds_algo_rng_cb_t uds_security_algo_get_rng_cb(void) { return NULL; }
uds_status_t uds_security_algo_fill_random(uint8_t *b, uint8_t l)
{ (void)b; (void)l; return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE; }
void uds_safety_record_platform_violation(uds_status_t c) { (void)c; }

static uds_status_t verify_vector(const p256_sigver_t *v, size_t *peak, size_t *peak_blocks,
                                  size_t *held)
{
    uint8_t digest[EDS_AUTH_SHA256_LEN];
    size_t blocks;
    uds_status_t st;

    zassert_equal(eds_auth_crypto_sha256(v->msg, sizeof(v->msg), digest), UDS_STATUS_OK);
    mbedtls_memory_buffer_alloc_max_reset();
    st = eds_auth_crypto_verify_p256(v->pub, sizeof(v->pub), digest, v->sig, sizeof(v->sig));
    mbedtls_memory_buffer_alloc_max_get(peak, peak_blocks);
    mbedtls_memory_buffer_alloc_cur_get(held, &blocks);
    return st;
}

ZTEST(eds_auth_crypto_zephyr, test_init_registers_provider)
{
    zassert_equal(eds_auth_crypto_zephyr_init(), UDS_STATUS_OK, "PSA init failed");
}

ZTEST(eds_auth_crypto_zephyr, test_cavp_p256_sha256)
{
    size_t pk, pb, held;
    unsigned ok = 0U, refused = 0U;

    zassert_equal(eds_auth_crypto_zephyr_init(), UDS_STATUS_OK);
    for (size_t i = 0; i < P256_SIGVER_COUNT; i++) {
        uds_status_t st = verify_vector(&k_p256_sigver[i], &pk, &pb, &held);
        if (k_p256_sigver[i].valid) {
            zassert_equal(st, UDS_STATUS_OK, "vector %u (%s)", (unsigned)i, k_p256_sigver[i].result);
            ok++;
        } else {
            zassert_equal(st, UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID, "vector %u (%s)",
                          (unsigned)i, k_p256_sigver[i].result);
            refused++;
        }
    }
    printk("CAVP [P-256,SHA-256] on Zephyr PSA: %u accepted, %u refused\n", ok, refused);
    zassert_equal(ok, 3U);
    zassert_equal(refused, 12U);
}

ZTEST(eds_auth_crypto_zephyr, test_arena_released)
{
    size_t pk, pb, held, worst = 0U;

    zassert_equal(eds_auth_crypto_zephyr_init(), UDS_STATUS_OK);
    for (size_t i = 0; i < P256_SIGVER_COUNT; i++) {
        (void)verify_vector(&k_p256_sigver[i], &pk, &pb, &held);
        zassert_equal(held, 0U, "vector %u left %u bytes in the arena", (unsigned)i, (unsigned)held);
        zassert_true(pk <= 68U && pb <= 1U, "vector %u used %u bytes in %u blocks",
                     (unsigned)i, (unsigned)pk, (unsigned)pb);
        worst = (pk > worst) ? pk : worst;
    }
    printk("mbedTLS arena: peak %u bytes per verify, 0 held afterwards\n", (unsigned)worst);
}

ZTEST(eds_auth_crypto_zephyr, test_challenge_refused_without_rng)
{
    uint8_t ch[16];

    zassert_equal(eds_auth_crypto_challenge(ch, sizeof(ch)), UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE);
}

ZTEST(eds_auth_crypto_zephyr, test_cert_chain)
{
    eds_cert_t c;

    zassert_equal(eds_auth_crypto_zephyr_init(), UDS_STATUS_OK);
    zassert_mem_equal(k_eds_auth_root_pubkey, k_test_root_pub, 65U,
                      "the build-time header must carry the PEM's key");
    zassert_equal(eds_cert_parse(k_valid_tester_ok, sizeof(k_valid_tester_ok), k_test_role_oid,
                                 sizeof(k_test_role_oid), &c), UDS_STATUS_OK);
    zassert_equal(eds_cert_verify(&c, k_eds_auth_root_pubkey), UDS_STATUS_OK);
    zassert_equal(eds_cert_parse(k_valid_tester_other_root, sizeof(k_valid_tester_other_root),
                                 k_test_role_oid, sizeof(k_test_role_oid), &c), UDS_STATUS_OK);
    zassert_equal(eds_cert_verify(&c, k_eds_auth_root_pubkey), UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID);
}

ZTEST_SUITE(eds_auth_crypto_zephyr, NULL, NULL, NULL, NULL, NULL);
