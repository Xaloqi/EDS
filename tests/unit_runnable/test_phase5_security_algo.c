// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * FILE: tests/unit_runnable/test_phase5_security_algo.c
 *
 * MODULE UNDER TEST: core/uds_security_algo.c  (Phase 1 - AES-CMAC + TRNG)
 *                    core/uds_aes_cmac.c        (AES-128 + CMAC primitive)
 *
 * PHASE 1 - Production Security Hardening [P1-SEC]
 *   Updated from Phase 5 XOR-based tests to cover:
 *     - AES-CMAC key derivation properties
 *     - TRNG callback integration
 *     - OEM derive callback override (pluggable interface)
 *     - Per-level key injection (uds_security_algo_set_level_key)
 *     - All existing structural tests (seed format, sequence, replay, NULLs)
 *
 * TEST CASES:
 *   TC-ALGO-001  reset() clears sequence counter
 *   TC-ALGO-002  generate_seed() returns UDS_ALGO_SEED_LEN bytes
 *   TC-ALGO-003  Seed byte [SEQ_OFFSET] encodes lower 8 bits of counter
 *   TC-ALGO-004  Sequence counter increments on every seed request
 *   TC-ALGO-005  Sequence byte wrap: full counter never reaches 0x0000
 *   TC-ALGO-006  Level-1 correct key accepted (AES-CMAC derivation)
 *   TC-ALGO-007  Level-2 correct key accepted (AES-CMAC derivation)
 *   TC-ALGO-008  Level-1 and Level-2 keys differ for the same seed
 *   TC-ALGO-009  validate_key() accepts correctly derived key
 *   TC-ALGO-010  validate_key() rejects bit-flipped key
 *   TC-ALGO-011  Replay protection: advanced counter rejects old seed
 *   TC-ALGO-012  Fresh seed with correct key is accepted
 *   TC-ALGO-013  Level-1 key rejected when validating at Level-2
 *   TC-ALGO-014  Level-2 key rejected when validating at Level-1
 *   TC-ALGO-015  NULL seed_buf to generate_seed -> ERR_NULL_PTR
 *   TC-ALGO-016  NULL out_seed_len to generate_seed -> ERR_NULL_PTR
 *   TC-ALGO-017  seed_buf_len too small -> ERR_INVALID_PARAM
 *   TC-ALGO-037  Undefined level in generate_seed -> ERR_SUBFUNCTION_NOT_SUP
 *                (NRC 0x12, EDS#485)
 *   TC-ALGO-018  NULL seed to derive_key -> ERR_NULL_PTR
 *   TC-ALGO-019  NULL key_out to derive_key -> ERR_NULL_PTR
 *   TC-ALGO-020  Unknown security level in derive_key -> ERR_INVALID_PARAM
 *   TC-ALGO-021  NULL seed in validate_key -> false
 *   TC-ALGO-022  NULL key in validate_key -> false
 *   TC-ALGO-023  Consecutive seeds differ in nonce field
 *   TC-ALGO-024  get_sequence() reflects the internal counter
 *   TC-ALGO-025  TRNG callback overrides LFSR when registered
 *   TC-ALGO-026  OEM derive callback override replaces AES-CMAC
 *   TC-ALGO-027  OEM derive callback can be cleared (restored to AES-CMAC)
 *   TC-ALGO-028  Per-level key injection changes derivation result
 *   TC-ALGO-029  Key injection with NULL pointer returns ERR_NULL_PTR
 *   TC-ALGO-030  Key injection with unknown level returns ERR_INVALID_PARAM
 *   TC-ALGO-031  Seed does NOT encode security_level (domain separation is
 *                via the per-level AES key, not a seed byte)
 *   TC-ALGO-032  AES-128 known-answer test (NIST FIPS 197 Appendix B)
 *   TC-ALGO-033  AES-CMAC known-answer test (RFC 4493 D.1 empty message)
 *   TC-ALGO-038  AES-CMAC known-answer test (RFC 4493 Example 2, 16 bytes)
 *   TC-ALGO-039  AES-CMAC known-answer test (RFC 4493 Example 3, 40 bytes)
 *   TC-ALGO-040  AES-CMAC known-answer test (RFC 4493 Example 4, 64 bytes)
 *
 * FRAMEWORK: Zephyr Ztest (via ztest_shim.h)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#include "uds_security_algo.h"
#include "uds_aes_cmac.h"
#include "uds_safety.h"
#include "uds_types.h"

ZTEST_SUITE(test_phase5_security_algo, NULL, NULL, NULL, NULL, NULL);

/* Helpers */
static void gen_seed(uint8_t level, uint8_t *seed_out)
{
    uint8_t len = 0U;
    uds_status_t rc = uds_security_algo_generate_seed(level, seed_out,
                                                        (uint8_t)UDS_ALGO_SEED_LEN, &len);
    zassert_equal(rc, UDS_STATUS_OK, "gen_seed must return OK");
    zassert_equal(len, (uint8_t)UDS_ALGO_SEED_LEN, "seed length must be UDS_ALGO_SEED_LEN");
}
static void derive(uint8_t level, const uint8_t *seed, uint8_t *key_out)
{
    uds_status_t rc = uds_security_algo_derive_key(level, seed, key_out);
    zassert_equal(rc, UDS_STATUS_OK, "derive_key must return OK");
}
static uint8_t seed_seq_lo(const uint8_t *seed) { return seed[UDS_ALGO_SEED_SEQ_OFFSET]; }

ZTEST(test_phase5_security_algo, tc001_reset_clears_sequence)
{
    uds_security_algo_reset();
    zassert_equal(uds_security_algo_get_sequence(), (uint16_t)0U, "seq must be 0 after reset");
}
ZTEST(test_phase5_security_algo, tc002_generate_seed_length)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t len = 0U;
    uds_status_t rc = uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    zassert_equal(rc, UDS_STATUS_OK, "must be OK");
    zassert_equal(len, (uint8_t)UDS_ALGO_SEED_LEN, "len must be UDS_ALGO_SEED_LEN");
}
ZTEST(test_phase5_security_algo, tc003_seed_encodes_sequence)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint8_t m = (uint8_t)(uds_security_algo_get_sequence() & 0xFFU);
    zassert_equal(seed_seq_lo(seed), m, "seq byte must match lower 8 bits of counter");
}
ZTEST(test_phase5_security_algo, tc004_sequence_increments)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint16_t s1 = uds_security_algo_get_sequence(); gen_seed(0x01U, seed);
    uint16_t s2 = uds_security_algo_get_sequence();
    zassert_equal(s2, (uint16_t)(s1 + 1U), "counter must increment by 1");
}
ZTEST(test_phase5_security_algo, tc005_sequence_never_zero)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t len;
    uint16_t i;
    for (i = 0U; i < 300U; i++) {
        (void)uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
        zassert_not_equal(uds_security_algo_get_sequence(), (uint16_t)0U,
            "full counter must never be 0x0000");
    }
}
ZTEST(test_phase5_security_algo, tc006_level1_key_correct)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t key[UDS_ALGO_KEY_LEN];
    gen_seed(0x01U, seed); derive(0x02U, seed, key);
    zassert_true(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "Level-1 AES-CMAC key must validate");
}
ZTEST(test_phase5_security_algo, tc007_level2_key_correct)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t key[UDS_ALGO_KEY_LEN];
    gen_seed(0x03U, seed); derive(0x04U, seed, key);
    zassert_true(uds_security_algo_validate_key(0x04U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "Level-2 AES-CMAC key must validate");
}
ZTEST(test_phase5_security_algo, tc008_level1_level2_keys_differ)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint8_t k1[UDS_ALGO_KEY_LEN]; uint8_t k2[UDS_ALGO_KEY_LEN];
    (void)uds_security_algo_derive_key(0x02U, seed, k1);
    (void)uds_security_algo_derive_key(0x04U, seed, k2);
    zassert_false(memcmp(k1, k2, UDS_ALGO_KEY_LEN) == 0, "L1 and L2 keys must differ");
}
ZTEST(test_phase5_security_algo, tc009_validate_accepts_correct_key)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t key[UDS_ALGO_KEY_LEN];
    gen_seed(0x01U, seed); derive(0x02U, seed, key);
    zassert_true(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "correct key must be accepted");
}
ZTEST(test_phase5_security_algo, tc010_validate_rejects_wrong_key)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t key[UDS_ALGO_KEY_LEN];
    gen_seed(0x01U, seed); derive(0x02U, seed, key);
    key[0] ^= 0x01U;
    zassert_false(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "corrupted key must be rejected");
}
ZTEST(test_phase5_security_algo, tc011_replay_rejected)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t key[UDS_ALGO_KEY_LEN]; uint8_t ns[UDS_ALGO_SEED_LEN];
    gen_seed(0x01U, seed); derive(0x02U, seed, key);
    zassert_true(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN), "first must pass");
    gen_seed(0x01U, ns);
    zassert_false(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "replayed pair must be rejected");
}
ZTEST(test_phase5_security_algo, tc012_fresh_seed_accepted)
{
    uds_security_algo_reset();
    uint8_t os[UDS_ALGO_SEED_LEN]; uint8_t ok[UDS_ALGO_KEY_LEN];
    uint8_t ns[UDS_ALGO_SEED_LEN]; uint8_t nk[UDS_ALGO_KEY_LEN];
    gen_seed(0x01U, os); derive(0x02U, os, ok);
    (void)uds_security_algo_validate_key(0x02U, os, UDS_ALGO_SEED_LEN, ok, UDS_ALGO_KEY_LEN);
    gen_seed(0x01U, ns); derive(0x02U, ns, nk);
    zassert_true(uds_security_algo_validate_key(0x02U, ns, UDS_ALGO_SEED_LEN, nk, UDS_ALGO_KEY_LEN),
        "fresh seed+key must be accepted");
}
ZTEST(test_phase5_security_algo, tc013_level1_key_rejected_at_level2)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t kl1[UDS_ALGO_KEY_LEN];
    gen_seed(0x03U, seed); derive(0x02U, seed, kl1);
    zassert_false(uds_security_algo_validate_key(0x04U, seed, UDS_ALGO_SEED_LEN, kl1, UDS_ALGO_KEY_LEN),
        "L1 key must be rejected at L2");
}
ZTEST(test_phase5_security_algo, tc014_level2_key_rejected_at_level1)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t kl2[UDS_ALGO_KEY_LEN];
    gen_seed(0x01U, seed); derive(0x04U, seed, kl2);
    zassert_false(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, kl2, UDS_ALGO_KEY_LEN),
        "L2 key must be rejected at L1");
}
ZTEST(test_phase5_security_algo, tc015_generate_null_seed_buf)
{
    uds_security_algo_reset();
    uint8_t len = 0U;
    zassert_equal(uds_security_algo_generate_seed(0x01U, NULL, 8U, &len),
        UDS_STATUS_ERR_NULL_PTR, "NULL seed_buf must return ERR_NULL_PTR");
}
ZTEST(test_phase5_security_algo, tc016_generate_null_out_len)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN];
    zassert_equal(uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), NULL),
        UDS_STATUS_ERR_NULL_PTR, "NULL out_len must return ERR_NULL_PTR");
}
ZTEST(test_phase5_security_algo, tc017_generate_buf_too_small)
{
    uds_security_algo_reset();
    uint8_t seed[2]; uint8_t len = 0U;
    zassert_equal(uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len),
        UDS_STATUS_ERR_INVALID_PARAM, "small buf must return ERR_INVALID_PARAM");
}
ZTEST(test_phase5_security_algo, tc037_generate_undefined_level_is_subfunction_not_sup)
{
    /* [EDS#485] 0x05 (level 3), 0x43 and 0x7F (reserved) and 0xFF are not
     * defined levels; requestSeed for them must surface as NRC 0x12. */
    static const uint8_t k_undefined[] = { 0x05U, 0x43U, 0x7FU, 0xFFU };
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t len = 0U;
    uds_security_algo_reset();
    for (uint8_t i = 0U; i < (uint8_t)sizeof(k_undefined); i++) {
        zassert_equal(uds_security_algo_generate_seed(k_undefined[i], seed, sizeof(seed), &len),
            UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP, "undefined level must return ERR_SUBFUNCTION_NOT_SUP");
    }
    zassert_equal(uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len),
        UDS_STATUS_OK, "level 1 must still produce a seed");
}
ZTEST(test_phase5_security_algo, tc018_derive_null_seed)
{
    uint8_t key[UDS_ALGO_KEY_LEN];
    zassert_equal(uds_security_algo_derive_key(0x02U, NULL, key),
        UDS_STATUS_ERR_NULL_PTR, "NULL seed must return ERR_NULL_PTR");
}
ZTEST(test_phase5_security_algo, tc019_derive_null_key_out)
{
    uint8_t seed[UDS_ALGO_SEED_LEN] = {0};
    zassert_equal(uds_security_algo_derive_key(0x02U, seed, NULL),
        UDS_STATUS_ERR_NULL_PTR, "NULL key_out must return ERR_NULL_PTR");
}
ZTEST(test_phase5_security_algo, tc020_derive_unknown_level)
{
    uint8_t seed[UDS_ALGO_SEED_LEN] = {0}; uint8_t key[UDS_ALGO_KEY_LEN];
    zassert_equal(uds_security_algo_derive_key(0x06U, seed, key),
        UDS_STATUS_ERR_INVALID_PARAM, "unknown level must return ERR_INVALID_PARAM");
}
ZTEST(test_phase5_security_algo, tc021_validate_null_seed)
{
    uint8_t key[UDS_ALGO_KEY_LEN] = {0};
    zassert_false(uds_security_algo_validate_key(0x02U, NULL, 8U, key, 4U), "NULL seed must return false");
}
ZTEST(test_phase5_security_algo, tc022_validate_null_key)
{
    uint8_t seed[UDS_ALGO_SEED_LEN] = {0};
    zassert_false(uds_security_algo_validate_key(0x02U, seed, 8U, NULL, 4U), "NULL key must return false");
}
ZTEST(test_phase5_security_algo, tc023_consecutive_seeds_differ_in_nonce)
{
    uds_security_algo_reset();
    uint8_t s1[UDS_ALGO_SEED_LEN]; uint8_t s2[UDS_ALGO_SEED_LEN];
    gen_seed(0x01U, s1); gen_seed(0x01U, s2);
    zassert_false(memcmp(&s1[UDS_ALGO_SEED_NONCE_OFFSET], &s2[UDS_ALGO_SEED_NONCE_OFFSET],
        UDS_ALGO_SEED_NONCE_LEN) == 0, "consecutive nonce fields must differ");
}
ZTEST(test_phase5_security_algo, tc024_get_sequence_reflects_counter)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t len;
    (void)uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    (void)uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    (void)uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    zassert_equal(uds_security_algo_get_sequence(), (uint16_t)3U, "must return 3");
}
static uds_status_t stub_rng_cb(uint8_t *buf, uint8_t len)
{
    uint8_t i; for (i = 0U; i < len; i++) { buf[i] = 0xA5U; } return UDS_STATUS_OK;
}
ZTEST(test_phase5_security_algo, tc025_trng_callback_overrides_lfsr)
{
    uds_security_algo_reset(); uds_security_algo_set_rng_cb(stub_rng_cb);
    uint8_t seed[UDS_ALGO_SEED_LEN]; uint8_t len;
    (void)uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    uint8_t i;
    for (i = 0U; i < (uint8_t)UDS_ALGO_SEED_NONCE_LEN; i++) {
        zassert_equal(seed[UDS_ALGO_SEED_NONCE_OFFSET + i], (uint8_t)0xA5U, "TRNG stub must fill nonce");
    }
    uds_security_algo_set_rng_cb(NULL);
}
static uds_status_t stub_derive_cb(uint8_t sl, const uint8_t *s, uint8_t *ko)
{
    (void)sl; (void)s;
    ko[0]=0xDEU; ko[1]=0xADU; ko[2]=0xBEU; ko[3]=0xEFU;
    return UDS_STATUS_OK;
}
ZTEST(test_phase5_security_algo, tc026_oem_derive_callback_overrides_aes_cmac)
{
    uds_security_algo_reset(); uds_security_algo_set_derive_cb(stub_derive_cb);
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint8_t key[UDS_ALGO_KEY_LEN];
    zassert_equal(uds_security_algo_derive_key(0x02U, seed, key), UDS_STATUS_OK, "must be OK");
    zassert_equal(key[0], 0xDEU, "byte 0 must be 0xDE");
    zassert_equal(key[1], 0xADU, "byte 1 must be 0xAD");
    zassert_equal(key[2], 0xBEU, "byte 2 must be 0xBE");
    zassert_equal(key[3], 0xEFU, "byte 3 must be 0xEF");
    zassert_true(uds_security_algo_validate_key(0x02U, seed, UDS_ALGO_SEED_LEN, key, UDS_ALGO_KEY_LEN),
        "OEM-derived key must validate");
    uds_security_algo_set_derive_cb(NULL);
}
ZTEST(test_phase5_security_algo, tc027_oem_derive_callback_clearable)
{
    uds_security_algo_reset(); uds_security_algo_set_derive_cb(stub_derive_cb);
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint8_t oem_key[UDS_ALGO_KEY_LEN];
    (void)uds_security_algo_derive_key(0x02U, seed, oem_key);
    uds_security_algo_set_derive_cb(NULL);
    uint8_t cmac_key[UDS_ALGO_KEY_LEN];
    (void)uds_security_algo_derive_key(0x02U, seed, cmac_key);
    zassert_false(memcmp(oem_key, cmac_key, UDS_ALGO_KEY_LEN) == 0, "AES-CMAC must differ from OEM stub");
}
ZTEST(test_phase5_security_algo, tc028_key_injection_changes_derivation)
{
    uds_security_algo_reset();
    uint8_t seed[UDS_ALGO_SEED_LEN]; gen_seed(0x01U, seed);
    uint8_t kdef[UDS_ALGO_KEY_LEN];
    (void)uds_security_algo_derive_key(0x02U, seed, kdef);
    static const uint8_t nk[16U] = {
        0xFFU,0xFEU,0xFDU,0xFCU,0xFBU,0xFAU,0xF9U,0xF8U,
        0xF7U,0xF6U,0xF5U,0xF4U,0xF3U,0xF2U,0xF1U,0xF0U
    };
    zassert_equal(uds_security_algo_set_level_key(0x01U, nk), UDS_STATUS_OK, "inject must succeed");
    uint8_t kinj[UDS_ALGO_KEY_LEN];
    (void)uds_security_algo_derive_key(0x02U, seed, kinj);
    zassert_false(memcmp(kdef, kinj, UDS_ALGO_KEY_LEN) == 0, "injected key must change derivation");
    uds_security_algo_reset();
}
ZTEST(test_phase5_security_algo, tc029_key_injection_null_ptr)
{
    uds_security_algo_reset();
    zassert_equal(uds_security_algo_set_level_key(0x01U, NULL),
        UDS_STATUS_ERR_NULL_PTR, "NULL key must return ERR_NULL_PTR");
}
ZTEST(test_phase5_security_algo, tc030_key_injection_unknown_level)
{
    uds_security_algo_reset();
    static const uint8_t dk[16U] = {0};
    zassert_equal(uds_security_algo_set_level_key(0x09U, dk),
        UDS_STATUS_ERR_INVALID_PARAM, "unknown level must return ERR_INVALID_PARAM");
}
/*
 * TC-ALGO-031 was rewritten (see issue #87). It originally asserted that
 * seed[UDS_ALGO_SEED_LEVEL_OFFSET] == security_level -- a contract the
 * implementation deliberately abandoned. UDS_ALGO_SEED_LEVEL_OFFSET is now
 * only a backwards-compat alias for UDS_ALGO_SEED_SEQ_HI_OFFSET (see
 * uds_security_algo.h), and uds_security_algo_generate_seed() packs
 * [nonce(6), seq_hi, seq_lo] with the seed-packing comment there stating:
 * "[P1-SEC] Domain separation via per-level AES key; security_level not
 * embedded in seed bytes to allow full 16-bit big-endian sequence."
 *
 * The rewritten case asserts the CURRENT contract directly: generate a
 * seed at two different security levels from the same sequence-counter
 * value (reset before each) and show the byte at UDS_ALGO_SEED_LEVEL_OFFSET
 * is identical across levels and fully explained by the sequence counter
 * alone -- i.e. it is a sequence byte, not a level byte, and the level is
 * not encoded there (or, by construction of the packing loop, anywhere
 * else in the seed).
 */
