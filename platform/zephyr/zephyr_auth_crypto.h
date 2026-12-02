// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * Xaloqi EDS — platform/zephyr/zephyr_auth_crypto.h
 * Zephyr binding of the SID 0x29 crypto provider (EDS#52, PR A1).
 * Requires CONFIG_EDS_AUTH_CRYPTO_PSA=y. See zephyr_auth_crypto.c.
 */
#ifndef ZEPHYR_AUTH_CRYPTO_H
#define ZEPHYR_AUTH_CRYPTO_H

#include "uds_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief psa_crypto_init() and register the PSA provider. Call after
 *        uds_security_algo_set_rng_cb() (it reports what 0x29 challenges will
 *        use) and before the first 0x29 request. mbedTLS's static arena is set
 *        up by Zephyr at boot (CONFIG_MBEDTLS_ENABLE_HEAP + CONFIG_MBEDTLS_INIT).
 * @return UDS_STATUS_OK or UDS_STATUS_ERR_PLATFORM.
 */
uds_status_t eds_auth_crypto_zephyr_init(void);

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_AUTH_CRYPTO_H */
