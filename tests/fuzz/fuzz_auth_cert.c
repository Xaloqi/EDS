// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — libFuzzer harness
 * FILE: tests/fuzz/fuzz_auth_cert.c
 *
 * [EDS#52 A2] core/eds_auth_cert.c on arbitrary input, under ASan + UBSan.
 * Beyond "no crash, no out-of-bounds read", each run checks what the parser
 * promises:
 *   - refused  -> status UDS_STATUS_ERR_AUTH_CERT_INVALID and a reason;
 *   - accepted -> every returned pointer and length lies inside the input,
 *                 the key is 65 bytes starting 0x04, the role is 1..32 bytes,
 *                 the dates are in range, and the chain check runs to a
 *                 definite answer (through a provider that always refuses).
 * A broken promise is a trap, i.e. a crash libFuzzer records.
 *
 * Built and run by tests/fuzz/run_fuzz_auth_cert.sh.
 * =============================================================================
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "eds_auth_cert.h"
#include "eds_auth_crypto.h"
#include "uds_safety.h"

/* Link stubs: the harness links the parser and the provider dispatch only. */
uds_algo_rng_cb_t uds_security_algo_get_rng_cb(void) { return NULL; }
uds_status_t uds_security_algo_fill_random(uint8_t *b, uint8_t l)
{ (void)b; (void)l; return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE; }
void uds_safety_record_platform_violation(uds_status_t c) { (void)c; }

/* The test PKI's example role OID (2.25.312377264427627816602938339680700398068). */
#include "../auth_cert/test_cert_fixtures.h"
#define k_role_oid k_test_role_oid

static const uint8_t k_root[65] = { 0x04U };

static uds_status_t refuse(const uint8_t *p, const uint8_t *d, const uint8_t *s)
{
    (void)p; (void)d; (void)s;
    return UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID;
}
static const eds_auth_crypto_ops_t k_ops = { refuse, NULL, NULL };

#define MUST(cond) do { if (!(cond)) { __builtin_trap(); } } while (0)

static int inside(const uint8_t *p, size_t n, const uint8_t *b, size_t len)
{
    return (p >= b) && (n <= len) && ((size_t)(p - b) <= (len - n));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static int once;
    eds_cert_t c;
    uds_status_t st;

    if (!once) {
        (void)eds_auth_crypto_register(&k_ops);
        once = 1;
    }
    st = eds_cert_parse(data, size, k_role_oid, sizeof(k_role_oid), &c);
    if (st != UDS_STATUS_OK) {
        MUST(st == UDS_STATUS_ERR_AUTH_CERT_INVALID);
        MUST(c.reject != EDS_CERT_OK);
        return 0;
    }
    MUST(c.reject == EDS_CERT_OK);
    MUST(inside(c.tbs, c.tbs_len, data, size) && (c.tbs_len > 0U));
    MUST(inside(c.serial, c.serial_len, data, size) && (c.serial_len >= 1U) && (c.serial_len <= 20U));
    MUST(inside(c.issuer, c.issuer_len, data, size) && (c.issuer[0] == 0x30U));
    MUST(inside(c.subject, c.subject_len, data, size) && (c.subject[0] == 0x30U));
    MUST(inside(c.pubkey, 65U, data, size) && (c.pubkey[0] == 0x04U));
    if (c.has_role) {
        MUST(inside(c.role, c.role_len, data, size));
        MUST((c.role_len >= 1U) && (c.role_len <= EDS_CERT_ROLE_MAX_LEN));
    } else {
        MUST((c.role == NULL) && (c.role_len == 0U));
    }
    MUST((c.not_before.month >= 1U) && (c.not_before.month <= 12U) && (c.not_before.day >= 1U) &&
         (c.not_before.day <= 31U) && (c.not_before.hour <= 23U) && (c.not_before.minute <= 59U) &&
         (c.not_before.second <= 59U));
    MUST((c.not_after.month >= 1U) && (c.not_after.month <= 12U));
    MUST(size <= EDS_CERT_MAX_DER_LEN);
    MUST(eds_cert_verify(&c, k_root) == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID);
    MUST(c.reject == EDS_CERT_REJ_SIGNATURE);
    return 0;
}