ZTEST(test_phase5_security_algo, tc031_seed_does_not_encode_security_level)
{
    uds_security_algo_reset();
    uint8_t seed_l1[UDS_ALGO_SEED_LEN];
    gen_seed(0x01U, seed_l1);
    uint16_t seq_after_l1 = uds_security_algo_get_sequence();

    uds_security_algo_reset();
    uint8_t seed_l3[UDS_ALGO_SEED_LEN];
    gen_seed(0x03U, seed_l3);
    uint16_t seq_after_l3 = uds_security_algo_get_sequence();

    zassert_equal(seq_after_l1, seq_after_l3,
        "test setup: both seeds must be generated at the same counter value");

    zassert_equal(seed_l1[UDS_ALGO_SEED_LEVEL_OFFSET], seed_l3[UDS_ALGO_SEED_LEVEL_OFFSET],
        "seed byte at LEVEL_OFFSET must be identical across security levels at the "
        "same counter value -- if the level were encoded there, it would differ");
    zassert_equal(seed_l1[UDS_ALGO_SEED_LEVEL_OFFSET],
        (uint8_t)((seq_after_l1 >> 8U) & (uint16_t)0xFFU),
        "byte at LEVEL_OFFSET must equal the sequence counter's high byte (seq_hi), "
        "confirming it is a sequence byte, not a security_level byte");
}
/* NIST FIPS 197 Appendix B */
ZTEST(test_phase5_security_algo, tc032_aes128_known_answer)
{
    static const uint8_t key[16U] = {
        0x2BU,0x7EU,0x15U,0x16U,0x28U,0xAEU,0xD2U,0xA6U,
        0xABU,0xF7U,0x15U,0x88U,0x09U,0xCFU,0x4FU,0x3CU
    };
    static const uint8_t pt[16U] = {
        0x32U,0x43U,0xF6U,0xA8U,0x88U,0x5AU,0x30U,0x8DU,
        0x31U,0x31U,0x98U,0xA2U,0xE0U,0x37U,0x07U,0x34U
    };
    static const uint8_t exp[16U] = {
        0x39U,0x25U,0x84U,0x1DU,0x02U,0xDCU,0x09U,0xFBU,
        0xDCU,0x11U,0x85U,0x97U,0x19U,0x6AU,0x0BU,0x32U
    };
    uint8_t ct[16U];
    uds_aes128_encrypt_block(key, pt, ct);
    zassert_mem_equal(ct, exp, 16U, "FIPS 197 Appendix B AES-128 KAT failed");
}
/* RFC 4493 D.1 empty message */
ZTEST(test_phase5_security_algo, tc033_aes_cmac_rfc4493_empty)
{
    static const uint8_t key[16U] = {
        0x2BU,0x7EU,0x15U,0x16U,0x28U,0xAEU,0xD2U,0xA6U,
        0xABU,0xF7U,0x15U,0x88U,0x09U,0xCFU,0x4FU,0x3CU
    };
    static const uint8_t exp[16U] = {
        0xBBU,0x1DU,0x69U,0x29U,0xE9U,0x59U,0x37U,0x28U,
        0x7FU,0xA3U,0x7DU,0x12U,0x9BU,0x75U,0x67U,0x46U
    };
    uint8_t mac[16U];
    zassert_equal(uds_aes_cmac(key, NULL, 0U, mac), 0, "CMAC must return 0");
    zassert_mem_equal(mac, exp, 16U, "RFC 4493 D.1 empty CMAC KAT failed");
}

