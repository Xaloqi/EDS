// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_auth_crypto.c
 *
 * PURPOSE: SID 0x29 crypto provider dispatch (EDS#52, PR A1). See the header
 *          for the contract, the memory note and the fail-closed challenge.
 *
 * TRACEABILITY: EDS#52 (A1), SEC-TRNG-FAILCLOSED-01, SEC-BUILD-MODE-01
 * =============================================================================
 */

#include "eds_auth_crypto.h"
#include "uds_safety.h"
#include "uds_sha256.h"

#include <string.h>

/* The provider's digest length is EDS's SHA-256 digest length. */
_Static_assert(EDS_AUTH_SHA256_LEN == UDS_SHA256_DIGEST_LEN,
               "EDS_AUTH_SHA256_LEN must equal UDS_SHA256_DIGEST_LEN");

/*
 * The development LFSR option must never reach a production build. Same
 * build-mode primitive as SEC-KEY-GATE-01 and SEC-TRNG-FAILCLOSED-01.
 */
#if EDS_AUTH_DEV_LFSR_CHALLENGE && EDS_BUILD_IS_PRODUCTION
#error "EDS_AUTH_DEV_LFSR_CHALLENGE (CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE) is development-only: 0x29 challenges must come from a hardware RNG in a production build."
#endif

/* --------------------------------------------------------------------------
 * Module state
 * -------------------------------------------------------------------------- */

/**
 * Module state: the registered provider (NULL = none, every verify is
 * refused) and the number of challenges built from the development fallback
 * (saturating; stays 0 unless EDS_AUTH_DEV_LFSR_CHALLENGE).
 */
static struct {
    const eds_auth_crypto_ops_t *ops;
    uint32_t                     lfsr_count;
} s_auth = { NULL, (uint32_t)0U };

/* [EDS#708] A deferred verification is running (see below). */
static bool s_verify_running;

/* --------------------------------------------------------------------------
 * Internal
 * -------------------------------------------------------------------------- */

/** EDS's own SHA-256, one-shot. */
static void auth_sha256_eds(const uint8_t *data, size_t len, uint8_t *digest)
{
    uds_sha256_ctx_t ctx;

    uds_sha256_init(&ctx);
    uds_sha256_update(&ctx, data, len);
    uds_sha256_final(&ctx, digest);
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

uds_status_t eds_auth_crypto_register(const eds_auth_crypto_ops_t *ops)
{
    uds_status_t st = UDS_STATUS_OK;

    if (ops == NULL) {
        s_auth.ops = NULL;
    } else if ((ops->ecdsa_p256_verify == NULL) ||
               ((ops->verify_start == NULL) != (ops->verify_poll == NULL))) {
        st = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        s_auth.ops = ops;
    }
    return st;
}

/* Exactly one success value reaches the caller. A provider returning
 * something unexpected is a failure, never a pass. */
static uds_status_t auth_normalise(uds_status_t prov)
{
    uds_status_t st;

    if (prov == UDS_STATUS_OK) {
        st = UDS_STATUS_OK;
    } else if (prov == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID) {
        st = UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    } else {
        st = UDS_STATUS_ERR_PLATFORM;
    }
    return st;
}

uds_status_t eds_auth_crypto_verify_p256(const uint8_t *pub, size_t pub_len,
                                         const uint8_t *digest,
                                         const uint8_t *sig, size_t sig_len)
{
    uds_status_t st;

    if ((pub == NULL) || (digest == NULL) || (sig == NULL)) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if ((s_auth.ops == NULL) || (s_auth.ops->ecdsa_p256_verify == NULL)) {
        st = UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT;
    } else if ((pub_len != (size_t)EDS_AUTH_P256_PUBKEY_LEN) ||
               (pub[0] != (uint8_t)EDS_AUTH_SEC1_UNCOMPRESSED) ||
               (sig_len != (size_t)EDS_AUTH_P256_SIG_LEN)) {
        st = UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    } else {
        st = auth_normalise(s_auth.ops->ecdsa_p256_verify(pub, digest, sig));
    }
    return st;
}

/* --------------------------------------------------------------------------
 * [EDS#708] Deferred verification: one at a time, inputs held here until the
 * provider reports it finished (also when the caller no longer wants it).
 * -------------------------------------------------------------------------- */


bool eds_auth_crypto_verify_is_deferred(void)
{
    return (s_auth.ops != NULL) && (s_auth.ops->verify_start != NULL) &&
           (s_auth.ops->verify_poll != NULL);
}

bool eds_auth_crypto_verify_poll(uds_status_t *result)
{
    uds_status_t prov     = UDS_STATUS_ERR_PLATFORM;
    bool         finished = true;

    if (s_verify_running && eds_auth_crypto_verify_is_deferred()) {
        finished = s_auth.ops->verify_poll(&prov);
    }
    if (finished) {
        s_verify_running = false;
        if (result != NULL) {
            *result = auth_normalise(prov);
        }
    }
    return finished;
}

uds_status_t eds_auth_crypto_verify_start(const uint8_t *pub, size_t pub_len,
                                          const uint8_t *digest,
                                          const uint8_t *sig, size_t sig_len)
{
    /* The provider reads these until its poll returns true. */
    static uint8_t s_verify_pub[EDS_AUTH_P256_PUBKEY_LEN];
    static uint8_t s_verify_digest[EDS_AUTH_SHA256_LEN];
    static uint8_t s_verify_sig[EDS_AUTH_P256_SIG_LEN];
    uds_status_t   st;

    if ((pub == NULL) || (digest == NULL) || (sig == NULL)) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if (!eds_auth_crypto_verify_is_deferred()) {
        st = UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT;
    } else if ((pub_len != (size_t)EDS_AUTH_P256_PUBKEY_LEN) ||
               (pub[0] != (uint8_t)EDS_AUTH_SEC1_UNCOMPRESSED) ||
               (sig_len != (size_t)EDS_AUTH_P256_SIG_LEN)) {
        st = UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
    } else if (s_verify_running && !eds_auth_crypto_verify_poll(NULL)) {
        st = UDS_STATUS_ERR_BUSY;
    } else {
        (void)memcpy(s_verify_pub, pub, sizeof(s_verify_pub));
        (void)memcpy(s_verify_digest, digest, sizeof(s_verify_digest));
        (void)memcpy(s_verify_sig, sig, sizeof(s_verify_sig));
        if (s_auth.ops->verify_start(s_verify_pub, s_verify_digest, s_verify_sig) ==
            UDS_STATUS_OK) {
            s_verify_running = true;
            st = UDS_STATUS_OK;
        } else {
            st = UDS_STATUS_ERR_PLATFORM;
        }
    }
    return st;
}

uds_status_t eds_auth_crypto_sha256(const uint8_t *data, size_t len,
                                    uint8_t *digest)
{
    uds_status_t st = UDS_STATUS_OK;

    if ((digest == NULL) || ((data == NULL) && (len > (size_t)0U))) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if ((s_auth.ops != NULL) && (s_auth.ops->sha256 != NULL)) {
        s_auth.ops->sha256(data, len, digest);
    } else {
        auth_sha256_eds(data, len, digest);
    }
    return st;
}

uds_status_t eds_auth_crypto_challenge(uint8_t *buf, uint8_t len)
{
    uds_status_t st = UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE;
    uds_algo_rng_cb_t rng;

    if (buf == NULL) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if (len == (uint8_t)0U) {
        st = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        if ((s_auth.ops != NULL) && (s_auth.ops->rng != NULL)) {
            rng = s_auth.ops->rng;
        } else {
            rng = uds_security_algo_get_rng_cb();
        }

        if ((rng != NULL) && (rng(buf, len) == UDS_STATUS_OK)) {
            st = UDS_STATUS_OK;
        }

#if EDS_AUTH_DEV_LFSR_CHALLENGE
        if (st != UDS_STATUS_OK) {
            /*
             * Development option: the 0x27 entropy path (LFSR in a
             * development build). Predictable, so it is counted.
             */
            if (uds_security_algo_fill_random(buf, len) == UDS_STATUS_OK) {
                st = UDS_STATUS_OK;
                if (s_auth.lfsr_count < UINT32_MAX) {
                    s_auth.lfsr_count++;
                }
            }
        }
#endif

        if (st != UDS_STATUS_OK) {
            /* Fail closed: no challenge, no partial bytes left behind. */
            (void)memset(buf, 0, (size_t)len);
            uds_safety_record_platform_violation(UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE);
            st = UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE;
        }
    }
    return st;
}

uint32_t eds_auth_crypto_get_lfsr_challenge_count(void)
{
    return s_auth.lfsr_count;
}

#if defined(EDS_TEST_HOOKS)
/* Test-only accessors (EDS#599 convention: not compiled into a product). */
const eds_auth_crypto_ops_t *eds_auth_crypto_get_ops(void)
{
    return s_auth.ops;
}

void eds_auth_crypto_reset(void)
{
    s_verify_running = false;
    s_auth.ops = NULL;
    s_auth.lfsr_count = (uint32_t)0U;
}
#endif
