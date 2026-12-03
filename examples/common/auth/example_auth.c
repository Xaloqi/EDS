// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * examples/common/auth/example_auth.c — SID 0x29 Authentication in the
 * examples built with auth.conf (EDS#52 A3). See README.md beside it.
 *
 * The root is TEST-ONLY (test_root_cert.pem, compiled in by
 * cmake/eds_auth.cmake). Roles: "calibration" = 0x27 level 0x01,
 * "viewer" = level 0x03.
 */
#include "example_auth.h"
#include "eds_auth.h"
#include "eds_auth_root_key.h"      /* generated from the root PEM */
#include "uds_security_algo.h"
#include "zephyr_auth_crypto.h"

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#if DT_HAS_CHOSEN(zephyr_entropy) && defined(CONFIG_ENTROPY_GENERATOR)
#include <zephyr/drivers/entropy.h>
#endif

LOG_MODULE_REGISTER(eds_example_auth, LOG_LEVEL_INF);

/* 2.25.312377264427627816602938339680700398068 (a UUID OID, X.667). */
static const uint8_t k_role_oid[] = {
    0x69U, 0x83U, 0xD6U, 0x81U, 0xD6U, 0x8EU, 0xACU, 0xBBU, 0xA2U, 0x9DU,
    0xFDU, 0x90U, 0x88U, 0xD1U, 0xD1U, 0x95U, 0xE7U, 0xD3U, 0xF3U, 0x74U
};

static const eds_auth_role_t k_roles[] = {
    { "calibration", 0x01U },
    { "viewer",      0x03U },
};

static const eds_auth_cfg_t k_auth_cfg = {
    .root_pubkey      = k_eds_auth_root_pubkey,
#if EDS_AUTH_ROOT_HAS_SUBJECT
    .root_subject     = k_eds_auth_root_subject,
    .root_subject_len = sizeof(k_eds_auth_root_subject),
#endif
    .role_oid         = k_role_oid,
    .role_oid_len     = sizeof(k_role_oid),
    .roles            = k_roles,
    .role_count       = (uint8_t)ARRAY_SIZE(k_roles),
};

#if DT_HAS_CHOSEN(zephyr_entropy) && defined(CONFIG_ENTROPY_GENERATOR)
static const struct device *const s_entropy = DEVICE_DT_GET(DT_CHOSEN(zephyr_entropy));

static uds_status_t entropy_rng(uint8_t *buf, uint8_t len)
{
    return (entropy_get_entropy(s_entropy, buf, (uint16_t)len) == 0) ? UDS_STATUS_OK
                                                                     : UDS_STATUS_ERR_PLATFORM;
}
#endif

uds_status_t eds_example_auth_init(void)
{
    uds_status_t st;

#if DT_HAS_CHOSEN(zephyr_entropy) && defined(CONFIG_ENTROPY_GENERATOR)
    if ((uds_security_algo_get_rng_cb() == NULL) && device_is_ready(s_entropy)) {
        uds_security_algo_set_rng_cb(entropy_rng);
        LOG_INF("RNG: %s (0x27 seeds and 0x29 challenges)", s_entropy->name);
    }
#endif
    st = eds_auth_crypto_zephyr_init();
    if (st == UDS_STATUS_OK) {
        st = eds_auth_configure(&k_auth_cfg);
    }
    if (st != UDS_STATUS_OK) {
        LOG_ERR("SID 0x29 init failed: 0x%02X; authentication will be refused", (unsigned)st);
    } else {
        LOG_WRN("SID 0x29 on with the TEST-ONLY root: development boards only.");
    }
    if (uds_security_algo_get_rng_cb() == NULL) {
        LOG_WRN("SID 0x29: no RNG on this board, every challenge is refused (NRC 0x59).");
    }
    return st;
}