/* RFC 4493 section 4, Examples 2 to 4: the same key as D.1 over the first 16,
 * 40 and 64 bytes of this message. 16 and 64 bytes are whole blocks (K1);
 * 40 bytes ends in a partial block, padded with K2. */
static const uint8_t s_rfc4493_key[16U] = {
    0x2BU,0x7EU,0x15U,0x16U,0x28U,0xAEU,0xD2U,0xA6U,
    0xABU,0xF7U,0x15U,0x88U,0x09U,0xCFU,0x4FU,0x3CU
};
static const uint8_t s_rfc4493_msg[64U] = {
    0x6BU,0xC1U,0xBEU,0xE2U,0x2EU,0x40U,0x9FU,0x96U,
    0xE9U,0x3DU,0x7EU,0x11U,0x73U,0x93U,0x17U,0x2AU,
    0xAEU,0x2DU,0x8AU,0x57U,0x1EU,0x03U,0xACU,0x9CU,
    0x9EU,0xB7U,0x6FU,0xACU,0x45U,0xAFU,0x8EU,0x51U,
    0x30U,0xC8U,0x1CU,0x46U,0xA3U,0x5CU,0xE4U,0x11U,
    0xE5U,0xFBU,0xC1U,0x19U,0x1AU,0x0AU,0x52U,0xEFU,
    0xF6U,0x9FU,0x24U,0x45U,0xDFU,0x4FU,0x9BU,0x17U,
    0xADU,0x2BU,0x41U,0x7BU,0xE6U,0x6CU,0x37U,0x10U
};

