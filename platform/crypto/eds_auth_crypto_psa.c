// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/crypto/eds_auth_crypto_psa.c
 *
 * PURPOSE: PSA Crypto ECDSA-P256 verify for the SID 0x29 provider (EDS#52 A1).
 *
 * MEMORY (measured on the host with mbedTLS 3.6.0's own allocator counters,
 * tests/auth_crypto_psa/, and asserted there on every run):
 *   mbedTLS 3.6.0 has no static key slots (MBEDTLS_PSA_STATIC_KEY_SLOTS
 *   arrives in 3.6.3): psa_import_key() always takes the key buffer from
 *   mbedtls_calloc(). With the configuration in eds_auth_crypto_psa.h that
 *   is the only allocation on this path — one 65-byte request (68 bytes
 *   with the allocator's alignment), freed by psa_destroy_key() before this
 *   function returns. psa_verify_hash() itself allocates nothing (p256-m
 *   driver; no input copies). The allocation comes from mbedTLS's static
 *   arena (MBEDTLS_MEMORY_BUFFER_ALLOC_C), never from the C library heap,
 *   which is not even linked: mbedTLS's default allocator is the refusing
 *   stub below, not calloc().
 *
 *   Without p256-m (mbedTLS's bignum ECDSA) the same verify allocates about
 *   4 KB in ~64 blocks, which is why the bindings select the driver.
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */

#include "eds_auth_crypto_psa.h"

#include <psa/crypto.h>

uds_status_t eds_auth_crypto_psa_init(void)
{
    return (psa_crypto_init() == PSA_SUCCESS) ? UDS_STATUS_OK
                                              : UDS_STATUS_ERR_PLATFORM;
}

uds_status_t eds_auth_crypto_psa_verify(const uint8_t *pub,
                                        const uint8_t *digest,
                                        const uint8_t *sig)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key = PSA_KEY_ID_NULL;
    psa_status_t ps;
    uds_status_t st;

    if ((pub == NULL) || (digest == NULL) || (sig == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }

    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256U);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));

    ps = psa_import_key(&attr, pub, (size_t)EDS_AUTH_P256_PUBKEY_LEN, &key);
    if (ps == PSA_ERROR_INVALID_ARGUMENT) {
        /* Not a point on P-256 (or not a valid encoding): a refusal. */
        return UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    }
    if (ps != PSA_SUCCESS) {
        return UDS_STATUS_ERR_PLATFORM;
    }

    ps = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
                         digest, (size_t)EDS_AUTH_SHA256_LEN,
                         sig, (size_t)EDS_AUTH_P256_SIG_LEN);
    if (ps == PSA_SUCCESS) {
        st = UDS_STATUS_OK;
    } else if ((ps == PSA_ERROR_INVALID_SIGNATURE) ||
               (ps == PSA_ERROR_INVALID_ARGUMENT)) {
        /* INVALID_ARGUMENT: r or s is 0 or >= n — a malformed signature. */
        st = UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    } else {
        st = UDS_STATUS_ERR_PLATFORM;
    }

    /* Volatile key: always released, so the arena holds nothing afterwards. */
    if (psa_destroy_key(key) != PSA_SUCCESS) {
        st = UDS_STATUS_ERR_PLATFORM;
    }
    return st;
}

/*
 * mbedTLS's default allocator (MBEDTLS_PLATFORM_STD_CALLOC/_FREE in both
 * bindings' configurations): used only before the static arena is installed,
 * and it refuses. This keeps the C library's calloc/free out of the image.
 */
void *eds_mbedtls_calloc_refuse(size_t n, size_t size)
{
    (void)n;
    (void)size;
    return NULL;
}

void eds_mbedtls_free_none(void *ptr)
{
    (void)ptr;
}

static const eds_auth_crypto_ops_t k_psa_ops = {
    .ecdsa_p256_verify = eds_auth_crypto_psa_verify,
    .sha256            = NULL,   /* EDS's own SHA-256 */
    .rng               = NULL,   /* the 0x27 TRNG callback */
};

const eds_auth_crypto_ops_t *eds_auth_crypto_psa_ops(void)
{
    return &k_psa_ops;
}
