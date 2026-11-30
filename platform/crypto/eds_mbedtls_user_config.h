// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * Xaloqi EDS — platform/crypto/eds_mbedtls_user_config.h
 *
 * mbedTLS user configuration for CONFIG_EDS_AUTH_CRYPTO_PSA (EDS#52 A1),
 * included at the end of Zephyr's mbedTLS configuration through
 * CONFIG_MBEDTLS_USER_CONFIG_FILE (set by EDS's Kconfig).
 *
 * MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS: PSA does not copy the hash and the
 * signature into allocated buffers before a verify. Safe for EDS: the 0x29
 * service passes buffers no other thread writes during the call. Without it,
 * each verify takes two more blocks from the mbedTLS arena. Zephyr v3.7.0's
 * config-tls-generic.h already defines it with PSA; it is repeated here so
 * the property does not depend on that.
 */
#ifndef EDS_MBEDTLS_USER_CONFIG_H
#define EDS_MBEDTLS_USER_CONFIG_H

#ifndef MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS
#define MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS
#endif

/*
 * PSA's random source: EDS's RNG callback, through
 * mbedtls_psa_external_get_random() in platform/zephyr/zephyr_auth_crypto.c.
 * Not when Kconfig already chose CONFIG_MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
 * (Zephyr's CSPRNG then provides the function). Without this, mbedTLS's own
 * entropy + DRBG would make psa_crypto_init() fail on a board with no entropy
 * driver, and with it every verify. Verification never draws randomness.
 */
#if !defined(CONFIG_MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG) && !defined(MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG)
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
#endif

/*
 * No persistent keys and no file I/O: EDS imports volatile keys only. On
 * native_sim Zephyr turns on file-backed key storage, whose code does not
 * build against Zephyr's minimal libc.
 */
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C
#undef MBEDTLS_FS_IO

/*
 * Key slots: the 0x29 verify holds one volatile key at a time and destroys
 * it before returning. mbedTLS's default of 32 slots is ~1 KB of RAM this
 * provider never uses. An application that also uses PSA for something else
 * raises this in its own user config.
 */
#if !defined(MBEDTLS_PSA_KEY_SLOT_COUNT)
#define MBEDTLS_PSA_KEY_SLOT_COUNT 4
#endif

/*
 * mbedTLS's allocator before the static arena is installed (Zephyr installs
 * it at boot, CONFIG_MBEDTLS_INIT): a stub that refuses, instead of the C
 * library's calloc/free. Without this the C library allocator is linked into
 * the image (never called), which on newlib costs ~1.7 KB RAM and ~4 KB flash.
 * Defined in platform/crypto/eds_auth_crypto_psa.c.
 */
#include <stddef.h>
void *eds_mbedtls_calloc_refuse(size_t n, size_t size);
void eds_mbedtls_free_none(void *ptr);
#define MBEDTLS_PLATFORM_STD_CALLOC eds_mbedtls_calloc_refuse
#define MBEDTLS_PLATFORM_STD_FREE   eds_mbedtls_free_none

#endif /* EDS_MBEDTLS_USER_CONFIG_H */