/* RFC 4493 Example 2: Mlen = 16 */
ZTEST(test_phase5_security_algo, tc038_aes_cmac_rfc4493_16_bytes)
{
    static const uint8_t exp[16U] = {
        0x07U,0x0AU,0x16U,0xB4U,0x6BU,0x4DU,0x41U,0x44U,
        0xF7U,0x9BU,0xDDU,0x9DU,0xD0U,0x4AU,0x28U,0x7CU
    };
    uint8_t mac[16U];
    zassert_equal(uds_aes_cmac(s_rfc4493_key, s_rfc4493_msg, 16U, mac), 0, "CMAC must return 0");
    zassert_mem_equal(mac, exp, 16U, "RFC 4493 Example 2 (16-byte) CMAC KAT failed");
}

/* RFC 4493 Example 3: Mlen = 40 */
ZTEST(test_phase5_security_algo, tc039_aes_cmac_rfc4493_40_bytes)
{
    static const uint8_t exp[16U] = {
        0xDFU,0xA6U,0x67U,0x47U,0xDEU,0x9AU,0xE6U,0x30U,
        0x30U,0xCAU,0x32U,0x61U,0x14U,0x97U,0xC8U,0x27U
    };
    uint8_t mac[16U];
    zassert_equal(uds_aes_cmac(s_rfc4493_key, s_rfc4493_msg, 40U, mac), 0, "CMAC must return 0");
    zassert_mem_equal(mac, exp, 16U, "RFC 4493 Example 3 (40-byte) CMAC KAT failed");
}

