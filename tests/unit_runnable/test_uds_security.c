// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
// ================================
// File: tests/unit/test_uds_security.c
// ================================
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit/test_uds_security.c
 *
 * MODULE UNDER TEST: core/uds_security.c
 *
 * PURPOSE:
 *   Verify the UDS security access state machine (ISO 14229-1 SID 0x27).
 *   Tests cover:
 *     - uds_security_init: NULL/invalid-param guards, happy path, double-init
 *     - uds_security_request_seed: locked/unlocked already checks,
 *       seed generation, lockout rejection
 *     - uds_security_send_key: valid key acceptance, invalid key rejection,
 *       attempt counter increment, lockout engagement after MAX_ATTEMPTS
 *     - uds_security_is_unlocked: level query after unlock/lock
 *     - uds_security_reset: clears level, preserves lockout
 *     - uds_security_tick_1ms: lockout countdown, lockout expiry
 *
 * SECURITY MODEL (from uds_security.c):
 *   - Odd sub-function = RequestSeed (0x01, 0x03, ...)
 *   - Even sub-function = SendKey (0x02, 0x04, ...)
 *   - active_level stores the SEED sub-function value on unlock
 *     (not the KEY sub-function)
 *   - Already-unlocked at a level returns all-zero seed per ISO 14229-1
 *   - After MAX_ATTEMPTS (3) wrong keys, locked_out = true for LOCKOUT_MS
 *
 * KEY ALGORITHM (test stub): xor seed bytes with 0xAA.
 *
 * FRAMEWORK: Zephyr Ztest
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stddef.h>
#include <stdbool.h>

#include "uds_security.h"
#include "uds_types.h"

/* =========================================================================
 * Test key algorithm stub
 * ========================================================================= */

/** XOR-0xAA algorithm — simplest possible stub for testing. */
static uds_status_t test_seed_generate(
    uint8_t  security_level,
    uint8_t *seed_buf,
    uint8_t  seed_buf_len,
    uint8_t *out_seed_len)
{
    (void)security_level;
    if ((seed_buf == NULL) || (out_seed_len == NULL)) {
        return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE;
    }
    uint8_t len = (seed_buf_len < UDS_SECURITY_SEED_LEN)
                ? seed_buf_len
                : (uint8_t)UDS_SECURITY_SEED_LEN;
    for (uint8_t i = 0U; i < len; i++) {
        seed_buf[i] = (uint8_t)(0x10U + i);  /* Deterministic: 0x10,0x11,0x12,0x13 */
    }
    *out_seed_len = len;
    return UDS_STATUS_OK;
}

static bool test_key_validate(
    uint8_t        security_level,
    const uint8_t *seed,
    uint8_t        seed_len,
    const uint8_t *key,
    uint8_t        key_len)
{
    /* [P1-SEC FIX] seed_len (8) != key_len (4) — accept seed_len >= key_len */
    (void)security_level;
    if ((seed == NULL) || (key == NULL)) {
        return false;
    }
    if ((seed_len == 0U) || (key_len == 0U) || (seed_len < key_len)) {
        return false;
    }
    /* Valid key = first key_len seed bytes XOR 0xAA */
    for (uint8_t i = 0U; i < key_len; i++) {
        if (key[i] != (uint8_t)(seed[i] ^ 0xAAU)) {
            return false;
        }
    }
    return true;
}

/** Produce the correct key for the current seed.
 * [P1-SEC FIX] key = UDS_SECURITY_KEY_LEN (4) bytes; seed may be 8 bytes. */
static void compute_correct_key(const uint8_t *seed, uint8_t seed_len,
                                 uint8_t *key_out)
{
    uint8_t klen = (seed_len < (uint8_t)UDS_SECURITY_KEY_LEN)
                   ? seed_len : (uint8_t)UDS_SECURITY_KEY_LEN;
    for (uint8_t i = 0U; i < klen; i++) {
        key_out[i] = (uint8_t)(seed[i] ^ 0xAAU);
    }
}

/* =========================================================================
 * Helper: initialise a fresh security context
 * ========================================================================= */

static uds_status_t default_sec_init(uds_security_ctx_t *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,  /* Short for test speed */
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = test_seed_generate,
    };
    return uds_security_init(ctx, &k_cfg);
}

/** Request seed at level 1, get the seed bytes out. */
static uds_status_t do_seed_request(uds_security_ctx_t *ctx,
                                     uint8_t *seed_out,
                                     uint8_t *seed_len_out)
{
    return uds_security_request_seed(ctx, UDS_SEC_LEVEL_1_SEED,
                                     seed_out, UDS_SECURITY_SEED_LEN,
                                     seed_len_out);
}

/** Full unlock sequence for level 1: request seed then send correct key. */
static uds_status_t do_full_unlock(uds_security_ctx_t *ctx)
{
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    uds_status_t rc = do_seed_request(ctx, seed, &seed_len);
    if (rc != UDS_STATUS_OK) {
        return rc;
    }
    /* [P1-SEC FIX] key buffer = KEY_LEN (4); send KEY_LEN bytes */
    uint8_t key[UDS_SECURITY_KEY_LEN];
    compute_correct_key(seed, seed_len, key);
    return uds_security_send_key(ctx, UDS_SEC_LEVEL_1_KEY, key,
                                 (uint8_t)UDS_SECURITY_KEY_LEN);
}

/* =========================================================================
 * [EDS#196] Mock nvm_load_cb — return value fully controlled by each test,
 * independent of the real uds_security_nvm.c / nvm_store mock chain
 * (test_phase3_nvm_security.c already covers that real integration; these
 * tests are about uds_security_init()'s decision logic given *any*
 * nvm_load_cb result, so a hand-controlled mock is the more direct fit).
 * ========================================================================= */

static uds_status_t s_nvm_load_rc;

static uds_status_t mock_nvm_load(uint8_t *out_attempts, uint32_t *out_lockout_ms)
{
    *out_attempts   = 0U;
    *out_lockout_ms = 0U;
    return s_nvm_load_rc;
}

/* =========================================================================
 * Test suite: uds_security_init
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_init, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-INIT-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_init, test_null_ctx)
{
    static const uds_security_cfg_t cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 10000U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = test_seed_generate,
    };
    zassert_equal(uds_security_init(NULL, &cfg), UDS_STATUS_ERR_NULL_PTR,
                  "NULL ctx must fail");
}

/**
 * TC-SEC-INIT-002: NULL cfg → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_init, test_null_cfg)
{
    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_init(&ctx, NULL), UDS_STATUS_ERR_NULL_PTR,
                  "NULL cfg must fail");
}

/**
 * TC-SEC-INIT-003: NULL key_validate_cb → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_security_init, test_null_key_cb)
{
    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    static const uds_security_cfg_t cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 10000U,
        .key_validate_cb  = NULL,   /* Missing */
        .seed_generate_cb = test_seed_generate,
    };
    zassert_equal(uds_security_init(&ctx, &cfg), UDS_STATUS_ERR_INVALID_PARAM,
                  "NULL key_validate_cb must be rejected");
}

