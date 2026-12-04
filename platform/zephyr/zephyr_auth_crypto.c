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
 * [EDS#708] With CONFIG_EDS_AUTH_VERIFY_THREAD the verification runs on a
 * low-priority thread of its own: SID 0x29 answers 0x78 and the diagnostic
 * thread goes on running and feeding the watchdog. It is the only thread that
 * calls PSA after start-up.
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
#include <zephyr/kernel.h>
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

#if defined(CONFIG_EDS_AUTH_VERIFY_THREAD)
/* --------------------------------------------------------------------------
 * [EDS#708] The verification thread. The core starts one verification at a
 * time and keeps its three buffers unchanged until the poll returns true.
 * -------------------------------------------------------------------------- */

static K_THREAD_STACK_DEFINE(s_verify_stack, CONFIG_EDS_AUTH_VERIFY_STACK_SIZE);
static struct k_thread s_verify_thread;
static K_SEM_DEFINE(s_verify_go, 0, 1);
static K_SEM_DEFINE(s_verify_done, 0, 1);
static const uint8_t *s_pub;
static const uint8_t *s_digest;
static const uint8_t *s_sig;
static uds_status_t   s_result;
static eds_auth_crypto_ops_t s_ops;      /* the PSA ops plus start and poll */
static bool           s_thread_started;

static void verify_thread(void *a, void *b, void *c)
{
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);
    for (;;) {
        (void)k_sem_take(&s_verify_go, K_FOREVER);
        s_result = eds_auth_crypto_psa_ops()->ecdsa_p256_verify(s_pub, s_digest, s_sig);
        k_sem_give(&s_verify_done);
    }
}

static uds_status_t verify_start(const uint8_t *pub, const uint8_t *digest, const uint8_t *sig)
{
    s_pub    = pub;
    s_digest = digest;
    s_sig    = sig;
    k_sem_give(&s_verify_go);
    return UDS_STATUS_OK;
}

static bool verify_poll(uds_status_t *result)
{
    if (k_sem_take(&s_verify_done, K_NO_WAIT) != 0) {
        return false;
    }
    *result = s_result;
    return true;
}

static const eds_auth_crypto_ops_t *zephyr_auth_ops(void)
{
    if (!s_thread_started) {
        (void)k_thread_create(&s_verify_thread, s_verify_stack,
                              K_THREAD_STACK_SIZEOF(s_verify_stack), verify_thread,
                              NULL, NULL, NULL,
                              K_PRIO_PREEMPT(CONFIG_EDS_AUTH_VERIFY_PRIORITY), 0U, K_NO_WAIT);
        (void)k_thread_name_set(&s_verify_thread, "eds_verify");
        s_thread_started = true;
    }
    s_ops              = *eds_auth_crypto_psa_ops();
    s_ops.verify_start = verify_start;
    s_ops.verify_poll  = verify_poll;
    return &s_ops;
}
#else
static const eds_auth_crypto_ops_t *zephyr_auth_ops(void)
{
    return eds_auth_crypto_psa_ops();
}
#endif /* CONFIG_EDS_AUTH_VERIFY_THREAD */

uds_status_t eds_auth_crypto_zephyr_init(void)
{
    uds_status_t st = eds_auth_crypto_psa_init();

    if (st == UDS_STATUS_OK) {
        st = eds_auth_crypto_register(zephyr_auth_ops());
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