/* RFC 4493 Example 4: Mlen = 64 */
ZTEST(test_phase5_security_algo, tc040_aes_cmac_rfc4493_64_bytes)
{
    static const uint8_t exp[16U] = {
        0x51U,0xF0U,0xBEU,0xBFU,0x7EU,0x3BU,0x9DU,0x92U,
        0xFCU,0x49U,0x74U,0x17U,0x79U,0x36U,0x3CU,0xFEU
    };
    uint8_t mac[16U];
    zassert_equal(uds_aes_cmac(s_rfc4493_key, s_rfc4493_msg, 64U, mac), 0, "CMAC must return 0");
    zassert_mem_equal(mac, exp, 16U, "RFC 4493 Example 4 (64-byte) CMAC KAT failed");
}

/* =============================================================================
 * [SEC-TRNG-FAILCLOSED-01] Regression guard
 *
 * This file compiles in the default DEVELOPMENT configuration (no
 * CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY, no __ZEPHYR__ -> ALGO_ENTROPY_FAIL_CLOSED
 * == 0 in core/uds_security_algo.c). These tests prove the pre-existing LFSR
 * fallback path is byte-for-byte unchanged by the fail-closed production
 * gate added alongside them. The mirror production-configuration behaviour
 * is proven separately in tests/unit_runnable/test_trng_fail_closed.c
 * (compiled with -DCONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0 — see build_tests.sh).
 * ============================================================================= */

