// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_auth_cert.h
 *
 * PURPOSE: Bounded X.509 DER parser and one-level chain check for the SID 0x29
 *          certificate profile (EDS#52, PR A2).
 *
 * THE PROFILE (scoping note ⬥2) — everything else is rejected:
 *   - X.509 v3, DER (definite lengths, minimal length and INTEGER encodings,
 *     no trailing bytes), at most EDS_CERT_MAX_DER_LEN bytes.
 *   - signature algorithm ecdsa-with-SHA256 (1.2.840.10045.4.3.2, no
 *     parameters), in the TBS and outside it (both must be exactly that, so
 *     they cannot differ).
 *   - subject key id-ecPublicKey on prime256v1, uncompressed point (65 bytes).
 *   - issuer and subject: kept as opaque bytes (the whole Name TLV); their
 *     contents are not interpreted.
 *   - validity: both dates parsed (UTCTime or GeneralizedTime, "Z" form) and
 *     returned. THEY ARE NOT CHECKED: the ECU has no trusted clock. A tester
 *     certificate stays usable after its notAfter date.
 *   - no issuerUniqueID / subjectUniqueID.
 *   - extensions: the role extension (OID passed by the caller) carries one
 *     DER UTF8String of 1..EDS_CERT_ROLE_MAX_LEN bytes. keyUsage, if present,
 *     must allow digitalSignature; basicConstraints, if present, must not say
 *     cA. Any other extension marked critical is rejected; a non-critical one
 *     is checked for form and ignored. An extension OID may appear once.
 *
 * CHAIN: one level. eds_cert_verify() checks the certificate's signature
 *   with the root public key the image carries (generated at build time from a
 *   PEM by scripts/gen_auth_root_key.py). No intermediate, no revocation.
 *
 * MEMORY: no allocation, no recursion. The parsed result points into the
 *   caller's buffer (which must outlive it); the signature is copied out as
 *   raw r || s. Every length is checked against the bytes that remain in the
 *   enclosing element before it is used.
 *
 * TRACEABILITY: EDS#52 (A2)
 * =============================================================================
 */

#ifndef EDS_AUTH_CERT_H
#define EDS_AUTH_CERT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "uds_types.h"
#include "eds_auth_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Largest certificate accepted, in bytes (lengths use at most 2 octets). */
#ifndef EDS_CERT_MAX_DER_LEN
#define EDS_CERT_MAX_DER_LEN      (1024U)
#endif

/** Longest role string, in bytes. */
#define EDS_CERT_ROLE_MAX_LEN     (32U)
/** Longest role OID (content bytes of the OBJECT IDENTIFIER). */
#define EDS_CERT_OID_MAX_LEN      (32U)
/** Most extensions in one certificate. */
#define EDS_CERT_MAX_EXTENSIONS   (16U)

/** Why a certificate was refused. */
typedef enum {
    EDS_CERT_OK = 0,
    EDS_CERT_REJ_TOO_LARGE,      /**< longer than EDS_CERT_MAX_DER_LEN            */
    EDS_CERT_REJ_DER,            /**< tag, length or truncation (not strict DER)   */
    EDS_CERT_REJ_TRAILING,       /**< bytes after an element that must be last     */
    EDS_CERT_REJ_VERSION,        /**< not X.509 v3                                 */
    EDS_CERT_REJ_SERIAL,         /**< serial not a positive, minimal 1..20-byte INTEGER */
    EDS_CERT_REJ_SIG_ALG,        /**< signature algorithm not ecdsa-with-SHA256    */
    EDS_CERT_REJ_NAME,           /**< issuer or subject is not a SEQUENCE          */
    EDS_CERT_REJ_TIME,           /**< validity not UTCTime/GeneralizedTime "Z"     */
    EDS_CERT_REJ_KEY_ALG,        /**< subject key not id-ecPublicKey               */
    EDS_CERT_REJ_CURVE,          /**< subject key not on prime256v1                */
    EDS_CERT_REJ_KEY_FORMAT,     /**< key not a 65-byte uncompressed point         */
    EDS_CERT_REJ_UNIQUE_ID,      /**< issuer/subjectUniqueID present               */
    EDS_CERT_REJ_EXTENSION,      /**< malformed extension, or too many             */
    EDS_CERT_REJ_EXT_DUPLICATE,  /**< an extension OID appears twice               */
    EDS_CERT_REJ_EXT_CRITICAL,   /**< critical extension outside the profile       */
    EDS_CERT_REJ_KEY_USAGE,      /**< keyUsage without digitalSignature            */
    EDS_CERT_REJ_CA,             /**< basicConstraints says cA                     */
    EDS_CERT_REJ_ROLE,           /**< role extension malformed or too long         */
    EDS_CERT_REJ_SIG_FORMAT,     /**< signature not ECDSA-Sig-Value with r,s <= 32 B */
    EDS_CERT_REJ_SIGNATURE       /**< signature does not verify with the root key  */
} eds_cert_reject_t;

/** A validity date as written in the certificate (not checked). */
typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
} eds_cert_time_t;

