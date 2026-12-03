// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_services/service_0x29.c
 *
 * PURPOSE: SID 0x29 Authentication, APCE unidirectional (PKI certificate
 *          exchange, ECDSA P-256) — EDS#52, PR A3. See core/eds_auth.h for
 *          the scope, the state rules and how a role grants access.
 *
 * MESSAGES (ISO 14229-1:2026 Tables 64-83; length fields 2 bytes, MSB first):
 *   29 00                                  -> 69 00 10
 *   29 01 CC Lcert cert Lch [challengeC]   -> 69 01 11 0020 challengeS 0000
 *   29 03 Lpown proof Lepk [ephemeralKeyC] -> 69 03 12 0000
 *   29 08                                  -> 69 08 02
 *   CC must be 0x00 and Lepk 0x0000 (no secured communication): else 0x5C.
 *   The proof is raw ECDSA-P256 r || s (64 bytes) over
 *   SHA-256(challengeS || challengeC), challengeC only if the tester sent one.
 *
 * NRC ORDER (§5.1): 0x13 (minimum, then total length) -> 0x24 (sequence) ->
 *   0x22 (no configuration, no provider) / 0x37 (attempt delay) -> data:
 *   0x5C, 0x31, 0x54, 0x52, 0x51, 0x55, 0x59 for 0x01; 0x5C, 0x58 for 0x03.
 *   The failure that reaches the attempt limit answers 0x36, as in 0x27.
 *
 * MEMORY: static state only, sized by EDS_AUTH_MAX_SOURCES; no allocation.
 *   The certificate is parsed in the request buffer and only its 65-byte
 *   public key is kept until the proof.
 *
 * TRACEABILITY: EDS#52 (A3)
 * =============================================================================
 */

#include "services.h"
#include "uds_types.h"

#if EDS_AUTH_ENABLED

#include <string.h>

#include "uds_server.h"
#include "uds_security.h"
#include "eds_auth.h"
#include "eds_auth_cert.h"
#include "eds_auth_crypto.h"

#define SVC29_SUBFN_MASK      (0x7FU)
#define SVC29_LEN_SHORT       (2U)  /* 29 sf                          */
#define SVC29_LEN_01_MIN      (7U)  /* 29 01 CC Lcert(2) Lch(2)        */
#define SVC29_LEN_03_MIN      (6U)  /* 29 03 Lpown(2) Lepk(2)          */
#define SVC29_RESP_01_LEN     (39U) /* 69 01 11 Lch(2) challengeS Lepk(2) */

#if (SVC29_RESP_01_LEN != (7U + EDS_AUTH_CHALLENGE_LEN))
#error "SVC29_RESP_01_LEN must be 7 + EDS_AUTH_CHALLENGE_LEN"
#endif

typedef struct {
    /* Completed authentication. */
    uint8_t  level;                                  /* 0 = not authenticated */
    /* A certificate verified, waiting for its proof (0x01 -> 0x03). */
    bool     pending;
    uint8_t  pending_level;
    uint8_t  pubkey[EDS_AUTH_P256_PUBKEY_LEN];
    uint8_t  challenge[EDS_AUTH_CHALLENGE_LEN + EDS_AUTH_CLIENT_CHALLENGE_MAX];
    uint8_t  challenge_len;                          /* server + client bytes */
    /* Inactivity: runs while level != 0 or pending. */
    uint32_t idle_ms;
} auth_src_t;

static const eds_auth_cfg_t *s_cfg;
static auth_src_t            s_src[EDS_AUTH_MAX_SOURCES];

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8U) | (uint16_t)p[1]);
}

static void src_clear(auth_src_t *s)
{
    (void)memset(s, 0, sizeof(*s));
}

static void pending_clear(auth_src_t *s)
{
    s->pending       = false;
    s->pending_level = (uint8_t)0U;
    s->challenge_len = (uint8_t)0U;
    (void)memset(s->pubkey, 0, sizeof(s->pubkey));
    (void)memset(s->challenge, 0, sizeof(s->challenge));
    if (s->level == (uint8_t)0U) {
        s->idle_ms = 0U;
    }
}

/* A refused certificate or proof: count it like a wrong 0x27 key. */
static uds_status_t count_failure(uds_server_ctx_t *ctx, uds_status_t refusal)
{
    if (uds_security_count_failed_attempt(ctx->cfg.security_ctx) ==
        UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED) {
        return UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED;   /* NRC 0x36 */
    }
    return refusal;
}

/* The role name (a C string) equals the certificate's role bytes. Compared
 * byte by byte: memcmp() is not for strings (MISRA 21.14, 21.16). */