/** TRNG stub that always fails, to drive the mid-session degradation path. */
static uds_status_t stub_rng_cb_always_fails(uint8_t *buf, uint8_t len)
{
    (void)buf;
    (void)len;
    return UDS_STATUS_ERR_PLATFORM;
}

ZTEST(test_phase5_security_algo, tc034_no_rng_cb_dev_mode_uses_lfsr)
{
    uint8_t seed[UDS_ALGO_SEED_LEN];
    uint8_t len = 0U;
    uds_status_t rc;
    bool all_zero = true;
    uint8_t i;

    uds_security_algo_reset();

    rc = uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    zassert_equal(rc, UDS_STATUS_OK, "dev mode: no RNG cb must still succeed via LFSR");
    zassert_equal(len, (uint8_t)UDS_ALGO_SEED_LEN, "seed length must be full UDS_ALGO_SEED_LEN");

    for (i = 0U; i < (uint8_t)UDS_ALGO_SEED_NONCE_LEN; i++) {
        if (seed[UDS_ALGO_SEED_NONCE_OFFSET + i] != (uint8_t)0U) {
            all_zero = false;
            break;
        }
    }
    zassert_false(all_zero, "LFSR-generated nonce must not be all-zero");
}

ZTEST(test_phase5_security_algo, tc035_trng_failure_dev_mode_soft_fallback)
{
    uint8_t seed[UDS_ALGO_SEED_LEN];
    uint8_t len = 0U;
    uds_status_t rc;
    const uds_safety_ctx_t *ctx;
    uint32_t violations_before;
    uint32_t fallback_before;

    uds_security_algo_reset();
    (void)uds_safety_init();            /* may already be initialized — ignore */
    (void)uds_safety_reset_counters();  /* start from a clean counter state */
    uds_security_algo_set_rng_cb(stub_rng_cb_always_fails);

    /*
     * [pre-existing bug, tracked separately] uds_safety_reset_counters()
     * does not reset platform_violations (see core/uds_safety.c). Use
     * deltas so this test does not depend on that counter starting at zero.
     */
    ctx = uds_safety_get_ctx();
    zassert_not_null(ctx, "safety ctx must be available");
    violations_before = ctx->platform_violations;
    fallback_before    = uds_security_algo_get_trng_fallback_count();

    rc = uds_security_algo_generate_seed(0x01U, seed, sizeof(seed), &len);
    zassert_equal(rc, UDS_STATUS_OK,
        "dev mode: TRNG failure must still fall back to LFSR and return OK");
    zassert_equal(len, (uint8_t)UDS_ALGO_SEED_LEN, "seed length must be full UDS_ALGO_SEED_LEN");
    zassert_equal(uds_security_algo_get_trng_fallback_count(), fallback_before + 1U,
        "exactly one new TRNG call failure must be counted");
    zassert_equal(ctx->platform_violations, violations_before + 1U,
        "exactly one new platform violation must be recorded");
    zassert_equal(ctx->last_violation_code, UDS_STATUS_ERR_PLATFORM,
        "dev-mode soft fallback must record ERR_PLATFORM, not SEED_UNAVAILABLE");

    uds_security_algo_set_rng_cb(NULL);
}