/**
 * TC-SEC-INIT-004: NULL seed_generate_cb → UDS_STATUS_ERR_INVALID_PARAM.
 */
ZTEST(test_uds_security_init, test_null_seed_cb)
{
    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    static const uds_security_cfg_t cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 10000U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = NULL,   /* Missing */
    };
    zassert_equal(uds_security_init(&ctx, &cfg), UDS_STATUS_ERR_INVALID_PARAM,
                  "NULL seed_generate_cb must be rejected");
}

/**
 * TC-SEC-INIT-005: Happy path → OK, initial state is locked, level = UNLOCKED.
 */
ZTEST(test_uds_security_init, test_happy_path)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init must succeed");
    zassert_true(ctx.initialized, "initialized must be set");
    zassert_equal(ctx.active_level, (uint8_t)UDS_SEC_LEVEL_UNLOCKED,
                  "initial level must be UNLOCKED (0)");
    zassert_false(ctx.locked_out, "must not be locked out initially");
    zassert_equal(ctx.failed_attempts, 0U, "no failed attempts initially");
}

/**
 * TC-SEC-INIT-006: Double init → UDS_STATUS_ERR_ALREADY_INITIALIZED.
 */
ZTEST(test_uds_security_init, test_double_init)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "first init must succeed");
    /* Call init again WITHOUT zeroing ctx — must detect already-initialized */
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = test_seed_generate,
    };
    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_ERR_ALREADY_INITIALIZED,
                  "double init must fail");
}

/**
 * TC-SEC-INIT-007: [EDS#196] Genuine NVM load fault, nvm_load_fail_closed
 *                  left at its default (false) → fail OPEN. Unchanged
 *                  behavior from before this field existed: zero counter,
 *                  not locked out, SecurityAccess usable.
 */
ZTEST(test_uds_security_init, test_nvm_load_error_default_fails_open)
{
    s_nvm_load_rc = UDS_STATUS_ERR_PLATFORM;  /* genuine fault, not first-boot */

    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = test_seed_generate,
        .nvm_load_cb      = mock_nvm_load,
        /* .nvm_load_fail_closed left unset -> false (the default) */
    };

    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK, "init must succeed");
    zassert_false(ctx.locked_out,
                  "default posture (fail-open) must NOT lock out on a genuine NVM fault");
    zassert_equal(ctx.failed_attempts, 0U,
                  "default posture must start the attempt counter at zero");
}

/**
 * TC-SEC-INIT-008: [EDS#196] Genuine NVM load fault, nvm_load_fail_closed
 *                  explicitly true → fail CLOSED. SecurityAccess locked
 *                  out for the rest of this power cycle.
 */
ZTEST(test_uds_security_init, test_nvm_load_error_fail_closed_locks_out)
{
    s_nvm_load_rc = UDS_STATUS_ERR_PLATFORM;  /* genuine fault, not first-boot */

    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    static const uds_security_cfg_t k_cfg = {
        .max_attempts          = 3U,
        .lockout_ms             = 100U,
        .key_validate_cb        = test_key_validate,
        .seed_generate_cb       = test_seed_generate,
        .nvm_load_cb            = mock_nvm_load,
        .nvm_load_fail_closed   = true,
    };

    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK,
                  "init itself must still succeed -- fail-closed locks SecurityAccess, "
                  "not the stack");
    zassert_true(ctx.locked_out,
                  "fail-closed posture must lock out on a genuine NVM fault");
    zassert_equal(ctx.lockout_timer_ms, UINT32_MAX,
                  "fail-closed lockout must be effectively permanent for this boot, "
                  "not a short timer that quietly expires");

    /* And SecurityAccess must actually be unusable, not just the flag set. */
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    zassert_equal(do_seed_request(&ctx, seed, &seed_len),
                  UDS_STATUS_ERR_SEC_DELAY_ACTIVE,
                  "seed request must be rejected while fail-closed lockout is active");
}

/**
 * TC-SEC-INIT-009: [EDS#196] First-boot (ERR_DID_NOT_FOUND) must NOT be
 *                  treated as a fault by nvm_load_fail_closed, even when
 *                  the flag is true -- "no data yet" is expected and safe,
 *                  not a reason to lock a brand-new ECU out of diagnostics.
 */
ZTEST(test_uds_security_init, test_nvm_first_boot_unaffected_by_fail_closed)
{
    s_nvm_load_rc = UDS_STATUS_ERR_DID_NOT_FOUND;  /* first boot, no persisted data */

    uds_security_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    static const uds_security_cfg_t k_cfg = {
        .max_attempts          = 3U,
        .lockout_ms             = 100U,
        .key_validate_cb        = test_key_validate,
        .seed_generate_cb       = test_seed_generate,
        .nvm_load_cb            = mock_nvm_load,
        .nvm_load_fail_closed   = true,
    };

    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK, "init must succeed");
    zassert_false(ctx.locked_out,
                  "first boot must never lock out, even with fail_closed = true");
    zassert_equal(ctx.failed_attempts, 0U, "first boot must start at zero attempts");
}

/* =========================================================================
 * Test suite: uds_security_request_seed
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_seed, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-SEED-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_seed, test_null_ctx)
{
    uint8_t seed[4]; uint8_t len;
    zassert_equal(uds_security_request_seed(NULL, 0x01U, seed, 4U, &len),
                  UDS_STATUS_ERR_NULL_PTR, "NULL ctx must fail");
}

/**
 * TC-SEC-SEED-002: NULL seed_buf → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_seed, test_null_seed_buf)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    uint8_t len;
    zassert_equal(uds_security_request_seed(&ctx, 0x01U, NULL, 4U, &len),
                  UDS_STATUS_ERR_NULL_PTR, "NULL seed_buf must fail");
}

/**
 * TC-SEC-SEED-003: Valid seed request → OK, seed is non-zero.
 */
