// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_auth_cert.c
 *
 * PURPOSE: Bounded X.509 DER parser for the SID 0x29 certificate profile and
 *          the one-level chain check (EDS#52, PR A2). See the header for the
 *          profile.
 *
 * HOW IT STAYS BOUNDED:
 *   - The certificate is at most EDS_CERT_MAX_DER_LEN bytes, so a DER length
 *     has at most two octets; longer length forms are refused.
 *   - A cursor is (buffer, pos, end) with pos <= end <= the enclosing
 *     element's end. der_take() reads one TLV and refuses it unless its whole
 *     content fits between pos and end. Every nested element gets a cursor
 *     limited to its parent's content, so no read can leave the certificate.
 *   - The nesting depth is fixed by the profile (at most 6 levels), and each
 *     level is a separate step in straight-line code: no recursion. The one
 *     loop over a variable count (extensions) is limited to
 *     EDS_CERT_MAX_EXTENSIONS and, inside it, the duplicate check to the
 *     extensions already seen.
 *   - Nothing is copied except the 64-byte signature.
 *
 * TRACEABILITY: EDS#52 (A2)
 * =============================================================================
 */

#include "eds_auth_cert.h"

#include <string.h>

/* --------------------------------------------------------------------------
 * DER tags used by the profile
 * -------------------------------------------------------------------------- */
#define DER_BOOLEAN       (0x01U)
#define DER_INTEGER       (0x02U)
#define DER_BIT_STRING    (0x03U)
#define DER_OCTET_STRING  (0x04U)
#define DER_OID           (0x06U)
#define DER_UTF8STRING    (0x0CU)
#define DER_UTCTIME       (0x17U)
#define DER_GENTIME       (0x18U)
#define DER_SEQUENCE      (0x30U)
#define DER_CTX0_EXPLICIT (0xA0U)   /* [0] version     */
#define DER_CTX1_IMPLICIT (0x81U)   /* [1] issuerUID   */
#define DER_CTX2_IMPLICIT (0x82U)   /* [2] subjectUID  */
#define DER_CTX1_CONS     (0xA1U)
#define DER_CTX2_CONS     (0xA2U)
#define DER_CTX3_EXPLICIT (0xA3U)   /* [3] extensions  */

#define P256_COORD_LEN    (32U)

/* --------------------------------------------------------------------------
 * Cursor
 * -------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *buf;
    size_t         pos;
    size_t         end;
} der_cur_t;

/** A TLV's content as (start, len) within the certificate buffer. */
typedef struct {
    size_t start;
    size_t len;
} der_span_t;

/**
 * @brief Read one TLV with the expected tag. On success *out is its content
 *        and the cursor moves past it. On failure the cursor does not move.
 */
static bool der_take(der_cur_t *c, uint8_t tag, der_span_t *out)
{
    bool ok = false;
    size_t avail;
    size_t hdr = 0U;
    size_t len = 0U;

    if (c->pos <= c->end) {
        avail = c->end - c->pos;
        if ((avail >= 2U) && (c->buf[c->pos] == tag)) {
            uint8_t l0 = c->buf[c->pos + 1U];
            if (l0 < 0x80U) {
                len = (size_t)l0;
                hdr = 2U;
            } else if ((l0 == 0x81U) && (avail >= 3U)) {
                len = (size_t)c->buf[c->pos + 2U];
                hdr = (len >= 0x80U) ? 3U : 0U;            /* minimal form */
            } else if ((l0 == 0x82U) && (avail >= 4U)) {
                len = ((size_t)c->buf[c->pos + 2U] << 8U) | (size_t)c->buf[c->pos + 3U];
                hdr = (len >= 0x100U) ? 4U : 0U;           /* minimal form */
            } else {
                hdr = 0U;  /* indefinite (0x80), >2 length octets, or truncated */
            }
            if ((hdr != 0U) && (len <= (avail - hdr))) {
                out->start = c->pos + hdr;
                out->len = len;
                c->pos = out->start + len;
                ok = true;
            }
        }
    }
    return ok;
}

/** @brief True if the next byte is the given tag. */
static bool der_peek(const der_cur_t *c, uint8_t tag)
{
    return (c->pos < c->end) && (c->buf[c->pos] == tag);
}

/** @brief A cursor over a span's content. */
static der_cur_t der_sub(const der_cur_t *parent, const der_span_t *span)
{
    der_cur_t c;

    c.buf = parent->buf;
    c.pos = span->start;
    c.end = span->start + span->len;
    return c;
}

/** @brief True if the cursor has consumed all of its element. */
static bool der_done(const der_cur_t *c)
{
    return c->pos == c->end;
}

/** @brief True if a span's content equals the given bytes. */
static bool span_equals(const der_cur_t *c, const der_span_t *s,
                        const uint8_t *bytes, size_t n)
{
    return (s->len == n) && (memcmp(&c->buf[s->start], bytes, n) == 0);
}

/* --------------------------------------------------------------------------
 * Elements
 * -------------------------------------------------------------------------- */

/** @brief AlgorithmIdentifier that must be ecdsa-with-SHA256, no parameters. */
static eds_cert_reject_t take_sig_alg(der_cur_t *c)
{
    static const uint8_t k_oid_ecdsa_sha256[8] = {      /* 1.2.840.10045.4.3.2 */
        0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x02U };
    eds_cert_reject_t rej = EDS_CERT_OK;
    der_span_t seq;
    der_span_t oid;

    if (!der_take(c, DER_SEQUENCE, &seq)) {
        rej = EDS_CERT_REJ_DER;
    } else {
        der_cur_t s = der_sub(c, &seq);
        if (!der_take(&s, DER_OID, &oid)) {
            rej = EDS_CERT_REJ_DER;
        } else if (!span_equals(&s, &oid, k_oid_ecdsa_sha256, sizeof(k_oid_ecdsa_sha256))) {
            rej = EDS_CERT_REJ_SIG_ALG;
        } else if (!der_done(&s)) {
            rej = EDS_CERT_REJ_SIG_ALG;   /* parameters must be absent (RFC 5758) */
        } else {
            rej = EDS_CERT_OK;
        }
    }
    return rej;
}

/**
 * @brief A DER INTEGER that must be positive and minimally encoded. Returns
 *        the value bytes without a leading 0x00 sign octet.
 */
static bool take_positive_int(der_cur_t *c, der_span_t *value)
{
    bool ok = false;
    der_span_t in;

    if (der_take(c, DER_INTEGER, &in) && (in.len > 0U)) {
        uint8_t b0 = c->buf[in.start];
        if ((b0 & 0x80U) != 0U) {
            ok = false;                                     /* negative */
        } else if (b0 == 0x00U) {
            if ((in.len > 1U) && ((c->buf[in.start + 1U] & 0x80U) != 0U)) {
                value->start = in.start + 1U;               /* sign octet */
                value->len = in.len - 1U;
                ok = true;
            }                       /* else: zero, or a non-minimal 00 prefix */
        } else {
            *value = in;
            ok = true;
        }
    }
    return ok;
}

static bool two_digits(const uint8_t *p, uint8_t *out)
{
    bool ok = false;

    if ((p[0] >= (uint8_t)'0') && (p[0] <= (uint8_t)'9') &&
        (p[1] >= (uint8_t)'0') && (p[1] <= (uint8_t)'9')) {
        *out = (uint8_t)(((p[0] - (uint8_t)'0') * 10U) + (p[1] - (uint8_t)'0'));
        ok = true;
    }
    return ok;
}

/** @brief UTCTime YYMMDDHHMMSSZ or GeneralizedTime YYYYMMDDHHMMSSZ. */
static bool take_time(der_cur_t *c, eds_cert_time_t *t)
{
    bool ok = false;
    der_span_t s;
    const uint8_t *p = NULL;
    uint8_t yy_hi = 0U;
    uint8_t yy_lo = 0U;

    if (der_peek(c, DER_UTCTIME)) {
        if (der_take(c, DER_UTCTIME, &s) && (s.len == 13U)) {
            p = &c->buf[s.start];
            if (two_digits(p, &yy_lo)) {
                yy_hi = (yy_lo < 50U) ? 20U : 19U;          /* RFC 5280 4.1.2.5.1 */
                p = &c->buf[s.start + 2U];
                ok = true;
            }
        }
    } else if (der_take(c, DER_GENTIME, &s) && (s.len == 15U)) {
        p = &c->buf[s.start];
        if (two_digits(p, &yy_hi) && two_digits(&p[2], &yy_lo)) {
            p = &c->buf[s.start + 4U];
            ok = true;
        }
    } else {
        ok = false;
    }

    if (ok) {
        /* p -> MMDDHHMMSSZ */
        ok = two_digits(&p[0], &t->month) && two_digits(&p[2], &t->day) &&
             two_digits(&p[4], &t->hour) && two_digits(&p[6], &t->minute) &&
             two_digits(&p[8], &t->second) && (p[10] == (uint8_t)'Z') &&
             (t->month >= 1U) && (t->month <= 12U) && (t->day >= 1U) &&
             (t->day <= 31U) && (t->hour <= 23U) && (t->minute <= 59U) &&
             (t->second <= 59U);
        t->year = (uint16_t)(((uint16_t)yy_hi * 100U) + (uint16_t)yy_lo);
    }
    return ok;
}

/** @brief SubjectPublicKeyInfo: id-ecPublicKey, prime256v1, uncompressed. */
static eds_cert_reject_t take_spki(der_cur_t *c, eds_cert_t *out)
{
    static const uint8_t k_oid_ec_pubkey[7] = {         /* 1.2.840.10045.2.1   */
        0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x02U, 0x01U };
    static const uint8_t k_oid_prime256v1[8] = {        /* 1.2.840.10045.3.1.7 */
        0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x03U, 0x01U, 0x07U };
    eds_cert_reject_t rej = EDS_CERT_OK;
    der_span_t spki;
    der_span_t alg;
    der_span_t oid;
    der_span_t curve;
    der_span_t bits;

    if (!der_take(c, DER_SEQUENCE, &spki)) {
        rej = EDS_CERT_REJ_DER;
    } else {
        der_cur_t s = der_sub(c, &spki);
        if (!der_take(&s, DER_SEQUENCE, &alg)) {
            rej = EDS_CERT_REJ_DER;
        } else {
            der_cur_t a = der_sub(&s, &alg);
            if (!der_take(&a, DER_OID, &oid)) {
                rej = EDS_CERT_REJ_DER;
            } else if (!span_equals(&a, &oid, k_oid_ec_pubkey, sizeof(k_oid_ec_pubkey))) {
                rej = EDS_CERT_REJ_KEY_ALG;
            } else if (!der_take(&a, DER_OID, &curve)) {
                rej = EDS_CERT_REJ_CURVE;   /* named curve required */
            } else if (!span_equals(&a, &curve, k_oid_prime256v1, sizeof(k_oid_prime256v1)) ||
                       !der_done(&a)) {
                rej = EDS_CERT_REJ_CURVE;
            } else {
                rej = EDS_CERT_OK;
            }
        }
        if (rej == EDS_CERT_OK) {
            if (!der_take(&s, DER_BIT_STRING, &bits) || !der_done(&s)) {
                rej = EDS_CERT_REJ_DER;
            } else if ((bits.len != (1U + EDS_AUTH_P256_PUBKEY_LEN)) ||
                       (s.buf[bits.start] != 0x00U) ||
                       (s.buf[bits.start + 1U] != (uint8_t)EDS_AUTH_SEC1_UNCOMPRESSED)) {
                rej = EDS_CERT_REJ_KEY_FORMAT;
            } else {
                out->pubkey = &s.buf[bits.start + 1U];
            }
        }
    }
    return rej;
}

/** @brief keyUsage extnValue: BIT STRING with digitalSignature (bit 0). */
static eds_cert_reject_t check_key_usage(const der_cur_t *c, const der_span_t *val)
{
    eds_cert_reject_t rej = EDS_CERT_REJ_EXTENSION;
    der_cur_t v = der_sub(c, val);
    der_span_t bits;

    if (der_take(&v, DER_BIT_STRING, &bits) && der_done(&v) &&
        (bits.len >= 2U) && (bits.len <= 3U) && (v.buf[bits.start] <= 7U)) {
        rej = ((v.buf[bits.start + 1U] & 0x80U) != 0U) ? EDS_CERT_OK : EDS_CERT_REJ_KEY_USAGE;
    }
    return rej;
}

/** @brief basicConstraints extnValue: must not assert cA. */
static eds_cert_reject_t check_basic_constraints(const der_cur_t *c, const der_span_t *val)
{
    eds_cert_reject_t rej = EDS_CERT_REJ_EXTENSION;
    der_cur_t v = der_sub(c, val);
    der_span_t seq;
    der_span_t ca;

    if (der_take(&v, DER_SEQUENCE, &seq) && der_done(&v)) {
        der_cur_t s = der_sub(&v, &seq);
        if (der_done(&s)) {
            rej = EDS_CERT_OK;                         /* cA DEFAULT FALSE */
        } else if (der_take(&s, DER_BOOLEAN, &ca) && (ca.len == 1U) &&
                   (s.buf[ca.start] == 0xFFU)) {
            rej = EDS_CERT_REJ_CA;                     /* DER: present = TRUE */
        } else {
            rej = EDS_CERT_REJ_EXTENSION;
        }
    }
    return rej;
}

/** @brief Role extnValue: one UTF8String, 1..EDS_CERT_ROLE_MAX_LEN bytes. */
static eds_cert_reject_t take_role(const der_cur_t *c, const der_span_t *val, eds_cert_t *out)
{
    eds_cert_reject_t rej = EDS_CERT_REJ_ROLE;
    der_cur_t v = der_sub(c, val);
    der_span_t str;

    if (der_take(&v, DER_UTF8STRING, &str) && der_done(&v) &&
        (str.len >= 1U) && (str.len <= EDS_CERT_ROLE_MAX_LEN)) {
        out->has_role = true;
        out->role = &v.buf[str.start];
        out->role_len = str.len;
        rej = EDS_CERT_OK;
    }
    return rej;
}

/** @brief [3] EXPLICIT Extensions. */
static eds_cert_reject_t take_extensions(der_cur_t *c, const uint8_t *role_oid,
                                         size_t role_oid_len, eds_cert_t *out)
{
    static const uint8_t k_oid_key_usage[3] = {         /* 2.5.29.15           */
        0x55U, 0x1DU, 0x0FU };
    static const uint8_t k_oid_basic_constraints[3] = { /* 2.5.29.19           */
        0x55U, 0x1DU, 0x13U };
    eds_cert_reject_t rej = EDS_CERT_OK;
    der_span_t wrap;
    der_span_t list;
    der_span_t seen[EDS_CERT_MAX_EXTENSIONS];
    size_t n = 0U;

    if (!der_take(c, DER_CTX3_EXPLICIT, &wrap)) {
        rej = EDS_CERT_REJ_DER;
    } else {
        der_cur_t w = der_sub(c, &wrap);
        if (!der_take(&w, DER_SEQUENCE, &list) || !der_done(&w) || (list.len == 0U)) {
            rej = EDS_CERT_REJ_EXTENSION;
        } else {
            der_cur_t l = der_sub(&w, &list);
            while ((rej == EDS_CERT_OK) && !der_done(&l)) {
                der_span_t ext;
                der_span_t oid;
                der_span_t crit;
                der_span_t val;
                bool critical = false;
                size_t i;

                if (n >= EDS_CERT_MAX_EXTENSIONS) {
                    rej = EDS_CERT_REJ_EXTENSION;
                } else if (!der_take(&l, DER_SEQUENCE, &ext)) {
                    rej = EDS_CERT_REJ_EXTENSION;
                } else {
                    der_cur_t e = der_sub(&l, &ext);
                    if (!der_take(&e, DER_OID, &oid) || (oid.len == 0U)) {
                        rej = EDS_CERT_REJ_EXTENSION;
                    } else if (der_peek(&e, DER_BOOLEAN)) {
                        /* DER: critical is present only when TRUE (0xFF). */
                        if (der_take(&e, DER_BOOLEAN, &crit) && (crit.len == 1U) &&
                            (e.buf[crit.start] == 0xFFU)) {
                            critical = true;
                        } else {
                            rej = EDS_CERT_REJ_EXTENSION;
                        }
                    } else {
                        critical = false;
                    }
                    if ((rej == EDS_CERT_OK) &&
                        (!der_take(&e, DER_OCTET_STRING, &val) || !der_done(&e))) {
                        rej = EDS_CERT_REJ_EXTENSION;
                    }
                    for (i = 0U; (rej == EDS_CERT_OK) && (i < n); i++) {
                        if ((seen[i].len == oid.len) &&
                            (memcmp(&l.buf[seen[i].start], &l.buf[oid.start], oid.len) == 0)) {
                            rej = EDS_CERT_REJ_EXT_DUPLICATE;
                        }
                    }
                    if (rej == EDS_CERT_OK) {
                        seen[n] = oid;
                        n++;
                        if (span_equals(&l, &oid, role_oid, role_oid_len)) {
                            rej = take_role(&l, &val, out);
                        } else if (span_equals(&l, &oid, k_oid_key_usage, sizeof(k_oid_key_usage))) {
                            rej = check_key_usage(&l, &val);
                        } else if (span_equals(&l, &oid, k_oid_basic_constraints,
                                               sizeof(k_oid_basic_constraints))) {
                            rej = check_basic_constraints(&l, &val);
                        } else if (critical) {
                            rej = EDS_CERT_REJ_EXT_CRITICAL;
                        } else {
                            rej = EDS_CERT_OK;   /* non-critical, outside the profile */
                        }
                    }
                }
            }
        }
    }
    return rej;
}

/** @brief TBSCertificate content. */
static eds_cert_reject_t take_tbs(der_cur_t *t, const uint8_t *role_oid, size_t role_oid_len,
                                  eds_cert_t *out)
{
    eds_cert_reject_t rej = EDS_CERT_OK;
    der_span_t sp;
    der_span_t serial;

    /* version [0] EXPLICIT INTEGER 2 (v3) */
    if (!der_take(t, DER_CTX0_EXPLICIT, &sp)) {
        rej = EDS_CERT_REJ_VERSION;
    } else {
        der_cur_t v = der_sub(t, &sp);
        der_span_t ver;
        if (!der_take(&v, DER_INTEGER, &ver) || !der_done(&v) || (ver.len != 1U) ||
            (v.buf[ver.start] != 0x02U)) {
            rej = EDS_CERT_REJ_VERSION;
        }
    }
    /* serialNumber: positive, minimal, value 1..20 bytes */
    if (rej == EDS_CERT_OK) {
        if (!take_positive_int(t, &serial) || (serial.len > 20U)) {
            rej = EDS_CERT_REJ_SERIAL;
        } else {
            out->serial = &t->buf[serial.start];
            out->serial_len = serial.len;
        }
    }
    if (rej == EDS_CERT_OK) {
        rej = take_sig_alg(t);
    }
    /* issuer: opaque Name */
    if (rej == EDS_CERT_OK) {
        size_t at = t->pos;
        if (!der_take(t, DER_SEQUENCE, &sp)) {
            rej = EDS_CERT_REJ_NAME;
        } else {
            out->issuer = &t->buf[at];
            out->issuer_len = t->pos - at;
        }
    }
    /* validity: parsed, not checked */
    if (rej == EDS_CERT_OK) {
        if (!der_take(t, DER_SEQUENCE, &sp)) {
            rej = EDS_CERT_REJ_TIME;
        } else {
            der_cur_t v = der_sub(t, &sp);
            if (!take_time(&v, &out->not_before) || !take_time(&v, &out->not_after) ||
                !der_done(&v)) {
                rej = EDS_CERT_REJ_TIME;
            }
        }
    }
    /* subject: opaque Name */
    if (rej == EDS_CERT_OK) {
        size_t at = t->pos;
        if (!der_take(t, DER_SEQUENCE, &sp)) {
            rej = EDS_CERT_REJ_NAME;
        } else {
            out->subject = &t->buf[at];
            out->subject_len = t->pos - at;
        }
    }
    if (rej == EDS_CERT_OK) {
        rej = take_spki(t, out);
    }
    /* no unique IDs (primitive or constructed form) */
    if ((rej == EDS_CERT_OK) &&
        (der_peek(t, DER_CTX1_IMPLICIT) || der_peek(t, DER_CTX2_IMPLICIT) ||
         der_peek(t, DER_CTX1_CONS) || der_peek(t, DER_CTX2_CONS))) {
        rej = EDS_CERT_REJ_UNIQUE_ID;
    }
    /* extensions (optional) */
    if ((rej == EDS_CERT_OK) && der_peek(t, DER_CTX3_EXPLICIT)) {
        rej = take_extensions(t, role_oid, role_oid_len, out);
    }
    if ((rej == EDS_CERT_OK) && !der_done(t)) {
        rej = EDS_CERT_REJ_TRAILING;
    }
    return rej;
}

/**
 * @brief signatureValue BIT STRING -> raw r || s.
 * ECDSA-Sig-Value ::= SEQUENCE { r INTEGER, s INTEGER }, each 1..32 bytes.
 */
static eds_cert_reject_t take_signature(der_cur_t *c, eds_cert_t *out)
{
    eds_cert_reject_t rej = EDS_CERT_REJ_SIG_FORMAT;
    der_span_t bits;
    der_span_t seq;
    der_span_t r;
    der_span_t s;

    if (!der_take(c, DER_BIT_STRING, &bits)) {
        rej = EDS_CERT_REJ_DER;
    } else if ((bits.len >= 1U) && (c->buf[bits.start] == 0x00U)) {
        der_span_t inner;
        der_cur_t b;
        inner.start = bits.start + 1U;
        inner.len = bits.len - 1U;
        b = der_sub(c, &inner);
        if (der_take(&b, DER_SEQUENCE, &seq) && der_done(&b)) {
            der_cur_t q = der_sub(&b, &seq);
            if (take_positive_int(&q, &r) && take_positive_int(&q, &s) && der_done(&q) &&
                (r.len <= P256_COORD_LEN) && (s.len <= P256_COORD_LEN)) {
                (void)memset(out->sig, 0, sizeof(out->sig));
                (void)memcpy(&out->sig[P256_COORD_LEN - r.len], &q.buf[r.start], r.len);
                (void)memcpy(&out->sig[(2U * P256_COORD_LEN) - s.len], &q.buf[s.start], s.len);
                rej = EDS_CERT_OK;
            }
        }
    } else {
        rej = EDS_CERT_REJ_SIG_FORMAT;   /* unused-bits octet must be 0 */
    }
    return rej;
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

uds_status_t eds_cert_parse(const uint8_t *der, size_t der_len,
                            const uint8_t *role_oid, size_t role_oid_len,
                            eds_cert_t *out)
{
    uds_status_t st = UDS_STATUS_OK;
    eds_cert_reject_t rej = EDS_CERT_OK;
    der_cur_t top;
    der_span_t cert;
    der_span_t tbs;

    if ((der == NULL) || (out == NULL) || (role_oid == NULL)) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if ((role_oid_len == 0U) || (role_oid_len > EDS_CERT_OID_MAX_LEN)) {
        st = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        (void)memset(out, 0, sizeof(*out));
        top.buf = der;
        top.pos = 0U;
        top.end = der_len;

        if (der_len > EDS_CERT_MAX_DER_LEN) {
            rej = EDS_CERT_REJ_TOO_LARGE;
        } else if (!der_take(&top, DER_SEQUENCE, &cert)) {
            rej = EDS_CERT_REJ_DER;
        } else if (!der_done(&top)) {
            rej = EDS_CERT_REJ_TRAILING;
        } else {
            der_cur_t c = der_sub(&top, &cert);
            size_t tbs_at = c.pos;
            if (!der_take(&c, DER_SEQUENCE, &tbs)) {
                rej = EDS_CERT_REJ_DER;
            } else {
                der_cur_t t = der_sub(&c, &tbs);
                out->tbs = &der[tbs_at];
                out->tbs_len = c.pos - tbs_at;
                rej = take_tbs(&t, role_oid, role_oid_len, out);
            }
            if (rej == EDS_CERT_OK) {
                rej = take_sig_alg(&c);
            }
            if (rej == EDS_CERT_OK) {
                rej = take_signature(&c, out);
            }
            if ((rej == EDS_CERT_OK) && !der_done(&c)) {
                rej = EDS_CERT_REJ_TRAILING;
            }
        }

        if (rej != EDS_CERT_OK) {
            (void)memset(out, 0, sizeof(*out));
            out->reject = rej;
            st = UDS_STATUS_ERR_AUTH_CERT_INVALID;
        }
    }
    return st;
}

uds_status_t eds_cert_verify(eds_cert_t *cert, const uint8_t *root_pub)
{
    uds_status_t st;
    uint8_t digest[EDS_AUTH_SHA256_LEN];

    if ((cert == NULL) || (root_pub == NULL)) {
        st = UDS_STATUS_ERR_NULL_PTR;
    } else if ((cert->reject != EDS_CERT_OK) || (cert->tbs == NULL)) {
        st = UDS_STATUS_ERR_AUTH_CERT_INVALID;
    } else {
        st = eds_auth_crypto_sha256(cert->tbs, cert->tbs_len, digest);
        if (st == UDS_STATUS_OK) {
            st = eds_auth_crypto_verify_p256(root_pub, (size_t)EDS_AUTH_P256_PUBKEY_LEN,
                                             digest, cert->sig, sizeof(cert->sig));
        }
        if (st == UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID) {
            cert->reject = EDS_CERT_REJ_SIGNATURE;
        }
    }
    return st;
}