ZTEST(test_phase5_security_algo, tc036_lfsr_determinism_guard)
{
    /*
     * Explicit output-sequence guard: captures the actual LFSR fallback
     * output byte-for-byte so that any future accidental change to the
     * fallback (reordering, different loop bounds, different seed) is
     * caught by a hard mismatch rather than a vague "still non-zero" check.
     * Values captured from the LFSR (Galois 16-bit, seed 0xACE1) as it
     * behaved before and after this change — unchanged in dev builds.
     */
    static const uint8_t expected_seed1_nonce[UDS_ALGO_SEED_NONCE_LEN] = {
        0x70U, 0xE2U, 0x38U, 0x71U, 0x9CU, 0x38U
    };
    static const uint8_t expected_seed2_nonce[UDS_ALGO_SEED_NONCE_LEN] = {
        0x4EU, 0x1CU, 0x27U, 0x0EU, 0x13U, 0xB3U
    };
    uint8_t seed1[UDS_ALGO_SEED_LEN];
    uint8_t seed2[UDS_ALGO_SEED_LEN];
    uint8_t len;

    uds_security_algo_reset();
    (void)uds_security_algo_generate_seed(0x01U, seed1, sizeof(seed1), &len);
    (void)uds_security_algo_generate_seed(0x01U, seed2, sizeof(seed2), &len);

    zassert_mem_equal(expected_seed1_nonce, &seed1[UDS_ALGO_SEED_NONCE_OFFSET],
        UDS_ALGO_SEED_NONCE_LEN, "LFSR output sequence (seed 1) must be unchanged");
    zassert_mem_equal(expected_seed2_nonce, &seed2[UDS_ALGO_SEED_NONCE_OFFSET],
        UDS_ALGO_SEED_NONCE_LEN, "LFSR output sequence (seed 2) must be unchanged");
}

/* run_all_tests shim */
extern void test_phase5_security_algo__tc001_reset_clears_sequence(void);
extern void test_phase5_security_algo__tc002_generate_seed_length(void);
extern void test_phase5_security_algo__tc003_seed_encodes_sequence(void);
extern void test_phase5_security_algo__tc004_sequence_increments(void);
extern void test_phase5_security_algo__tc005_sequence_never_zero(void);
extern void test_phase5_security_algo__tc006_level1_key_correct(void);
extern void test_phase5_security_algo__tc007_level2_key_correct(void);
extern void test_phase5_security_algo__tc008_level1_level2_keys_differ(void);
extern void test_phase5_security_algo__tc009_validate_accepts_correct_key(void);
extern void test_phase5_security_algo__tc010_validate_rejects_wrong_key(void);
extern void test_phase5_security_algo__tc011_replay_rejected(void);
extern void test_phase5_security_algo__tc012_fresh_seed_accepted(void);
extern void test_phase5_security_algo__tc013_level1_key_rejected_at_level2(void);
extern void test_phase5_security_algo__tc014_level2_key_rejected_at_level1(void);
extern void test_phase5_security_algo__tc015_generate_null_seed_buf(void);
extern void test_phase5_security_algo__tc016_generate_null_out_len(void);
extern void test_phase5_security_algo__tc017_generate_buf_too_small(void);
extern void test_phase5_security_algo__tc018_derive_null_seed(void);
extern void test_phase5_security_algo__tc019_derive_null_key_out(void);
extern void test_phase5_security_algo__tc020_derive_unknown_level(void);
extern void test_phase5_security_algo__tc021_validate_null_seed(void);
extern void test_phase5_security_algo__tc022_validate_null_key(void);
extern void test_phase5_security_algo__tc023_consecutive_seeds_differ_in_nonce(void);
extern void test_phase5_security_algo__tc024_get_sequence_reflects_counter(void);
extern void test_phase5_security_algo__tc025_trng_callback_overrides_lfsr(void);
extern void test_phase5_security_algo__tc026_oem_derive_callback_overrides_aes_cmac(void);
extern void test_phase5_security_algo__tc027_oem_derive_callback_clearable(void);
extern void test_phase5_security_algo__tc028_key_injection_changes_derivation(void);
extern void test_phase5_security_algo__tc029_key_injection_null_ptr(void);
extern void test_phase5_security_algo__tc030_key_injection_unknown_level(void);
extern void test_phase5_security_algo__tc031_seed_does_not_encode_security_level(void);
extern void test_phase5_security_algo__tc032_aes128_known_answer(void);
extern void test_phase5_security_algo__tc033_aes_cmac_rfc4493_empty(void);
extern void test_phase5_security_algo__tc034_no_rng_cb_dev_mode_uses_lfsr(void);
extern void test_phase5_security_algo__tc035_trng_failure_dev_mode_soft_fallback(void);
extern void test_phase5_security_algo__tc036_lfsr_determinism_guard(void);
extern void test_phase5_security_algo__tc038_aes_cmac_rfc4493_16_bytes(void);
extern void test_phase5_security_algo__tc039_aes_cmac_rfc4493_40_bytes(void);
extern void test_phase5_security_algo__tc040_aes_cmac_rfc4493_64_bytes(void);

