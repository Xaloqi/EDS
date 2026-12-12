// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_auth.h
 *
 * PURPOSE: SID 0x29 Authentication, APCE unidirectional (PKI certificate
 *          exchange, ECDSA P-256): configuration and the per-source state
 *          the server consults (EDS#52, PR A3). The service handler is
 *          uds_service_0x29_handler() in core/uds_services/service_0x29.c.
 *
 * WHAT v1 IS (scoping note §3.5, §5.1):
 *   Sub-functions 0x00 deAuthenticate, 0x01 verifyCertificateUnidirectional,
 *   0x03 proofOfOwnership, 0x08 authenticationConfiguration (APCE). Anything
 *   else answers 0x12. Not in v1: bidirectional, transmitCertificate, ACR,
 *   session keys, revocation, certificate dates (no trusted clock).
 *
 * STATE (§5.1 ⚠c/⚠d):
 *   One state per request source (uds_server_process_request_src(): CAN = 0,
 *   DoIP = 1 in the examples). Independent of the session owner and of the
 *   0x27 level. It ends on deAuthenticate, after EDS_AUTH_TIMEOUT_MS without
 *   a request from that source, on ECUReset and on that source's disconnect;
 *   NEVER on a session change.
 *
 * ACCESS (⬥5):
 *   A role maps to an equivalent 0x27 security level. A request passes a
 *   level check if 0x27 unlocked that level OR the request's source holds a
 *   role that maps to it; the access table and the DID levels do not change.
 *   A refused secured request from a source that is neither unlocked nor
 *   authenticated answers 0x34 (authenticationRequired) in a build with
 *   0x29, 0x33 otherwise (§5.1 ⚠e).
 *
 * ATTEMPTS: a refused certificate (0x51/0x52/0x54/0x55) and a refused proof
 *   (0x58) count in the 0x27 failed-attempt counter and lockout, persisted
 *   as for 0x27 (uds_security_count_failed_attempt()).
 *
 * THREADING: every function here runs where the server runs (the executor
 *   thread on a multi-transport build). Nothing here locks.
 *
 * TRACEABILITY: EDS#52 (A3)
 * =============================================================================
 */

#ifndef EDS_AUTH_H
#define EDS_AUTH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "uds_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Server challenge length in bytes (sent in the 0x01 response). */
#define EDS_AUTH_CHALLENGE_LEN         (32U)
/** Longest client challenge accepted in 0x01, in bytes. */
#define EDS_AUTH_CLIENT_CHALLENGE_MAX  (32U)
/** Proof of ownership: raw ECDSA-P256 r || s. */
#define EDS_AUTH_PROOF_LEN             (64U)

/** Request sources with their own state (0 .. EDS_AUTH_MAX_SOURCES-1). */
#ifndef EDS_AUTH_MAX_SOURCES
#define EDS_AUTH_MAX_SOURCES           (2U)
#endif

/** Inactivity timeout of an authenticated (or half-authenticated) state. */
#ifndef EDS_AUTH_TIMEOUT_MS
#  if defined(CONFIG_EDS_AUTH_TIMEOUT_MS)
#    define EDS_AUTH_TIMEOUT_MS        ((uint32_t)CONFIG_EDS_AUTH_TIMEOUT_MS)
#  else
#    define EDS_AUTH_TIMEOUT_MS        (5000U)
#  endif
#endif

/*
 * Production option: answer the general 0x10 instead of the detailed
 * certificate/proof NRCs 0x51-0x5C, which ISO 14229-1 allows.
 */
#ifndef EDS_AUTH_NRC_GENERAL_REJECT
#  if defined(CONFIG_EDS_AUTH_NRC_GENERAL_REJECT)
#    define EDS_AUTH_NRC_GENERAL_REJECT (1)
#  else
#    define EDS_AUTH_NRC_GENERAL_REJECT (0)
#  endif
#endif

/* Sub-functions (bits 6..0) and return parameters (ISO 14229-1:2026 Table B.5). */
#define EDS_AUTH_SF_DEAUTHENTICATE        (0x00U)
#define EDS_AUTH_SF_VERIFY_CERT_UNIDIR    (0x01U)
#define EDS_AUTH_SF_PROOF_OF_OWNERSHIP    (0x03U)
#define EDS_AUTH_SF_AUTH_CONFIGURATION    (0x08U)
#define EDS_AUTH_RV_CONFIG_APCE           (0x02U)
#define EDS_AUTH_RV_DEAUTHENTICATED       (0x10U)
#define EDS_AUTH_RV_CERT_VERIFIED_POWN    (0x11U)
#define EDS_AUTH_RV_OWNERSHIP_VERIFIED    (0x12U)

/** One role: the role extension's UTF8String, and the 0x27 level it grants. */
typedef struct {
    const char *name;   /**< 1..EDS_CERT_ROLE_MAX_LEN bytes, NUL-terminated     */
    uint8_t     level;  /**< 0x27 requestSeed level it is equivalent to (odd)   */
} eds_auth_role_t;

/** The 0x29 configuration. Referenced, not copied: give it static storage. */
typedef struct {
    const uint8_t         *root_pubkey;      /**< 0x04 || X || Y, 65 bytes         */
    const uint8_t         *root_subject;     /**< root's subject Name TLV, or NULL */
    size_t                 root_subject_len;
    const uint8_t         *role_oid;         /**< role extension OID content bytes */
    size_t                 role_oid_len;     /**< 1..EDS_CERT_OID_MAX_LEN          */
    const eds_auth_role_t *roles;
    uint8_t                role_count;       /**< 1..                              */
} eds_auth_cfg_t;

/**
 * @brief Set the configuration and end every state.
 *
 * root_subject is optional. With it, a certificate whose issuer is not that
 * Name answers 0x52 (chain of trust); without it (a root given as a bare
 * public key), only the signature tells, and a certificate from another
 * root answers 0x51.
 *
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_NULL_PTR, or
 *         UDS_STATUS_ERR_INVALID_PARAM (key not 0x04-prefixed, OID length,
 *         no roles, a role name empty or too long, a level that is 0 or even).
 *         On error the previous configuration stays.
 */
uds_status_t eds_auth_configure(const eds_auth_cfg_t *cfg);

/** @brief The 0x27 level the source's role grants, 0 if not authenticated. */
uint8_t eds_auth_level(uint8_t src);

/** @brief True if the source completed proofOfOwnership and holds a role. */
bool eds_auth_is_authenticated(uint8_t src);

/** @brief A request arrived from src: restart its inactivity timer. */
void eds_auth_on_request(uint8_t src);

/**
 * @brief End src's state (its disconnect, or deAuthenticate).
 * @return true if a role ended (the source held one), so the caller hands
 *         back the I/O control it allowed [EDS#739]; false if there was none.
 */
bool eds_auth_end(uint8_t src);

/** @brief End every source's state (ECUReset). Returns true if a role ended. */
bool eds_auth_end_all(void);

/** @brief 1 ms tick: the inactivity timeouts. Returns true if a role timed out. */
bool eds_auth_tick_1ms(void);

#if defined(EDS_TEST_HOOKS)
/** @brief [tests] Forget the configuration and every state. */
void eds_auth_reset(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* EDS_AUTH_H */
