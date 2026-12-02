// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * examples/common/auth/example_auth.c — SID 0x29 Authentication in the
 * examples built with auth.conf (EDS#52 A3). See README.md beside it.
 *
 * The RNG and the crypto provider. The root, the role OID and the roles come
 * from the example's diagnostics_config.yaml (`authentication:`), configured
 * by the generated uds_init.c (Step 8.1). The root is TEST-ONLY.
 */
#include "example_auth.h"
#include "uds_security_algo.h"
#include "zephyr_auth_crypto.h"

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#if DT_HAS_CHOSEN(zephyr_entropy) && defined(CONFIG_ENTROPY_GENERATOR)
#include <zephyr/drivers/entropy.h>
#endif

LOG_MODULE_REGISTER(eds_example_auth, LOG_LEVEL_INF);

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