void run_all_tests(void)
{
    RUN_TEST(test_phase5_security_algo__tc001_reset_clears_sequence);
    RUN_TEST(test_phase5_security_algo__tc002_generate_seed_length);
    RUN_TEST(test_phase5_security_algo__tc003_seed_encodes_sequence);
    RUN_TEST(test_phase5_security_algo__tc004_sequence_increments);
    RUN_TEST(test_phase5_security_algo__tc005_sequence_never_zero);
    RUN_TEST(test_phase5_security_algo__tc006_level1_key_correct);
    RUN_TEST(test_phase5_security_algo__tc007_level2_key_correct);
    RUN_TEST(test_phase5_security_algo__tc008_level1_level2_keys_differ);
    RUN_TEST(test_phase5_security_algo__tc009_validate_accepts_correct_key);
    RUN_TEST(test_phase5_security_algo__tc010_validate_rejects_wrong_key);
    RUN_TEST(test_phase5_security_algo__tc011_replay_rejected);
    RUN_TEST(test_phase5_security_algo__tc012_fresh_seed_accepted);
    RUN_TEST(test_phase5_security_algo__tc013_level1_key_rejected_at_level2);
    RUN_TEST(test_phase5_security_algo__tc014_level2_key_rejected_at_level1);
    RUN_TEST(test_phase5_security_algo__tc015_generate_null_seed_buf);
    RUN_TEST(test_phase5_security_algo__tc016_generate_null_out_len);
    RUN_TEST(test_phase5_security_algo__tc017_generate_buf_too_small);
    RUN_TEST(test_phase5_security_algo__tc018_derive_null_seed);
    RUN_TEST(test_phase5_security_algo__tc019_derive_null_key_out);
    RUN_TEST(test_phase5_security_algo__tc020_derive_unknown_level);
    RUN_TEST(test_phase5_security_algo__tc021_validate_null_seed);
    RUN_TEST(test_phase5_security_algo__tc022_validate_null_key);
    RUN_TEST(test_phase5_security_algo__tc023_consecutive_seeds_differ_in_nonce);
    RUN_TEST(test_phase5_security_algo__tc024_get_sequence_reflects_counter);
    RUN_TEST(test_phase5_security_algo__tc025_trng_callback_overrides_lfsr);
    RUN_TEST(test_phase5_security_algo__tc026_oem_derive_callback_overrides_aes_cmac);
    RUN_TEST(test_phase5_security_algo__tc027_oem_derive_callback_clearable);
    RUN_TEST(test_phase5_security_algo__tc028_key_injection_changes_derivation);
    RUN_TEST(test_phase5_security_algo__tc029_key_injection_null_ptr);
    RUN_TEST(test_phase5_security_algo__tc030_key_injection_unknown_level);
    RUN_TEST(test_phase5_security_algo__tc031_seed_does_not_encode_security_level);
    RUN_TEST(test_phase5_security_algo__tc032_aes128_known_answer);
    RUN_TEST(test_phase5_security_algo__tc033_aes_cmac_rfc4493_empty);
    RUN_TEST(test_phase5_security_algo__tc034_no_rng_cb_dev_mode_uses_lfsr);
    RUN_TEST(test_phase5_security_algo__tc035_trng_failure_dev_mode_soft_fallback);
    RUN_TEST(test_phase5_security_algo__tc036_lfsr_determinism_guard);
    RUN_TEST(test_phase5_security_algo__tc038_aes_cmac_rfc4493_16_bytes);
    RUN_TEST(test_phase5_security_algo__tc039_aes_cmac_rfc4493_40_bytes);
    RUN_TEST(test_phase5_security_algo__tc040_aes_cmac_rfc4493_64_bytes);
    RUN_TEST(test_phase5_security_algo__tc037_generate_undefined_level_is_subfunction_not_sup);
}