/** A parsed certificate. Pointers point into the caller's DER buffer. */
typedef struct {
    const uint8_t    *tbs;           /**< TBSCertificate TLV (what is signed) */
    size_t            tbs_len;
    const uint8_t    *serial;        /**< serial INTEGER content              */
    size_t            serial_len;
    const uint8_t    *issuer;        /**< issuer Name TLV, opaque             */
    size_t            issuer_len;
    const uint8_t    *subject;       /**< subject Name TLV, opaque            */
    size_t            subject_len;
    eds_cert_time_t   not_before;    /**< parsed, NOT checked                 */
    eds_cert_time_t   not_after;     /**< parsed, NOT checked                 */
    const uint8_t    *pubkey;        /**< 0x04 || X || Y, 65 bytes            */
    bool              has_role;
    const uint8_t    *role;          /**< UTF8String content, no terminator   */
    size_t            role_len;
    uint8_t           sig[EDS_AUTH_P256_SIG_LEN]; /**< r || s, big-endian     */
    eds_cert_reject_t reject;        /**< EDS_CERT_OK, or why it was refused  */
} eds_cert_t;

/**
 * @brief Parse a certificate against the profile.
 *
 * @param[in]  der           Certificate, DER.
 * @param[in]  der_len       Its length.
 * @param[in]  role_oid      Content bytes of the role extension's OID.
 * @param[in]  role_oid_len  1..EDS_CERT_OID_MAX_LEN.
 * @param[out] out           Result; out->reject says why on refusal.
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_AUTH_CERT_INVALID (see out->reject),
 *         UDS_STATUS_ERR_NULL_PTR or UDS_STATUS_ERR_INVALID_PARAM (role OID).
 */
uds_status_t eds_cert_parse(const uint8_t *der, size_t der_len,
                            const uint8_t *role_oid, size_t role_oid_len,
                            eds_cert_t *out);

/**
 * @brief One-level chain check: SHA-256 of the TBS, ECDSA-P256 verify with the
 *        root public key, through the registered crypto provider.
 *
 * @param[in,out] cert      A certificate eds_cert_parse() accepted. On a failed
 *                          check, cert->reject = EDS_CERT_REJ_SIGNATURE.
 * @param[in]     root_pub  Root public key, 0x04 || X || Y (65 bytes).
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID,
 *         UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT, UDS_STATUS_ERR_AUTH_CERT_INVALID
 *         (cert was not accepted by the parser), UDS_STATUS_ERR_NULL_PTR or
 *         UDS_STATUS_ERR_PLATFORM.
 */
uds_status_t eds_cert_verify(eds_cert_t *cert, const uint8_t *root_pub);

#ifdef __cplusplus
}
#endif

#endif /* EDS_AUTH_CERT_H */
