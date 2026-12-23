// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_uds_safety_preinit.c
 *
 * MODULE UNDER TEST: core/uds_safety.c (the boot order around uds_safety_init())
 *
 * PURPOSE [EDS#795]:
 *   test_uds_safety initialises the module in every case, so the guards that
 *   answer a call made before uds_safety_init(), or before the DID database
 *   exists, never ran there. They need a fresh process: this module is its
 *   own binary and walks the boot order once, in one case, so the order of
 *   the steps is the order of the code.
 *
 *   - before uds_safety_init(): get_ctx() is NULL; reset_counters(),
 *     verify_did_database() and self_test() return NOT_INITIALIZED
 *   - after uds_safety_init(), before did_database_init(): verify passes the
 *     database's NOT_INITIALIZED through
 *   - after did_database_init() with no DID registered: verify is OK (an
 *     empty table is a valid state, not a fault), and so is the self-test
 *
 *   core/uds_safety.c has a hard 95 % line threshold in the CI coverage gate
 *   (build_tests.sh --coverage, tests/coverage_thresholds.tsv).
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <stddef.h>

#include "uds_safety.h"
#include "did_database.h"
#include "uds_types.h"

ZTEST_SUITE(test_safety_preinit, NULL, NULL, NULL, NULL, NULL);

/**
 * TC-SAFE-PRE-001: the boot order, step by step. [REQ-SAFE-001, REQ-SAFE-005]
 */
ZTEST(test_safety_preinit, test_boot_order_guards)
{
    uint16_t count = 0xFFFFU;

    /* 1. Nothing initialised. */
    zassert_is_null(uds_safety_get_ctx(), "no context before init");
    zassert_equal(uds_safety_reset_counters(), UDS_STATUS_ERR_NOT_INITIALIZED, "reset");
    zassert_equal(uds_safety_verify_did_database(), UDS_STATUS_ERR_NOT_INITIALIZED, "verify");
    zassert_equal(uds_safety_self_test(), UDS_STATUS_ERR_NOT_INITIALIZED, "self-test");

    /* 2. Safety module up, DID database not yet. */
    zassert_equal(uds_safety_init(), UDS_STATUS_OK, "init");
    zassert_not_null(uds_safety_get_ctx(), "context after init");
    zassert_equal(did_database_get_count(&count), UDS_STATUS_ERR_NOT_INITIALIZED,
                  "precondition: no DID database yet");
    zassert_equal(uds_safety_verify_did_database(), UDS_STATUS_ERR_NOT_INITIALIZED,
                  "the database's error is passed through");

    /* 3. Empty DID database. */
    zassert_equal(did_database_init(), UDS_STATUS_OK, "did_database_init");
    zassert_equal(did_database_get_count(&count), UDS_STATUS_OK, "");
    zassert_equal(count, 0U, "precondition: no DID registered");
    zassert_equal(uds_safety_verify_did_database(), UDS_STATUS_OK, "an empty table is valid");
    zassert_equal(uds_safety_self_test(), UDS_STATUS_OK, "self-test");
    zassert_equal(uds_safety_get_ctx()->null_check_violations, 0U,
                  "the self-test leaves the counters as they were");
}

/* =========================================================================
 * AUTO-GENERATED: run_all_tests — wires ZTEST functions into Unity runner
 * ========================================================================= */

void run_all_tests(void)
{
    RUN_TEST(test_safety_preinit__test_boot_order_guards);
}
