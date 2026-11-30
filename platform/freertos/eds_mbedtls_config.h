// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/freertos/eds_mbedtls_config.h
 *
 * PURPOSE: Reference mbedTLS 3.6 configuration for the SID 0x29 crypto
 *          provider on FreeRTOS (EDS#52, PR A1). Build mbedTLS with
 *            -DMBEDTLS_CONFIG_FILE='"eds_mbedtls_config.h"'
 *          and this directory on the include path, plus mbedTLS's
 *          3rdparty/p256-m/p256-m_driver_entrypoints.c and
 *          3rdparty/p256-m/p256-m/p256-m.c.
 *
 *   Only what ECDSA-P256 verification through PSA needs. No C-library heap:
 *   MBEDTLS_PLATFORM_MEMORY + MBEDTLS_MEMORY_BUFFER_ALLOC_C route every
 *   mbedtls_calloc() to the static arena freertos_auth_crypto.c hands to
 *   mbedtls_memory_buffer_alloc_init(). On the verify path that is one
 *   65-byte key buffer, freed before the verify returns (see
 *   platform/crypto/eds_auth_crypto_psa.c).
 *
 *   An integrator who already builds mbedTLS for TLS keeps their own
 *   configuration and adds the PSA_WANT_* symbols below, the p256-m driver
 *   and MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS to it.
 *
 *   Tested: host build against mbedTLS 3.6.0 (tests/auth_crypto_psa/). Not
 *   run on a FreeRTOS target.
 *
 * TRACEABILITY: EDS#52 (A1)
 * =============================================================================
 */
#ifndef EDS_MBEDTLS_CONFIG_H
#define EDS_MBEDTLS_CONFIG_H

/* Memory: static arena only, never the C library heap. */
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_MEMORY_BUFFER_ALLOC_C

/* Before the arena is installed, mbedTLS's allocator refuses (it never
 * falls back to the C library's calloc, which is then not linked at all).
 * Defined in platform/crypto/eds_auth_crypto_psa.c. */
#include <stddef.h>
void *eds_mbedtls_calloc_refuse(size_t n, size_t size);
void eds_mbedtls_free_none(void *ptr);
#define MBEDTLS_PLATFORM_STD_CALLOC eds_mbedtls_calloc_refuse
#define MBEDTLS_PLATFORM_STD_FREE   eds_mbedtls_free_none

/* PSA Crypto, randomness from the integrator (EDS's TRNG callback). */
#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
#define MBEDTLS_PSA_CRYPTO_CONFIG
#define MBEDTLS_PSA_CRYPTO_CONFIG_FILE "eds_mbedtls_psa_config.h"

/* ECDSA-P256 verify through the p256-m driver: no bignum allocations. */
#define MBEDTLS_PSA_P256M_DRIVER_ENABLED

/* EDS never passes a buffer that another thread writes during the call. */
#define MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS

/* One volatile key at a time on the verify path (default 32 slots ~ 1 KB RAM). */
#define MBEDTLS_PSA_KEY_SLOT_COUNT 4

/* SHA-256 for PSA's hash dispatch (EDS hashes with its own). */
#define MBEDTLS_SHA256_C
#define MBEDTLS_MD_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C

#endif /* EDS_MBEDTLS_CONFIG_H */
