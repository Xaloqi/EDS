// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/freertos_auth_crypto.h
 *
 * PURPOSE: FreeRTOS reference binding of the SID 0x29 crypto provider
 *          (EDS#52, PR A1): mbedTLS 3.6 PSA + p256-m over a static arena.
 *          Built and host-tested (tests/auth_crypto_psa/); not run on a
 *          FreeRTOS target. Uses no FreeRTOS API, so it also serves a
 *          bare-metal integrator.
 *
 * USE (before uds_generated_init(), after uds_security_algo_set_rng_cb()):
 *     if (eds_auth_crypto_freertos_init() != UDS_STATUS_OK) { ... }
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */
#ifndef FREERTOS_AUTH_CRYPTO_H
#define FREERTOS_AUTH_CRYPTO_H

#include "uds_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * mbedTLS arena size in bytes. The verify path needs one 65-byte block at a
 * time plus the allocator's headers; 512 leaves room and matches Zephyr's
 * default CONFIG_MBEDTLS_HEAP_SIZE. Override with -D if mbedTLS is shared
 * with other users (TLS needs far more).
 */
#ifndef EDS_AUTH_MBEDTLS_ARENA_SIZE
#define EDS_AUTH_MBEDTLS_ARENA_SIZE (512U)
#endif

/**
 * @brief Give mbedTLS its static arena, psa_crypto_init(), register the PSA
 *        provider with eds_auth_crypto_register(). Call once.
 * @return UDS_STATUS_OK or UDS_STATUS_ERR_PLATFORM.
 */
uds_status_t eds_auth_crypto_freertos_init(void);

#ifdef __cplusplus
}
#endif

#endif /* FREERTOS_AUTH_CRYPTO_H */