ZTEST(test_uds_security_seed, test_seed_generated)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    uint8_t seed[UDS_SECURITY_SEED_LEN] = { 0 };
    uint8_t seed_len = 0U;
    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_OK, "Seed request must succeed");
    zassert_equal(seed_len, (uint8_t)UDS_SECURITY_SEED_LEN, "Seed length mismatch");
    zassert_true(ctx.seed_pending, "seed_pending must be set after seed request");

    /* Our test generator produces deterministic non-zero seeds */
    zassert_equal(seed[0], 0x10U, "seed[0] mismatch (test generator)");
    zassert_equal(seed[1], 0x11U, "seed[1] mismatch");
}

/**
 * TC-SEC-SEED-004: Level already unlocked → returns all-zero seed per ISO 14229-1.
 */
ZTEST(test_uds_security_seed, test_already_unlocked_returns_zero_seed)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    /* Unlock level 1 */
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "Unlock must succeed");

    /* Request seed again for the same level */
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    memset(seed, 0xFFU, sizeof(seed));
    uint8_t seed_len = 0U;
    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_OK, "Seed request for unlocked level must succeed");

    /* All bytes must be zero (already unlocked indicator) */
    for (uint8_t i = 0U; i < seed_len; i++) {
        zassert_equal(seed[i], 0x00U,
                      "Seed must be zero for already-unlocked level");
    }
}

/**
 * TC-SEC-SEED-005: Request seed while locked out → UDS_STATUS_ERR_SEC_DELAY_ACTIVE (NRC 0x37).
 */
ZTEST(test_uds_security_seed, test_lockout_blocks_seed_request)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    /* Trigger lockout with 3 bad keys */
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    do_seed_request(&ctx, seed, &seed_len);

    uint8_t bad_key[UDS_SECURITY_KEY_LEN]  /* [P1-SEC FIX] key=4 bytes */ = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    for (int i = 0; i < 3; i++) {
        do_seed_request(&ctx, seed, &seed_len);
        uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, bad_key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "Must be locked out after 3 bad keys");

    /* Now seed request must fail */
    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_ERR_SEC_DELAY_ACTIVE,
                  "Seed request during lockout must fail");
}

/** Supports level 1 only, as an application with one level would. */
static uds_status_t stub_seed_level1_only(
    uint8_t  security_level,
    uint8_t *seed_buf,
    uint8_t  seed_buf_len,
    uint8_t *out_seed_len)
{
    if (security_level != UDS_SEC_LEVEL_1_SEED) {
        return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }
    return test_seed_generate(security_level, seed_buf, seed_buf_len, out_seed_len);
}

/** Refuses every request, as a production build with no TRNG does. */
static uds_status_t stub_seed_unavailable(
    uint8_t  security_level,
    uint8_t *seed_buf,
    uint8_t  seed_buf_len,
    uint8_t *out_seed_len)
{
    (void)security_level; (void)seed_buf; (void)seed_buf_len; (void)out_seed_len;
    return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE;
}

/*
 * [EDS#485] An unsupported level is an unsupported securityAccessType: NRC
 * 0x12, with nothing left pending and no attempt consumed. It used to be 0x22
 * like any other refusal.
 */
ZTEST(test_uds_security_seed, test_unsupported_level_is_subfunction_not_sup)
{
    uds_security_ctx_t ctx;
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = stub_seed_level1_only,
    };
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;

    memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK, "init failed");

    uds_status_t rc = uds_security_request_seed(&ctx, 0x05U, seed,
                                                UDS_SECURITY_SEED_LEN, &seed_len);
    zassert_equal(rc, UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP,
                  "Unsupported level must be SUBFUNCTION_NOT_SUP (NRC 0x12, EDS#485)");
    zassert_false(ctx.seed_pending, "No seed may be left pending");
    zassert_equal(ctx.failed_attempts, 0U, "An unsupported level must not consume an attempt");

    zassert_equal(do_seed_request(&ctx, seed, &seed_len), UDS_STATUS_OK,
                  "A supported level must still get a seed");
}

/* Any other seed failure stays NRC 0x22 (EDS#446). */
ZTEST(test_uds_security_seed, test_other_seed_failure_is_conditions_not_correct)
{
    uds_security_ctx_t ctx;
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = stub_seed_unavailable,
    };
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;

    memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK, "init failed");
    zassert_equal(do_seed_request(&ctx, seed, &seed_len), UDS_STATUS_ERR_CONDITIONS_NOT_MET,
                  "A seed the server cannot produce must stay NRC 0x22");
}

/** Seed whose only non-zero byte is the first one. */
static uds_status_t stub_seed_first_byte_only(
    uint8_t  security_level,
    uint8_t *seed_buf,
    uint8_t  seed_buf_len,
    uint8_t *out_seed_len)
{
    (void)security_level;
    memset(seed_buf, 0, seed_buf_len);
    seed_buf[0] = 0x5AU;
    *out_seed_len = (uint8_t)UDS_SECURITY_SEED_LEN;
    return UDS_STATUS_OK;
}

/*
 * [EDS#795] [SEC-ENTROPY-01] The all-zero check reads every seed byte, the
 * first one included: 5A 00 .. 00 is a usable seed, not a broken RNG. A scan
 * that started at byte 1 refused it (mutant that survived the scoping sample).
 */
ZTEST(test_uds_security_seed, test_seed_nonzero_only_in_first_byte_is_accepted)
{
    uds_security_ctx_t ctx;
    static const uds_security_cfg_t k_cfg = {
        .max_attempts     = 3U,
        .lockout_ms       = 100U,
        .key_validate_cb  = test_key_validate,
        .seed_generate_cb = stub_seed_first_byte_only,
    };
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;

    memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_init(&ctx, &k_cfg), UDS_STATUS_OK, "init failed");
    zassert_equal(do_seed_request(&ctx, seed, &seed_len), UDS_STATUS_OK,
                  "5A 00 .. 00 is not an all-zero seed");
    zassert_equal(seed[0], 0x5AU, "seed returned as generated");
    zassert_true(ctx.seed_pending, "a key is now expected");
}

/*
 * [EDS#795] An even sub-function is sendKey: request_seed refuses it before
 * any seed is generated. A level check that always said "seed level" handed
 * out a seed for 27 02 (mutant that survived the scoping sample).
 */
ZTEST(test_uds_security_seed, test_key_level_is_not_a_seed_request)
{
    uds_security_ctx_t ctx;
    uint8_t seed[UDS_SECURITY_SEED_LEN] = { 0 };
    uint8_t seed_len = 0U;

    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    zassert_equal(uds_security_request_seed(&ctx, UDS_SEC_LEVEL_1_KEY, seed,
                                            UDS_SECURITY_SEED_LEN, &seed_len),
                  UDS_STATUS_ERR_INVALID_PARAM, "27 02 is not a seed request");
    zassert_false(ctx.seed_pending, "no seed pending");
    zassert_equal(seed_len, 0U, "no seed returned");
}

