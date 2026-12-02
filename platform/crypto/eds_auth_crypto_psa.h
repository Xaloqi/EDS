// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/crypto/eds_auth_crypto_psa.h
 *
 * PURPOSE: ECDSA-P256 verify for the SID 0x29 crypto provider over the PSA
 *          Crypto API of mbedTLS 3.6 (EDS#52, PR A1). Shared by the Zephyr
 *          binding (platform/zephyr/zephyr_auth_crypto.c) and the FreeRTOS
 *          reference binding (platform/freertos/freertos_auth_crypto.c).
 *
 * REQUIRED mbedTLS CONFIGURATION (both bindings set it; see their headers):
 *   MBEDTLS_PSA_CRYPTO_C, PSA_WANT_ALG_ECDSA, PSA_WANT_ALG_SHA_256,
 *   PSA_WANT_ECC_SECP_R1_256, PSA_WANT_KEY_TYPE_ECC_PUBLIC_KEY,
 *   MBEDTLS_PSA_P256M_DRIVER_ENABLED   (verify without bignum allocations)
 *   MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS (no copies of hash/signature)
 *   MBEDTLS_MEMORY_BUFFER_ALLOC_C over a static arena (the key buffer).
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */
#ifndef EDS_AUTH_CRYPTO_PSA_H
#define EDS_AUTH_CRYPTO_PSA_H

#include <stdint.h>
#include "uds_types.h"
#include "eds_auth_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief psa_crypto_init(). Call once before the first verify, after the
 *        mbedTLS arena is set up. Idempotent (PSA allows repeated init).
 * @return UDS_STATUS_OK or UDS_STATUS_ERR_PLATFORM.
 */
uds_status_t eds_auth_crypto_psa_init(void);

/**
 * @brief eds_auth_ecdsa_p256_verify_fn over PSA: import the public key into
 *        a volatile slot, psa_verify_hash(ECDSA(SHA-256)), destroy the key.
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID (signature does
 *         not verify, or the key is not a P-256 point), UDS_STATUS_ERR_PLATFORM
 *         (PSA not initialised, arena exhausted, ...).
 */
uds_status_t eds_auth_crypto_psa_verify(const uint8_t *pub,
                                        const uint8_t *digest,
                                        const uint8_t *sig);

/**
 * @brief A provider with the PSA verify, EDS's own SHA-256 and the 0x27 RNG
 *        callback (sha256 and rng left NULL). Pass to eds_auth_crypto_register().
 */
const eds_auth_crypto_ops_t *eds_auth_crypto_psa_ops(void);

#ifdef __cplusplus
}
#endif

#endif /* EDS_AUTH_CRYPTO_PSA_H */