static bool role_name_eq(const char *name, const uint8_t *role, size_t role_len)
{
    size_t k  = 0U;
    bool   eq = true;

    while (eq && (k < role_len)) {
        if ((name[k] == '\0') || ((uint8_t)name[k] != role[k])) {
            eq = false;
        } else {
            k++;
        }
    }
    return eq && (name[k] == '\0');
}

static uint8_t role_level(const uint8_t *role, size_t role_len)
{
    uint8_t i;

    for (i = (uint8_t)0U; i < s_cfg->role_count; i++) {
        if (role_name_eq(s_cfg->roles[i].name, role, role_len)) {
            return s_cfg->roles[i].level;
        }
    }
    return (uint8_t)0U;
}

/* 29 01 CC Lcert cert Lch [challengeClient] */
static uds_status_t svc29_verify_cert(uds_server_ctx_t    *ctx,
                                      const uds_msg_buf_t *req,
                                      uds_msg_buf_t       *resp,
                                      uint8_t              src)
{
    static eds_cert_t s_cert;   /* parse result; static: ~150 bytes, not on the stack */
    const uint8_t *d = req->data;
    uint16_t       len = req->length;
    uint16_t       lcert;
    uint16_t       lch;
    uint8_t        level;
    uds_status_t   st;
    auth_src_t    *s;

    if (len < (uint16_t)SVC29_LEN_01_MIN) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }
    lcert = be16(&d[3]);
    if ((uint32_t)len < ((uint32_t)SVC29_LEN_01_MIN + (uint32_t)lcert)) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }
    lch = be16(&d[5U + lcert]);
    if ((uint32_t)len != ((uint32_t)SVC29_LEN_01_MIN + (uint32_t)lcert + (uint32_t)lch)) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }

    if ((s_cfg == NULL) || (src >= (uint8_t)EDS_AUTH_MAX_SOURCES)) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;                  /* 0x22 */
    }
    if (uds_security_is_locked_out(ctx->cfg.security_ctx)) {
        return UDS_STATUS_ERR_SEC_DELAY_ACTIVE;                    /* 0x37 */
    }

    /* A new 0x01 replaces a pending one; a completed state stays until a
     * new proof completes (§5.1, re-authentication). */
    s = &s_src[src];
    pending_clear(s);

    if (d[2] != (uint8_t)0x00U) {
        return UDS_STATUS_ERR_AUTH_CONFIG;                         /* 0x5C */
    }
    if (lch > (uint16_t)EDS_AUTH_CLIENT_CHALLENGE_MAX) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;                /* 0x31 */
    }

    st = eds_cert_parse(&d[5], (size_t)lcert, s_cfg->role_oid, s_cfg->role_oid_len, &s_cert);
    if (st != UDS_STATUS_OK) {
        return count_failure(ctx, UDS_STATUS_ERR_AUTH_CERT_FORMAT); /* 0x54 */
    }
    if ((s_cfg->root_subject != NULL) &&
        ((s_cert.issuer_len != s_cfg->root_subject_len) ||
         (memcmp(s_cert.issuer, s_cfg->root_subject, s_cert.issuer_len) != 0))) {
        return count_failure(ctx, UDS_STATUS_ERR_AUTH_CERT_ISSUER); /* 0x52 */
    }
    st = eds_cert_verify(&s_cert, s_cfg->root_pubkey);
    if (st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID) {
        return count_failure(ctx, UDS_STATUS_ERR_AUTH_CERT_SIGNATURE); /* 0x51 */
    }
    if (st != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;                  /* provider: 0x22 */
    }
    level = s_cert.has_role ? role_level(s_cert.role, s_cert.role_len) : (uint8_t)0U;
    if (level == (uint8_t)0U) {
        return count_failure(ctx, UDS_STATUS_ERR_AUTH_CERT_ROLE);  /* 0x55 */
    }

    if (eds_auth_crypto_challenge(s->challenge, (uint8_t)EDS_AUTH_CHALLENGE_LEN) != UDS_STATUS_OK) {
        (void)memset(s->challenge, 0, sizeof(s->challenge));
        return UDS_STATUS_ERR_AUTH_CHALLENGE;                      /* 0x59 */
    }
    if (lch > (uint16_t)0U) {
        (void)memcpy(&s->challenge[EDS_AUTH_CHALLENGE_LEN], &d[7U + lcert], (size_t)lch);
    }
    (void)memcpy(s->pubkey, s_cert.pubkey, sizeof(s->pubkey));
    s->challenge_len = (uint8_t)((uint8_t)EDS_AUTH_CHALLENGE_LEN + (uint8_t)lch);
    s->pending_level = level;
    s->pending       = true;
    s->idle_ms       = EDS_AUTH_TIMEOUT_MS;

    resp->data[0] = (uint8_t)(UDS_SID_AUTHENTICATION + UDS_SID_POSITIVE_RESPONSE_OFFSET);
    resp->data[1] = (uint8_t)EDS_AUTH_SF_VERIFY_CERT_UNIDIR;
    resp->data[2] = (uint8_t)EDS_AUTH_RV_CERT_VERIFIED_POWN;
    resp->data[3] = (uint8_t)0x00U;
    resp->data[4] = (uint8_t)EDS_AUTH_CHALLENGE_LEN;
    (void)memcpy(&resp->data[5], s->challenge, (size_t)EDS_AUTH_CHALLENGE_LEN);
    resp->data[5U + EDS_AUTH_CHALLENGE_LEN] = (uint8_t)0x00U;   /* Lepk = 0 */
    resp->data[6U + EDS_AUTH_CHALLENGE_LEN] = (uint8_t)0x00U;
    resp->length  = (uint16_t)SVC29_RESP_01_LEN;
    return UDS_STATUS_OK;
}

