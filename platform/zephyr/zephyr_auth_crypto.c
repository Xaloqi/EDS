// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_auth_crypto.c
 *
 * PURPOSE: Zephyr binding of the SID 0x29 crypto provider (EDS#52, PR A1):
 *          PSA Crypto from the mbedTLS module with the p256-m driver
 *          (platform/crypto/eds_auth_crypto_psa.c), EDS's own SHA-256, and
 *          the 0x27 TRNG callback for challenges.
 *
 * Logs, once at init, what 0x29 challenges will come from:
 *   - an RNG callback is registered:        nothing to say;
 *   - none, and the dev option is off:      challenges will be refused;
 *   - none, CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE: the 0x27 LFSR warning.
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */

#if !defined(CONFIG_EDS_AUTH_CRYPTO_PSA)
#error "platform/zephyr/zephyr_auth_crypto.c needs CONFIG_EDS_AUTH_CRYPTO_PSA=y"
#endif

#include "zephyr_auth_crypto.h"
#include "eds_auth_crypto.h"
#include "eds_auth_crypto_psa.h"
#include "uds_security_algo.h"

#include <psa/crypto.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(eds_auth_crypto, LOG_LEVEL_INF);

#if !defined(CONFIG_MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG)
/*
 * PSA's random source (eds_mbedtls_user_config.h turns on
 * MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG): the RNG callback registered for 0x27.
 * None, or a failing one, is an error — never a fallback. The verify path
 * does not call this.
 */
psa_status_t mbedtls_psa_external_get_random(
    mbedtls_psa_external_random_context_t *context,
    uint8_t *output, size_t output_size, size_t *output_length)
{
    uds_algo_rng_cb_t rng = uds_security_algo_get_rng_cb();
    size_t done = 0U;

    (void)context;
    *output_length = 0U;
    if (rng == NULL) {
        return PSA_ERROR_INSUFFICIENT_ENTROPY;
    }
    while (done < output_size) {
        size_t chunk = output_size - done;
        if (chunk > 255U) {
            chunk = 255U;
        }
        if (rng(&output[done], (uint8_t)chunk) != UDS_STATUS_OK) {
            return PSA_ERROR_INSUFFICIENT_ENTROPY;
        }
        done += chunk;
    }
    *output_length = output_size;
    return PSA_SUCCESS;
}
#endif

uds_status_t eds_auth_crypto_zephyr_init(void)
{
    uds_status_t st = eds_auth_crypto_psa_init();

    if (st == UDS_STATUS_OK) {
        st = eds_auth_crypto_register(eds_auth_crypto_psa_ops());
    }
    if (st != UDS_STATUS_OK) {
        LOG_ERR("[P1-SEC] SID 0x29 crypto provider: PSA init failed — every authentication will be refused");
        return st;
    }

    if (uds_security_algo_get_rng_cb() == NULL) {
#if EDS_AUTH_DEV_LFSR_CHALLENGE
        LOG_WRN("[P1-SEC] No RNG callback — LFSR seed fallback active for SID 0x29 challenges "
                "(CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE). Challenges are predictable. "
                "DEVELOPMENT ONLY.");
#else
        LOG_WRN("[P1-SEC] No RNG callback — SID 0x29 challenges will be refused "
                "(register one with uds_security_algo_set_rng_cb()).");
#endif
    }
    LOG_INF("SID 0x29 crypto provider: PSA, ECDSA-P256 (p256-m)");
    return UDS_STATUS_OK;
}