/* =========================================================================
 * Test suite: uds_security_send_key
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_send_key, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-KEY-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_send_key, test_null_ctx)
{
    uint8_t key[4] = { 0 };
    zassert_equal(uds_security_send_key(NULL, 0x02U, key, 4U),
                  UDS_STATUS_ERR_NULL_PTR, "NULL ctx must fail");
}

/**
 * TC-SEC-KEY-002: NULL key → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_send_key, test_null_key)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    /*
     * [#151] Must be UDS_SECURITY_SEED_LEN, not 4: do_seed_request() declares
     * the buffer to uds_security_request_seed() as UDS_SECURITY_SEED_LEN
     * bytes, so a 4-byte array here has the stack memcpy 8 bytes into it.
     * Found by the new ASan/UBSan CI job as a stack-buffer-overflow at
     * core/uds_security.c:219 — it had been silently corrupting this frame on
     * every run. The stack itself is correct: it rejects an honestly-declared
     * short buffer with UDS_STATUS_ERR_BUFFER_OVERFLOW. Every other seed
     * buffer in this suite already uses the macro.
     */
    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, NULL, 4U),
                  UDS_STATUS_ERR_NULL_PTR, "NULL key must fail");
}

/**
 * TC-SEC-KEY-003: Key without prior seed request
 *                 → UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE (ISO 14229-1: seed must be
 *                   requested before a key can be submitted; maps to NRC 0x24).
 */
ZTEST(test_uds_security_send_key, test_key_without_seed)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    uint8_t key[4] = { 0xBAU, 0xBBU, 0xBCU, 0xBDU };
    uds_status_t rc = uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, key, 4U);
    /* ISO 14229-1 §10.4.1: key submitted with no pending seed → ERR_SEC_SEED_UNAVAILABLE.
     * uds_server maps this to NRC 0x24 (requestSequenceError). */
    zassert_equal(rc, UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE,
                  "Key without prior seed must return SEC_SEED_UNAVAILABLE");
}

/**
 * TC-SEC-KEY-004: Correct key → OK, level unlocked.
 */
ZTEST(test_uds_security_send_key, test_correct_key_unlocks)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "Full unlock must succeed");

    bool unlocked = false;
    uds_security_is_unlocked(&ctx, UDS_SEC_LEVEL_1_SEED, &unlocked);
    zassert_true(unlocked, "Level must be unlocked after correct key");
    zassert_equal(ctx.failed_attempts, 0U, "Failed attempts must be 0 after unlock");
}

/**
 * TC-SEC-KEY-005: Wrong key → UDS_STATUS_ERR_SEC_INVALID_KEY, counter increments.
 */
ZTEST(test_uds_security_send_key, test_wrong_key_increments_counter)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    do_seed_request(&ctx, seed, &seed_len);

    uint8_t wrong_key[UDS_SECURITY_KEY_LEN]  /* [P1-SEC FIX] key=4 bytes */ = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    uds_status_t rc = uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY,
                                             wrong_key, seed_len);
    zassert_equal(rc, UDS_STATUS_ERR_SEC_INVALID_KEY,
                  "Wrong key must return ERR_SEC_INVALID_KEY");
    zassert_equal(ctx.failed_attempts, 1U, "Failed attempt counter must be 1");
}

/**
 * [EDS#811] A key of the wrong length: the same NRC source as a wrong key
 * (ERR_SEC_INVALID_KEY, NRC 0x35), counted as a failed attempt, seed consumed.
 * The timing is not equalised and the test does not claim it is.
 */
ZTEST(test_uds_security_send_key, test_wrong_length_key_is_invalid_key_counted_seed_consumed)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    do_seed_request(&ctx, seed, &seed_len);
    zassert_true(ctx.seed_pending, "seed must be pending");

    uint8_t key[UDS_SECURITY_KEY_LEN] = { 0U, 0U, 0U, 0U };
    zassert_equal(uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, key,
                                        (uint8_t)(UDS_SECURITY_KEY_LEN - 1U)),
                  UDS_STATUS_ERR_SEC_INVALID_KEY, "wrong length is an invalid key");
    zassert_equal(ctx.failed_attempts, 1U, "counted as a failed attempt");
    zassert_false(ctx.seed_pending, "seed consumed");
}

/**
 * TC-SEC-KEY-006: 3 wrong keys → lockout engaged.
 *
 * Validates REQ from uds_security_cfg_t.max_attempts (= 3).
 */
ZTEST(test_uds_security_send_key, test_lockout_after_max_attempts)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    uint8_t wrong_key[UDS_SECURITY_KEY_LEN]  /* [P1-SEC FIX] key=4 bytes */ = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };

    for (int attempt = 1; attempt <= 3; attempt++) {
        /* Re-request seed before each key attempt */
        uds_status_t sr = do_seed_request(&ctx, seed, &seed_len);
        if (ctx.locked_out) {
            break;  /* Already locked — stop */
        }
        zassert_equal(sr, UDS_STATUS_OK, "Seed request must succeed");
        uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, wrong_key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out,
                 "Must be locked out after 3 consecutive wrong keys");

    /* 4th attempt must fail immediately */
    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_ERR_SEC_DELAY_ACTIVE,
                  "Request during lockout must return DELAY_ACTIVE (NRC 0x37, EDS#446)");
}

/**
 * TC-SEC-KEY-006b: sendKey while the delay timer runs → SEED_UNAVAILABLE
 * (NRC 0x24). No requestSeed can have been accepted during the delay, so
 * ISO 14229-1:2026 Table 45 gives requestSequenceError, not 0x37 [EDS#446].
 */
ZTEST(test_uds_security_send_key, test_send_key_during_lockout_is_sequence_error)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    uint8_t wrong_key[UDS_SECURITY_KEY_LEN] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };

    for (int attempt = 1; attempt <= 3; attempt++) {
        (void)do_seed_request(&ctx, seed, &seed_len);
        (void)uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, wrong_key,
                                    (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "Must be locked out after 3 wrong keys");

    uds_status_t rc = uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, wrong_key,
                                            (uint8_t)UDS_SECURITY_KEY_LEN);
    zassert_equal(rc, UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE,
                  "sendKey during the delay must be NRC 0x24 (EDS#446)");
}

