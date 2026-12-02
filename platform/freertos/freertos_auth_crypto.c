// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_auth_crypto.c
 *
 * PURPOSE: FreeRTOS reference binding of the SID 0x29 crypto provider
 *          (EDS#52, PR A1). See freertos_auth_crypto.h.
 *
 * mbedTLS is built with platform/freertos/eds_mbedtls_config.h. Its only
 * allocator is the static arena below (MBEDTLS_MEMORY_BUFFER_ALLOC_C); the C
 * library heap is never used.
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */

#include "freertos_auth_crypto.h"
#include "eds_auth_crypto.h"
#include "eds_auth_crypto_psa.h"
#include "uds_security_algo.h"

#include <psa/crypto.h>
#include <mbedtls/memory_buffer_alloc.h>

/** The only memory mbedTLS ever gets. */
static unsigned char s_mbedtls_arena[EDS_AUTH_MBEDTLS_ARENA_SIZE];

/*
 * MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG: PSA's random source is EDS's TRNG
 * callback. The 0x29 verify path never calls it; it is here because PSA
 * requires the symbol. No callback, or a failing one, is an error — never
 * a fallback.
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

uds_status_t eds_auth_crypto_freertos_init(void)
{
    uds_status_t st;

    mbedtls_memory_buffer_alloc_init(s_mbedtls_arena, sizeof(s_mbedtls_arena));
    st = eds_auth_crypto_psa_init();
    if (st == UDS_STATUS_OK) {
        st = eds_auth_crypto_register(eds_auth_crypto_psa_ops());
    }
    return st;
}
