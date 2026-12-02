// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * Xaloqi EDS — platform/freertos/eds_mbedtls_psa_config.h
 * PSA_WANT_* set for the SID 0x29 crypto provider (EDS#52 A1): ECDSA-P256
 * verify with SHA-256, public keys only. See eds_mbedtls_config.h.
 */
#ifndef EDS_MBEDTLS_PSA_CONFIG_H
#define EDS_MBEDTLS_PSA_CONFIG_H

#define PSA_WANT_ALG_ECDSA                  1
#define PSA_WANT_ALG_SHA_256                1
#define PSA_WANT_ECC_SECP_R1_256            1
#define PSA_WANT_KEY_TYPE_ECC_PUBLIC_KEY    1

#endif /* EDS_MBEDTLS_PSA_CONFIG_H */