/**
 * TC-SEC-KEY-007: [P4-SEC-01] Key for wrong level → NRC 0x24 (SEED_UNAVAILABLE,
 *                 EDS#487; was REQUEST_OUT_OF_RANGE), seed consumed,
 *                 failed_attempts incremented.
 *
 * Seeds Level 1, then submits a Level 2 key.  Before the fix the early
 * return left seed_pending = true and failed_attempts = 0, allowing
 * unbounded level probing without triggering lockout.
 */
ZTEST(test_uds_security_send_key, test_wrong_level_key_consumed_as_failed_attempt)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    do_seed_request(&ctx, seed, &seed_len); /* seed pending at level 1 */

    uint8_t key[UDS_SECURITY_KEY_LEN] = { 0x01U, 0x02U, 0x03U, 0x04U };
    /* Submit Level-2 key while Level-1 seed is pending → mismatch */
    uds_status_t rc = uds_security_send_key(&ctx, UDS_SEC_LEVEL_2_KEY,
                                             key, (uint8_t)UDS_SECURITY_KEY_LEN);

    zassert_equal(rc, UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE,
                  "[P4-SEC-01] Level mismatch must be NRC 0x24 (ISO 14229-1:2026 Table 45, EDS#487)");
    zassert_false(ctx.seed_pending,
                  "[P4-SEC-01] Seed must be consumed on level mismatch");
    zassert_equal(ctx.failed_attempts, 1U,
                  "[P4-SEC-01] Failed attempt must be counted on level mismatch");
}

/**
 * TC-SEC-KEY-008: [P4-SEC-01] Three wrong-level submissions → lockout engaged.
 *
 * An attacker probing level/sub-function pairings must trip the lockout
 * counter just like incorrect key values do.
 */
ZTEST(test_uds_security_send_key, test_wrong_level_triggers_lockout)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t seed_len = 0U;
    uint8_t key[UDS_SECURITY_KEY_LEN] = { 0x01U, 0x02U, 0x03U, 0x04U };

    for (int attempt = 1; attempt <= 3; attempt++) {
        uds_status_t sr = do_seed_request(&ctx, seed, &seed_len);
        if (ctx.locked_out) {
            break;
        }
        zassert_equal(sr, UDS_STATUS_OK, "Seed request must succeed");
        uds_security_send_key(&ctx, UDS_SEC_LEVEL_2_KEY,
                              key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }

    zassert_true(ctx.locked_out,
                 "[P4-SEC-01] Must be locked out after 3 wrong-level submissions");

    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_ERR_SEC_DELAY_ACTIVE,
                  "Seed request after wrong-level lockout must return DELAY_ACTIVE (NRC 0x37, EDS#446)");
}

/* =========================================================================
 * Test suite: uds_security_is_unlocked
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_is_unlocked, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-IU-001: After fresh init, level 1 seed = NOT unlocked.
 */
ZTEST(test_uds_security_is_unlocked, test_initially_locked)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    bool unlocked = true;
    zassert_equal(uds_security_is_unlocked(&ctx, UDS_SEC_LEVEL_1_SEED, &unlocked),
                  UDS_STATUS_OK, "is_unlocked must succeed");
    zassert_false(unlocked, "Level must be locked initially");
}

/**
 * Guards of uds_security_is_unlocked(): NULL arguments and an uninitialised context.
 */
ZTEST(test_uds_security_is_unlocked, test_guards)
{
    uds_security_ctx_t ctx;
    bool unlocked = true;

    (void)memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_is_unlocked(NULL, UDS_SEC_LEVEL_1_SEED, &unlocked),
                  UDS_STATUS_ERR_NULL_PTR, "NULL ctx");
    zassert_equal(uds_security_is_unlocked(&ctx, UDS_SEC_LEVEL_1_SEED, NULL),
                  UDS_STATUS_ERR_NULL_PTR, "NULL out");
    zassert_equal(uds_security_is_unlocked(&ctx, UDS_SEC_LEVEL_1_SEED, &unlocked),
                  UDS_STATUS_ERR_NOT_INITIALIZED, "uninitialised ctx");
}

/**
 * TC-SEC-IU-002: After full unlock, level 1 seed IS unlocked.
 */
ZTEST(test_uds_security_is_unlocked, test_unlocked_after_correct_key)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "unlock failed");
    bool unlocked = false;
    uds_security_is_unlocked(&ctx, UDS_SEC_LEVEL_1_SEED, &unlocked);
    zassert_true(unlocked, "Level must be unlocked");
}

/* =========================================================================
 * Test suite: uds_security_reset
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_reset, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-RST-001: Reset clears active_level back to UNLOCKED sentinel (0).
 */
ZTEST(test_uds_security_reset, test_reset_clears_level)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "unlock failed");

    zassert_equal(uds_security_reset(&ctx), UDS_STATUS_OK, "reset must succeed");
    zassert_equal(ctx.active_level, (uint8_t)UDS_SEC_LEVEL_UNLOCKED,
                  "active_level must be cleared to UNLOCKED");
    zassert_false(ctx.seed_pending, "seed_pending must be cleared");
}

/**
 * TC-SEC-RST-002: Reset does NOT clear lockout (per implementation comment).
 */
ZTEST(test_uds_security_reset, test_reset_preserves_lockout)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    /* Trigger lockout */
    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    uint8_t bad_key[UDS_SECURITY_KEY_LEN]  /* [P1-SEC FIX] key=4 bytes */ = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    for (int i = 0; i < 3; i++) {
        do_seed_request(&ctx, seed, &seed_len);
        if (ctx.locked_out) break;
        uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, bad_key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "Must be locked out");

    uds_security_reset(&ctx);
    /* Lockout intentionally preserved across session reset per uds_security.c */
    zassert_true(ctx.locked_out, "Lockout must survive security reset");
}

/* =========================================================================
 * Test suite: uds_security_tick_1ms — lockout expiry
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_tick, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SEC-TICK-001: NULL ctx → UDS_STATUS_ERR_NULL_PTR.
 */
ZTEST(test_uds_security_tick, test_null_ctx)
{
    zassert_equal(uds_security_tick_1ms(NULL), UDS_STATUS_ERR_NULL_PTR,
                  "NULL ctx must fail");
}

/**
 * TC-SEC-TICK-002: Lockout expires after lockout_ms ticks.
 *
 * Uses lockout_ms = 100 (set in default_sec_init for test speed).
 */