/* 29 03 Lpown proof Lepk [ephemeralKeyClient] */
static uds_status_t svc29_proof(uds_server_ctx_t    *ctx,
                                const uds_msg_buf_t *req,
                                uds_msg_buf_t       *resp,
                                uint8_t              src)
{
    const uint8_t *d = req->data;
    uint16_t       len = req->length;
    uint16_t       lp;
    uint16_t       le;
    uint8_t        digest[EDS_AUTH_SHA256_LEN];
    uds_status_t   st;
    auth_src_t    *s;

    if (len < (uint16_t)SVC29_LEN_03_MIN) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }
    lp = be16(&d[2]);
    if ((uint32_t)len < ((uint32_t)SVC29_LEN_03_MIN + (uint32_t)lp)) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }
    le = be16(&d[4U + lp]);
    if ((uint32_t)len != ((uint32_t)SVC29_LEN_03_MIN + (uint32_t)lp + (uint32_t)le)) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }

    if ((s_cfg == NULL) || (src >= (uint8_t)EDS_AUTH_MAX_SOURCES) || !s_src[src].pending) {
        return UDS_STATUS_ERR_REQUEST_SEQUENCE;                    /* 0x24 */
    }
    s = &s_src[src];

    /* Whatever happens next, this challenge is used up: a second proof for
     * it (a replay) finds no pending certificate and answers 0x24. */
    if (uds_security_is_locked_out(ctx->cfg.security_ctx)) {
        pending_clear(s);
        return UDS_STATUS_ERR_SEC_DELAY_ACTIVE;                    /* 0x37 */
    }
    if (le != (uint16_t)0U) {
        pending_clear(s);
        return UDS_STATUS_ERR_AUTH_CONFIG;                         /* 0x5C */
    }
    if (lp != (uint16_t)EDS_AUTH_PROOF_LEN) {
        pending_clear(s);
        return count_failure(ctx, UDS_STATUS_ERR_AUTH_PROOF);      /* 0x58 */
    }

    (void)eds_auth_crypto_sha256(s->challenge, (size_t)s->challenge_len, digest);
    st = eds_auth_crypto_verify_p256(s->pubkey, sizeof(s->pubkey), digest,
                                     &d[4], (size_t)EDS_AUTH_PROOF_LEN);
    if (st != UDS_STATUS_OK) {
        pending_clear(s);
        if (st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID) {
            return count_failure(ctx, UDS_STATUS_ERR_AUTH_PROOF);  /* 0x58 */
        }
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;                  /* provider: 0x22 */
    }

    s->level   = s->pending_level;
    s->idle_ms = EDS_AUTH_TIMEOUT_MS;
    pending_clear(s);
    uds_security_clear_failed_attempts(ctx->cfg.security_ctx);

    resp->data[0] = (uint8_t)(UDS_SID_AUTHENTICATION + UDS_SID_POSITIVE_RESPONSE_OFFSET);
    resp->data[1] = (uint8_t)EDS_AUTH_SF_PROOF_OF_OWNERSHIP;
    resp->data[2] = (uint8_t)EDS_AUTH_RV_OWNERSHIP_VERIFIED;
    resp->data[3] = (uint8_t)0x00U;   /* Lski = 0: no session key */
    resp->data[4] = (uint8_t)0x00U;
    resp->length  = (uint16_t)5U;
    return UDS_STATUS_OK;
}

