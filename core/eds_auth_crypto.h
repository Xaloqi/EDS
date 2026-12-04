// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_auth_crypto.h
 *
 * PURPOSE: Crypto provider for SID 0x29 Authentication (EDS#52, PR A1).
 *
 *   The 0x29 certificate exchange needs three primitives:
 *
 *     1. ECDSA-P256 signature verification — of the tester certificate (with
 *        the root public key) and of the proof of ownership (with the
 *        tester's public key from that certificate).
 *     2. SHA-256 — EDS's own (platform/uds_sha256.c) unless the integrator
 *        supplies another.
 *     3. Random bytes for the challenge — the TRNG callback 0x27 already
 *        uses (uds_security_algo_set_rng_cb()) unless the integrator
 *        supplies another.
 *
 *   EDS ships no asymmetric crypto of its own. The integrator registers an
 *   eds_auth_crypto_ops_t; EDS ships two bindings over mbedTLS 3.6's PSA
 *   Crypto API with the p256-m driver:
 *     - Zephyr:   platform/zephyr/zephyr_auth_crypto.c (CONFIG_EDS_AUTH_CRYPTO_PSA)
 *     - FreeRTOS: platform/freertos/freertos_auth_crypto.c (reference; the
 *                 integrator links mbedTLS with the configuration headers in
 *                 platform/freertos/)
 *   Both use platform/crypto/eds_auth_crypto_psa.c for the verify itself.
 *
 *   This module holds no key and no certificate. It checks lengths and
 *   encodings, dispatches, and normalises results so that the caller (the
 *   0x29 service, PR A3) sees exactly one success value.
 *
 * MEMORY:
 *   Nothing here allocates. mbedTLS 3.6.0's PSA core stores an imported key
 *   in memory from mbedtls_calloc(); the bindings give mbedTLS a fixed static
 *   arena for that (MBEDTLS_MEMORY_BUFFER_ALLOC_C), so each verify takes one
 *   68-byte block from that arena and returns it before the call ends. See
 *   platform/crypto/eds_auth_crypto_psa.c for the measurement.
 *
 * CHALLENGE RANDOMNESS (fail closed):
 *   The proof-of-ownership challenge must be unpredictable: a tester that can
 *   predict the next challenge can have it signed in advance by anyone who
 *   holds the tester key, or replay a recorded proof. So with no usable RNG
 *   eds_auth_crypto_challenge() refuses (UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE)
 *   in every build. It does NOT fall back to 0x27's LFSR, as 0x27 does in a
 *   development build. The development option
 *   CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE (Zephyr) / EDS_AUTH_DEV_LFSR_CHALLENGE=1
 *   allows the LFSR for bring-up on a board with no RNG; it is a compile
 *   error in a production build (EDS_BUILD_IS_PRODUCTION).
 *
 * TRACEABILITY: EDS#52 (A1), SEC-TRNG-FAILCLOSED-01, SEC-BUILD-MODE-01
 * =============================================================================
 */

#ifndef EDS_AUTH_CRYPTO_H
#define EDS_AUTH_CRYPTO_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "uds_types.h"
#include "uds_security_algo.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Uncompressed SEC1 P-256 public key: 0x04 || X(32) || Y(32). */
#define EDS_AUTH_P256_PUBKEY_LEN   (65U)
/** Raw ECDSA-P256 signature: r(32) || s(32), big-endian. */
#define EDS_AUTH_P256_SIG_LEN      (64U)
/** SHA-256 digest length. */
#define EDS_AUTH_SHA256_LEN        (32U)
/** First byte of an uncompressed SEC1 point. */
#define EDS_AUTH_SEC1_UNCOMPRESSED (0x04U)

/*
 * Development option: allow the 0x27 LFSR for 0x29 challenges when no RNG is
 * usable. Derived from Kconfig on Zephyr; a host or FreeRTOS build sets
 * EDS_AUTH_DEV_LFSR_CHALLENGE=1 on the command line.
 */
#if !defined(EDS_AUTH_DEV_LFSR_CHALLENGE)
#  if defined(CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE)
#    define EDS_AUTH_DEV_LFSR_CHALLENGE (1)
#  else
#    define EDS_AUTH_DEV_LFSR_CHALLENGE (0)
#  endif
#endif

/**
 * @brief Verify an ECDSA-P256 signature over a SHA-256 digest.
 *
 * @param[in] pub     Uncompressed public key, EDS_AUTH_P256_PUBKEY_LEN bytes
 *                    (byte 0 already checked to be 0x04 by the caller).
 * @param[in] digest  EDS_AUTH_SHA256_LEN bytes.
 * @param[in] sig     r || s, EDS_AUTH_P256_SIG_LEN bytes.
 * @return UDS_STATUS_OK only for a valid signature. Any other value is a
 *         refusal; UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID for a signature or
 *         key that does not verify, anything else for a provider failure.
 */
typedef uds_status_t (*eds_auth_ecdsa_p256_verify_fn)(
    const uint8_t *pub, const uint8_t *digest, const uint8_t *sig);

/**
 * @brief One-shot SHA-256.
 * @param[in]  data    Message (may be NULL only when len == 0).
 * @param[in]  len     Message length.
 * @param[out] digest  EDS_AUTH_SHA256_LEN bytes.
 */
typedef void (*eds_auth_sha256_fn)(const uint8_t *data, size_t len,
                                   uint8_t *digest);

/**
 * @brief [EDS#708] Start a verification that runs outside the caller, e.g. on a
 *        worker thread. The three buffers stay valid and unchanged until the
 *        matching poll returns true. Only one verification is started at a time.
 * @return UDS_STATUS_OK if it was started.
 */
typedef uds_status_t (*eds_auth_verify_start_fn)(
    const uint8_t *pub, const uint8_t *digest, const uint8_t *sig);

/**
 * @brief [EDS#708] Has the started verification finished? Must not block.
 * @return true once, with *result as ecdsa_p256_verify would have returned it.
 */
typedef bool (*eds_auth_verify_poll_fn)(uds_status_t *result);

/**
 * @brief The 0x29 crypto provider.
 *
 * ecdsa_p256_verify is mandatory. sha256 and rng may be NULL:
 *   sha256 == NULL -> EDS's own SHA-256 (platform/uds_sha256.c)
 *   rng    == NULL -> the TRNG callback registered for 0x27 with
 *                     uds_security_algo_set_rng_cb(), read at each call
 */
typedef struct {
    eds_auth_ecdsa_p256_verify_fn ecdsa_p256_verify;
    eds_auth_sha256_fn            sha256;
    uds_algo_rng_cb_t             rng;
    /*
     * [EDS#708] Both set, or both NULL. With them, SID 0x29 answers 0x78 and
     * verifies outside the diagnostic thread, which then keeps running (and
     * keeps feeding the watchdog). Without them it verifies inside the request:
     * on a Cortex-M7 at 480 MHz one verification took about 240 ms, longer than
     * a 100 ms watchdog window and than P2server_max.
     */
    eds_auth_verify_start_fn      verify_start;
    eds_auth_verify_poll_fn       verify_poll;
} eds_auth_crypto_ops_t;

/**
 * @brief Register the provider. The struct is referenced, not copied; it
 *        must outlive every 0x29 request (a static const object).
 *
 * @param[in] ops  Provider, or NULL to unregister.
 * @return UDS_STATUS_OK, or UDS_STATUS_ERR_INVALID_PARAM if ops is non-NULL
 *         and has no ecdsa_p256_verify, or only one of verify_start and
 *         verify_poll (the registration is then unchanged).
 */
uds_status_t eds_auth_crypto_register(const eds_auth_crypto_ops_t *ops);

/**
 * @brief Verify an ECDSA-P256/SHA-256 signature through the provider.
 *
 * Checks before the provider is called: pub_len == 65 and pub[0] == 0x04,
 * sig_len == 64, no NULL pointer.
 *
 * @return UDS_STATUS_OK                         the signature verifies
 *         UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT   nothing registered
 *         UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID bad lengths/encoding, or the
 *                                               provider refused the signature
 *         UDS_STATUS_ERR_NULL_PTR               a NULL argument
 *         UDS_STATUS_ERR_PLATFORM               the provider failed otherwise
 */
uds_status_t eds_auth_crypto_verify_p256(const uint8_t *pub, size_t pub_len,
                                         const uint8_t *digest,
                                         const uint8_t *sig, size_t sig_len);

/** @brief [EDS#708] True if the registered provider verifies outside the caller. */
bool eds_auth_crypto_verify_is_deferred(void);

/**
 * @brief [EDS#708] Start a deferred verification. The inputs are copied.
 *
 * @return UDS_STATUS_OK                         started; poll for the result
 *         UDS_STATUS_ERR_BUSY                   one is still running
 *         UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT   no deferred provider
 *         UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID bad lengths or key encoding
 *         UDS_STATUS_ERR_NULL_PTR               a NULL argument
 *         UDS_STATUS_ERR_PLATFORM               the provider did not start it
 */
uds_status_t eds_auth_crypto_verify_start(const uint8_t *pub, size_t pub_len,
                                          const uint8_t *digest,
                                          const uint8_t *sig, size_t sig_len);

/**
 * @brief [EDS#708] Poll the verification started last.
 * @return false while it runs. true when it has finished, or when none was
 *         running (*result is then UDS_STATUS_ERR_PLATFORM). *result takes the
 *         values of eds_auth_crypto_verify_p256().
 */
bool eds_auth_crypto_verify_poll(uds_status_t *result);

/**
 * @brief SHA-256 through the provider (EDS's own if none or sha256 NULL).
 * @return UDS_STATUS_OK, or UDS_STATUS_ERR_NULL_PTR (digest NULL, or data
 *         NULL with len > 0).
 */
uds_status_t eds_auth_crypto_sha256(const uint8_t *data, size_t len,
                                    uint8_t *digest);

/**
 * @brief Fill a challenge with random bytes. Fails closed.
 *
 * Source: ops->rng if a provider with one is registered, else the 0x27 TRNG
 * callback. If that is absent or fails, the buffer is zeroed and the call
 * returns UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE — unless the development option
 * EDS_AUTH_DEV_LFSR_CHALLENGE is set, in which case the 0x27 entropy path
 * (uds_security_algo_fill_random(), LFSR in a development build) is used and
 * eds_auth_crypto_get_lfsr_challenge_count() is incremented.
 *
 * @param[out] buf  Destination.
 * @param[in]  len  1..255 bytes.
 */
uds_status_t eds_auth_crypto_challenge(uint8_t *buf, uint8_t len);

/**
 * @brief Number of challenges built from the development fallback rather
 *        than an RNG (saturating). Always 0 unless EDS_AUTH_DEV_LFSR_CHALLENGE.
 */
uint32_t eds_auth_crypto_get_lfsr_challenge_count(void);

#if defined(EDS_TEST_HOOKS)
/** @brief [tests] The registered provider, or NULL. */
const eds_auth_crypto_ops_t *eds_auth_crypto_get_ops(void);
/** @brief [tests] Unregister the provider and clear the counter. */
void eds_auth_crypto_reset(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* EDS_AUTH_CRYPTO_H */