ZTEST(test_uds_security_tick, test_lockout_expires)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    /* Trigger lockout */
    uint8_t seed[UDS_SECURITY_SEED_LEN]; uint8_t seed_len;
    uint8_t bad_key[UDS_SECURITY_KEY_LEN]  /* [P1-SEC FIX] key=4 bytes */ = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    for (int i = 0; i < 3; i++) {
        do_seed_request(&ctx, seed, &seed_len);
        if (ctx.locked_out) break;
        uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, bad_key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "Must be locked out");

    /* Tick through lockout period (100 ms + margin) */
    for (int i = 0; i <= 102; i++) {
        uds_security_tick_1ms(&ctx);
    }
    zassert_false(ctx.locked_out, "Lockout must expire after lockout_ms ticks");

    /* Should now be able to request seed again */
    uds_status_t rc = do_seed_request(&ctx, seed, &seed_len);
    zassert_equal(rc, UDS_STATUS_OK,
                  "Seed request must succeed after lockout expires");
}

/**
 * TC-SEC-TICK-003: Timer does not underflow below zero.
 */
ZTEST(test_uds_security_tick, test_no_underflow_when_not_locked)
{
    uds_security_ctx_t ctx;
    zassert_equal(default_sec_init(&ctx), UDS_STATUS_OK, "init failed");

    /* Tick many times with no lockout active */
    for (int i = 0; i < 200; i++) {
        uds_status_t rc = uds_security_tick_1ms(&ctx);
        zassert_equal(rc, UDS_STATUS_OK, "Tick must return OK when not locked");
    }
    zassert_false(ctx.locked_out, "Must remain unlocked");
}

/* =========================================================================
 * Survivor tests (weekly Mull run, E2): the security state after init, lockout,
 * unlock, reset and tick. Each assertion kills a mutant that set a field to a
 * different constant or flipped a comparison.
 * ========================================================================= */

ZTEST_SUITE(test_uds_security_state, NULL, NULL, NULL, NULL, NULL);

/* A seed generator whose behaviour the test picks. */
static int s_gen_mode;   /* 0 normal, 1 fail, 2 all zero, 3 zero up to seed_len, byte after it set */

static uds_status_t gen_ctl(uint8_t level, uint8_t *buf, uint8_t buf_len, uint8_t *out_len)
{
    (void)level;
    (void)buf_len;
    if (s_gen_mode == 1) {
        return UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE;
    }
    (void)memset(buf, 0, (size_t)UDS_SECURITY_SEED_LEN);
    if (s_gen_mode == 3) {
        buf[3] = 0x55U;          /* the byte just past seed_len = 3 */
        *out_len = 3U;
        return UDS_STATUS_OK;
    }
    if (s_gen_mode == 0) {
        for (uint8_t i = 0U; i < (uint8_t)UDS_SECURITY_SEED_LEN; i++) {
            buf[i] = (uint8_t)(0x10U + i);
        }
    }
    *out_len = (uint8_t)UDS_SECURITY_SEED_LEN;
    return UDS_STATUS_OK;
}

static uds_status_t init_ctl(uds_security_ctx_t *ctx, uint32_t lockout_ms)
{
    uds_security_cfg_t cfg;
    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.max_attempts     = 3U;
    cfg.lockout_ms       = lockout_ms;
    cfg.key_validate_cb  = test_key_validate;
    cfg.seed_generate_cb = gen_ctl;
    (void)memset(ctx, 0, sizeof(*ctx));
    s_gen_mode = 0;
    return uds_security_init(ctx, &cfg);
}

static uds_status_t nvm_load_ok_writes_nothing(uint8_t *a, uint32_t *l)
{
    (void)a;
    (void)l;
    return UDS_STATUS_OK;
}

static uds_status_t seed1(uds_security_ctx_t *ctx, uint8_t level)
{
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t len = 0U;
    return uds_security_request_seed(ctx, level, seed, UDS_SECURITY_SEED_LEN, &len);
}

ZTEST(test_uds_security_state, test_init_default_and_configured_lockout)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 0U), UDS_STATUS_OK, "");
    zassert_equal(ctx.pending_level, 0U, "");
    zassert_equal(ctx.seed_len, 0U, "");
    zassert_equal(ctx.lockout_timer_ms, 0U, "");
    zassert_false(ctx.locked_out, "");
    zassert_equal(ctx.lockout_duration_ms, (uint32_t)UDS_SECURITY_LOCKOUT_MS,
                  "lockout_ms 0 selects the default");
    zassert_equal(init_ctl(&ctx, 1U), UDS_STATUS_OK, "");
    zassert_equal(ctx.lockout_duration_ms, 1U, "a configured lockout of 1 ms is used");
}

ZTEST(test_uds_security_state, test_nvm_load_ok_without_outputs_starts_clean)
{
    uds_security_ctx_t ctx;
    uds_security_cfg_t cfg;

    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.max_attempts     = 3U;
    cfg.key_validate_cb  = test_key_validate;
    cfg.seed_generate_cb = test_seed_generate;
    cfg.nvm_load_cb      = nvm_load_ok_writes_nothing;
    (void)memset(&ctx, 0, sizeof(ctx));
    zassert_equal(uds_security_init(&ctx, &cfg), UDS_STATUS_OK, "");
    zassert_equal(ctx.failed_attempts, 0U, "an unwritten attempt count is 0");
    zassert_false(ctx.locked_out, "an unwritten lockout is 0: not locked");
    zassert_equal(ctx.lockout_timer_ms, 0U, "");
}

ZTEST(test_uds_security_state, test_already_unlocked_seed_clears_pending)
{
    uds_security_ctx_t ctx;
    uint8_t seed[UDS_SECURITY_SEED_LEN];
    uint8_t len = 0U;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "");
    /* A level 2 seed leaves a pending seed; the already-unlocked answer for level 1 clears it. */
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_2_SEED), UDS_STATUS_OK, "");
    zassert_true(ctx.seed_pending, "");
    zassert_equal(ctx.pending_level, UDS_SEC_LEVEL_2_SEED, "");
    zassert_equal(uds_security_request_seed(&ctx, UDS_SEC_LEVEL_1_SEED, seed,
                  UDS_SECURITY_SEED_LEN, &len), UDS_STATUS_OK, "");
    zassert_equal(len, (uint8_t)UDS_SECURITY_SEED_LEN, "the all-zero seed has the full length");
    for (uint8_t i = 0U; i < len; i++) {
        zassert_equal(seed[i], 0U, "all-zero seed");
    }
    zassert_false(ctx.seed_pending, "no key exchange is pending");
    zassert_equal(ctx.pending_level, 0U, "");
}

ZTEST(test_uds_security_state, test_failed_seed_clears_pending)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_OK, "");
    zassert_true(ctx.seed_pending, "");

    s_gen_mode = 1;     /* the generator fails */
    zassert_not_equal(seed1(&ctx, UDS_SEC_LEVEL_2_SEED), UDS_STATUS_OK, "");
    zassert_false(ctx.seed_pending, "");
    zassert_equal(ctx.pending_level, 0U, "a failed seed leaves no pending level");
}