uds_status_t uds_service_0x29_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uint8_t sf;
    uint8_t src;

    if ((ctx == NULL) || (req == NULL) || (resp == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (req->length < (uint16_t)SVC29_LEN_SHORT) {
        return UDS_STATUS_ERR_INVALID_PARAM;                       /* 0x13 */
    }

    sf  = (uint8_t)(req->data[1] & (uint8_t)SVC29_SUBFN_MASK);
    src = uds_server_request_src(ctx);

    switch (sf) {
        case EDS_AUTH_SF_DEAUTHENTICATE:
            if (req->length != (uint16_t)SVC29_LEN_SHORT) {
                return UDS_STATUS_ERR_INVALID_PARAM;
            }
            if (src < (uint8_t)EDS_AUTH_MAX_SOURCES) {
                src_clear(&s_src[src]);
            }
            resp->data[0] = (uint8_t)(UDS_SID_AUTHENTICATION + UDS_SID_POSITIVE_RESPONSE_OFFSET);
            resp->data[1] = sf;
            resp->data[2] = (uint8_t)EDS_AUTH_RV_DEAUTHENTICATED;
            resp->length  = (uint16_t)3U;
            return UDS_STATUS_OK;

        case EDS_AUTH_SF_AUTH_CONFIGURATION:
            if (req->length != (uint16_t)SVC29_LEN_SHORT) {
                return UDS_STATUS_ERR_INVALID_PARAM;
            }
            resp->data[0] = (uint8_t)(UDS_SID_AUTHENTICATION + UDS_SID_POSITIVE_RESPONSE_OFFSET);
            resp->data[1] = sf;
            resp->data[2] = (uint8_t)EDS_AUTH_RV_CONFIG_APCE;
            resp->length  = (uint16_t)3U;
            return UDS_STATUS_OK;

        case EDS_AUTH_SF_VERIFY_CERT_UNIDIR:
            return svc29_verify_cert(ctx, req, resp, src);

        case EDS_AUTH_SF_PROOF_OF_OWNERSHIP:
            return svc29_proof(ctx, req, resp, src);

        default:
            return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;             /* 0x12 */
    }
}

/* --------------------------------------------------------------------------
 * State API (core/eds_auth.h)
 * -------------------------------------------------------------------------- */

uds_status_t eds_auth_configure(const eds_auth_cfg_t *cfg)
{
    uint8_t i;

    if ((cfg == NULL) || (cfg->root_pubkey == NULL) || (cfg->role_oid == NULL) ||
        (cfg->roles == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if ((cfg->root_pubkey[0] != (uint8_t)EDS_AUTH_SEC1_UNCOMPRESSED) ||
        (cfg->role_oid_len == 0U) || (cfg->role_oid_len > (size_t)EDS_CERT_OID_MAX_LEN) ||
        (cfg->role_count == (uint8_t)0U) ||
        ((cfg->root_subject == NULL) && (cfg->root_subject_len != 0U)) ||
        ((cfg->root_subject != NULL) && (cfg->root_subject_len == 0U))) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    for (i = (uint8_t)0U; i < cfg->role_count; i++) {
        size_t n = (cfg->roles[i].name != NULL) ? strlen(cfg->roles[i].name) : 0U;
        uint8_t lv = cfg->roles[i].level;
        if ((n == 0U) || (n > (size_t)EDS_CERT_ROLE_MAX_LEN) ||
            (lv == (uint8_t)0U) || ((lv & (uint8_t)0x01U) == (uint8_t)0U)) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        }
    }

    s_cfg = cfg;
    eds_auth_end_all();
    return UDS_STATUS_OK;
}

uint8_t eds_auth_level(uint8_t src)
{
    return (src < (uint8_t)EDS_AUTH_MAX_SOURCES) ? s_src[src].level : (uint8_t)0U;
}

bool eds_auth_is_authenticated(uint8_t src)
{
    return eds_auth_level(src) != (uint8_t)0U;
}

void eds_auth_on_request(uint8_t src)
{
    if ((src < (uint8_t)EDS_AUTH_MAX_SOURCES) &&
        ((s_src[src].level != (uint8_t)0U) || s_src[src].pending)) {
        s_src[src].idle_ms = EDS_AUTH_TIMEOUT_MS;
    }
}

void eds_auth_end(uint8_t src)
{
    if (src < (uint8_t)EDS_AUTH_MAX_SOURCES) {
        src_clear(&s_src[src]);
    }
}

void eds_auth_end_all(void)
{
    uint8_t i;

    for (i = (uint8_t)0U; i < (uint8_t)EDS_AUTH_MAX_SOURCES; i++) {
        src_clear(&s_src[i]);
    }
}

void eds_auth_tick_1ms(void)
{
    uint8_t i;

    for (i = (uint8_t)0U; i < (uint8_t)EDS_AUTH_MAX_SOURCES; i++) {
        if (s_src[i].idle_ms > 0U) {
            s_src[i].idle_ms--;
            if (s_src[i].idle_ms == 0U) {
                src_clear(&s_src[i]);
            }
        }
    }
}

#if defined(EDS_TEST_HOOKS)
void eds_auth_reset(void)
{
    s_cfg = NULL;
    eds_auth_end_all();
}
#endif

#endif /* EDS_AUTH_ENABLED */