ZTEST(test_uds_security_state, test_zero_seed_refused_and_clears_pending)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_OK, "");
    s_gen_mode = 2;     /* all-zero seed */
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_2_SEED), UDS_STATUS_ERR_CONDITIONS_NOT_MET, "");
    zassert_false(ctx.seed_pending, "");
    zassert_equal(ctx.pending_level, 0U, "");
}

/* seed_len 3 and a non-zero byte at index 3: the all-zero check looks at seed_len bytes only. */
ZTEST(test_uds_security_state, test_zero_check_stops_at_seed_len)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    s_gen_mode = 3;
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_ERR_CONDITIONS_NOT_MET, "");
}

ZTEST(test_uds_security_state, test_lockout_by_wrong_keys_sets_timer_and_clears_counter)
{
    uds_security_ctx_t ctx;
    uint8_t bad[UDS_SECURITY_KEY_LEN] = { 0U, 0U, 0U, 0U };

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    for (uint8_t n = 0U; n < 3U; n++) {
        zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_OK, "");
        (void)uds_security_send_key(&ctx, UDS_SEC_LEVEL_1_KEY, bad, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "");
    zassert_equal(ctx.lockout_timer_ms, 100U, "the timer starts at the configured delay");
    zassert_equal(ctx.failed_attempts, 0U, "the counter restarts after the lockout");
}

ZTEST(test_uds_security_state, test_lockout_by_wrong_level_keys_sets_timer_and_clears_counter)
{
    uds_security_ctx_t ctx;
    uint8_t key[UDS_SECURITY_KEY_LEN] = { 0U, 0U, 0U, 0U };

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    for (uint8_t n = 0U; n < 3U; n++) {
        zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_OK, "");
        /* a Level 2 key for a Level 1 seed */
        (void)uds_security_send_key(&ctx, UDS_SEC_LEVEL_2_KEY, key, (uint8_t)UDS_SECURITY_KEY_LEN);
    }
    zassert_true(ctx.locked_out, "");
    zassert_equal(ctx.lockout_timer_ms, 100U, "");
    zassert_equal(ctx.failed_attempts, 0U, "");
}

ZTEST(test_uds_security_state, test_unlock_consumes_pending_seed)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(do_full_unlock(&ctx), UDS_STATUS_OK, "");
    zassert_equal(ctx.pending_level, 0U, "");
    zassert_false(ctx.seed_pending, "");
    zassert_equal(ctx.failed_attempts, 0U, "");
}

ZTEST(test_uds_security_state, test_reset_clears_pending_seed)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(seed1(&ctx, UDS_SEC_LEVEL_1_SEED), UDS_STATUS_OK, "");
    zassert_true(ctx.seed_pending, "");
    zassert_not_equal(ctx.seed_len, 0U, "");
    zassert_equal(uds_security_reset(&ctx), UDS_STATUS_OK, "");
    zassert_false(ctx.seed_pending, "");
    zassert_equal(ctx.pending_level, 0U, "");
    zassert_equal(ctx.seed_len, 0U, "");
}

ZTEST(test_uds_security_state, test_tick_counts_down_and_releases_at_zero)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    ctx.locked_out       = true;
    ctx.lockout_timer_ms = 2U;
    zassert_equal(uds_security_tick_1ms(&ctx), UDS_STATUS_OK, "");
    zassert_equal(ctx.lockout_timer_ms, 1U, "");
    zassert_true(ctx.locked_out, "still locked with 1 ms left");
    zassert_equal(uds_security_tick_1ms(&ctx), UDS_STATUS_OK, "");
    zassert_equal(ctx.lockout_timer_ms, 0U, "");
    zassert_false(ctx.locked_out, "released at 0");
}

/* The state locked_out with a timer of 0 is not reached by the code; the tick must still not
 * count below 0. */
ZTEST(test_uds_security_state, test_tick_does_not_underflow_at_zero)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    ctx.locked_out       = true;
    ctx.lockout_timer_ms = 0U;
    zassert_equal(uds_security_tick_1ms(&ctx), UDS_STATUS_OK, "");
    zassert_equal(ctx.lockout_timer_ms, 0U, "");
}

#if EDS_AUTH_ENABLED
/* The failure counting of the 0x29 path: the same lockout as a wrong key. */
ZTEST(test_uds_security_state, test_count_failed_attempt_lockout)
{
    uds_security_ctx_t ctx;

    zassert_equal(init_ctl(&ctx, 100U), UDS_STATUS_OK, "");
    zassert_equal(uds_security_count_failed_attempt(&ctx), UDS_STATUS_OK, "");
    zassert_equal(ctx.failed_attempts, 1U, "");
    zassert_equal(uds_security_count_failed_attempt(&ctx), UDS_STATUS_OK, "");
    zassert_equal(uds_security_count_failed_attempt(&ctx), UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED, "");
    zassert_true(ctx.locked_out, "");
    zassert_equal(ctx.lockout_timer_ms, 100U, "");
    zassert_equal(ctx.failed_attempts, 0U, "");
}
#endif

/* =========================================================================
 * AUTO-GENERATED: run_all_tests — wires ZTEST functions into Unity runner
 * ========================================================================= */

extern void test_uds_security_init__test_null_ctx(void);
extern void test_uds_security_init__test_null_cfg(void);
extern void test_uds_security_init__test_null_key_cb(void);
extern void test_uds_security_init__test_null_seed_cb(void);
extern void test_uds_security_init__test_happy_path(void);
extern void test_uds_security_init__test_double_init(void);
extern void test_uds_security_init__test_nvm_load_error_default_fails_open(void);
extern void test_uds_security_init__test_nvm_load_error_fail_closed_locks_out(void);
extern void test_uds_security_init__test_nvm_first_boot_unaffected_by_fail_closed(void);
extern void test_uds_security_seed__test_null_ctx(void);
extern void test_uds_security_seed__test_null_seed_buf(void);
extern void test_uds_security_seed__test_seed_generated(void);
extern void test_uds_security_seed__test_already_unlocked_returns_zero_seed(void);
extern void test_uds_security_seed__test_lockout_blocks_seed_request(void);
extern void test_uds_security_send_key__test_null_ctx(void);
extern void test_uds_security_send_key__test_null_key(void);
extern void test_uds_security_send_key__test_key_without_seed(void);
extern void test_uds_security_send_key__test_correct_key_unlocks(void);
extern void test_uds_security_send_key__test_wrong_key_increments_counter(void);
extern void test_uds_security_send_key__test_wrong_length_key_is_invalid_key_counted_seed_consumed(void);
extern void test_uds_security_send_key__test_lockout_after_max_attempts(void);
extern void test_uds_security_is_unlocked__test_guards(void);
extern void test_uds_security_send_key__test_send_key_during_lockout_is_sequence_error(void);
extern void test_uds_security_send_key__test_wrong_level_key_consumed_as_failed_attempt(void);
extern void test_uds_security_send_key__test_wrong_level_triggers_lockout(void);
extern void test_uds_security_is_unlocked__test_initially_locked(void);
extern void test_uds_security_is_unlocked__test_unlocked_after_correct_key(void);
extern void test_uds_security_reset__test_reset_clears_level(void);
extern void test_uds_security_reset__test_reset_preserves_lockout(void);
extern void test_uds_security_tick__test_null_ctx(void);
extern void test_uds_security_tick__test_lockout_expires(void);
extern void test_uds_security_tick__test_no_underflow_when_not_locked(void);

extern void test_uds_security_state__test_init_default_and_configured_lockout(void);
extern void test_uds_security_state__test_nvm_load_ok_without_outputs_starts_clean(void);
extern void test_uds_security_state__test_already_unlocked_seed_clears_pending(void);
extern void test_uds_security_state__test_failed_seed_clears_pending(void);
extern void test_uds_security_state__test_zero_seed_refused_and_clears_pending(void);
extern void test_uds_security_state__test_zero_check_stops_at_seed_len(void);
extern void test_uds_security_state__test_lockout_by_wrong_keys_sets_timer_and_clears_counter(void);
extern void test_uds_security_state__test_lockout_by_wrong_level_keys_sets_timer_and_clears_counter(void);
extern void test_uds_security_state__test_unlock_consumes_pending_seed(void);
extern void test_uds_security_state__test_reset_clears_pending_seed(void);
extern void test_uds_security_state__test_tick_counts_down_and_releases_at_zero(void);
extern void test_uds_security_state__test_tick_does_not_underflow_at_zero(void);
#if EDS_AUTH_ENABLED
extern void test_uds_security_state__test_count_failed_attempt_lockout(void);
#endif

void run_all_tests(void)
{
    RUN_TEST(test_uds_security_init__test_null_ctx);
    RUN_TEST(test_uds_security_init__test_null_cfg);
    RUN_TEST(test_uds_security_init__test_null_key_cb);
    RUN_TEST(test_uds_security_init__test_null_seed_cb);
    RUN_TEST(test_uds_security_init__test_happy_path);
    RUN_TEST(test_uds_security_init__test_double_init);
    RUN_TEST(test_uds_security_init__test_nvm_load_error_default_fails_open);
    RUN_TEST(test_uds_security_init__test_nvm_load_error_fail_closed_locks_out);
    RUN_TEST(test_uds_security_init__test_nvm_first_boot_unaffected_by_fail_closed);
    RUN_TEST(test_uds_security_seed__test_null_ctx);
    RUN_TEST(test_uds_security_seed__test_null_seed_buf);
    RUN_TEST(test_uds_security_seed__test_seed_generated);
    RUN_TEST(test_uds_security_seed__test_already_unlocked_returns_zero_seed);
    RUN_TEST(test_uds_security_seed__test_lockout_blocks_seed_request);
    RUN_TEST(test_uds_security_seed__test_unsupported_level_is_subfunction_not_sup);
    RUN_TEST(test_uds_security_seed__test_other_seed_failure_is_conditions_not_correct);
    RUN_TEST(test_uds_security_seed__test_seed_nonzero_only_in_first_byte_is_accepted);
    RUN_TEST(test_uds_security_seed__test_key_level_is_not_a_seed_request);
    RUN_TEST(test_uds_security_send_key__test_null_ctx);
    RUN_TEST(test_uds_security_send_key__test_null_key);
    RUN_TEST(test_uds_security_send_key__test_key_without_seed);
    RUN_TEST(test_uds_security_send_key__test_correct_key_unlocks);
    RUN_TEST(test_uds_security_send_key__test_wrong_key_increments_counter);
    RUN_TEST(test_uds_security_send_key__test_wrong_length_key_is_invalid_key_counted_seed_consumed);
    RUN_TEST(test_uds_security_send_key__test_lockout_after_max_attempts);
    RUN_TEST(test_uds_security_is_unlocked__test_guards);
    RUN_TEST(test_uds_security_send_key__test_send_key_during_lockout_is_sequence_error);
    RUN_TEST(test_uds_security_send_key__test_wrong_level_key_consumed_as_failed_attempt);
    RUN_TEST(test_uds_security_send_key__test_wrong_level_triggers_lockout);
    RUN_TEST(test_uds_security_is_unlocked__test_initially_locked);
    RUN_TEST(test_uds_security_is_unlocked__test_unlocked_after_correct_key);
    RUN_TEST(test_uds_security_reset__test_reset_clears_level);
    RUN_TEST(test_uds_security_reset__test_reset_preserves_lockout);
    RUN_TEST(test_uds_security_tick__test_null_ctx);
    RUN_TEST(test_uds_security_tick__test_lockout_expires);
    RUN_TEST(test_uds_security_tick__test_no_underflow_when_not_locked);
    RUN_TEST(test_uds_security_state__test_init_default_and_configured_lockout);
    RUN_TEST(test_uds_security_state__test_nvm_load_ok_without_outputs_starts_clean);
    RUN_TEST(test_uds_security_state__test_already_unlocked_seed_clears_pending);
    RUN_TEST(test_uds_security_state__test_failed_seed_clears_pending);
    RUN_TEST(test_uds_security_state__test_zero_seed_refused_and_clears_pending);
    RUN_TEST(test_uds_security_state__test_zero_check_stops_at_seed_len);
    RUN_TEST(test_uds_security_state__test_lockout_by_wrong_keys_sets_timer_and_clears_counter);
    RUN_TEST(test_uds_security_state__test_lockout_by_wrong_level_keys_sets_timer_and_clears_counter);
    RUN_TEST(test_uds_security_state__test_unlock_consumes_pending_seed);
    RUN_TEST(test_uds_security_state__test_reset_clears_pending_seed);
    RUN_TEST(test_uds_security_state__test_tick_counts_down_and_releases_at_zero);
    RUN_TEST(test_uds_security_state__test_tick_does_not_underflow_at_zero);
#if EDS_AUTH_ENABLED
    RUN_TEST(test_uds_security_state__test_count_failed_attempt_lockout);
#endif
}
