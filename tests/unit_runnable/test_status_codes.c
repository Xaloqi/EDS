// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_status_codes.c
 *
 * MODULE UNDER TEST: core/uds_types.h — uds_status_t.
 *
 * PURPOSE:
 *   Every uds_status_t value is distinct (EDS#711: two names shared 0x69).
 *   The check is made by the compiler: two enumerators with one value are a
 *   duplicate case in the switch below, and an enumerator missing from the
 *   switch is an error too (-Wswitch, -Wswitch-enum), so a new status code cannot be
 *   added without being checked. A build of this file is the test.
 *
 * FRAMEWORK: Zephyr Ztest (shim used for host builds — see tests/runner/)
 * BUILT BY : build_tests.sh, tests/CMakeLists.txt
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <stdbool.h>

#include "uds_types.h"

/* With -Wall GCC reports a missing enumerator as -Wswitch; name both. */
#pragma GCC diagnostic error "-Wswitch"
#pragma GCC diagnostic error "-Wswitch-enum"

/* Add every new enumerator of uds_status_t here. */
static bool is_listed_status(uds_status_t status)
{
    switch (status) {
    case UDS_STATUS_OK:
    case UDS_STATUS_ERR_GENERIC:
    case UDS_STATUS_ERR_NULL_PTR:
    case UDS_STATUS_ERR_INVALID_PARAM:
    case UDS_STATUS_ERR_BUFFER_OVERFLOW:
    case UDS_STATUS_ERR_NOT_INITIALIZED:
    case UDS_STATUS_ERR_ALREADY_INITIALIZED:
    case UDS_STATUS_ERR_TIMEOUT:
    case UDS_STATUS_ERR_BUSY:
    case UDS_STATUS_ERR_NOT_FOUND:
    case UDS_STATUS_ERR_SESSION_INVALID:
    case UDS_STATUS_ERR_SESSION_TRANSITION:
    case UDS_STATUS_ERR_SESSION_TIMEOUT:
    case UDS_STATUS_ERR_SEC_ACCESS_DENIED:
    case UDS_STATUS_ERR_SEC_INVALID_KEY:
    case UDS_STATUS_ERR_SEC_ATTEMPT_EXCEEDED:
    case UDS_STATUS_ERR_SEC_NOT_UNLOCKED:
    case UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE:
    case UDS_STATUS_ERR_TP_FRAME_INVALID:
    case UDS_STATUS_ERR_TP_OVERFLOW:
    case UDS_STATUS_ERR_TP_TIMEOUT_CR:
    case UDS_STATUS_ERR_TP_TIMEOUT_AS:
    case UDS_STATUS_ERR_TP_STMIN_VIOLATION:
    case UDS_STATUS_ERR_TP_TX_FAILED:
    case UDS_STATUS_ERR_TP_UNEXPECTED_PDU:
    case UDS_STATUS_ERR_TP_TIMEOUT_BS:
    case UDS_STATUS_ERR_TP_TIMEOUT_AR:
    case UDS_STATUS_ERR_CAN_TX_FAILED:
    case UDS_STATUS_ERR_CAN_RX_FAILED:
    case UDS_STATUS_ERR_CAN_BUS_OFF:
    case UDS_STATUS_ERR_CAN_NOT_READY:
    case UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED:
    case UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP:
    case UDS_STATUS_ERR_DID_NOT_FOUND:
    case UDS_STATUS_ERR_DID_READ_FAILED:
    case UDS_STATUS_ERR_DID_WRITE_FAILED:
    case UDS_STATUS_ERR_CONDITIONS_NOT_MET:
    case UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE:
    case UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED_IN_SESSION:
    case UDS_STATUS_ERR_COMM_CONTROL_REJECTED:
    case UDS_STATUS_ERR_DTC_SETTING_REJECTED:
    case UDS_STATUS_ERR_ROUTINE_NOT_FOUND:
    case UDS_STATUS_ERR_ROUTINE_FAILED:
    case UDS_STATUS_ERR_ROUTINE_NOT_SUPPORTED_IN_SESSION:
    case UDS_STATUS_ERR_TRANSFER_WRONG_SEQ:
    case UDS_STATUS_ERR_TRANSFER_ABORTED:
    case UDS_STATUS_ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED:
    case UDS_STATUS_ERR_PLATFORM:
    case UDS_STATUS_ERR_OS_RESOURCE:
    case UDS_STATUS_ERR_NVM_DATA_CORRUPT:
    case UDS_STATUS_ERR_IMAGE_POLICY_ABSENT:
    case UDS_STATUS_ERR_IMAGE_POLICY_REJECTED:
    case UDS_STATUS_ERR_TRANSFER_SUSPENDED:
    case UDS_STATUS_ERR_SEC_DELAY_ACTIVE:
    case UDS_STATUS_ERR_RESPONSE_TOO_LONG:
    case UDS_STATUS_ERR_REQUEST_SEQUENCE:
    case UDS_STATUS_ERR_NOT_SUPPORTED:
    case UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT:
    case UDS_STATUS_ERR_AUTH_SIGNATURE_INVALID:
    case UDS_STATUS_ERR_AUTH_CERT_INVALID:
    case UDS_STATUS_ERR_AUTH_CERT_SIGNATURE:
    case UDS_STATUS_ERR_AUTH_CERT_ISSUER:
    case UDS_STATUS_ERR_AUTH_CERT_FORMAT:
    case UDS_STATUS_ERR_AUTH_CERT_ROLE:
    case UDS_STATUS_ERR_AUTH_PROOF:
    case UDS_STATUS_ERR_AUTH_CHALLENGE:
    case UDS_STATUS_ERR_AUTH_CONFIG:
    case UDS_STATUS_MAX:
        return true;
    }
    return false;
}

ZTEST_SUITE(status_codes_suite, NULL, NULL, NULL, NULL, NULL);

ZTEST(status_codes_suite, test_every_status_value_is_distinct)
{
    /* Reaching this point means the switch compiled. */
    TEST_ASSERT_TRUE(is_listed_status(UDS_STATUS_OK));
    TEST_ASSERT_TRUE(is_listed_status(UDS_STATUS_MAX));
    TEST_ASSERT_FALSE(is_listed_status((uds_status_t)0x0F));
}

/* ============================================================================
 * Unity runner infrastructure
 * ========================================================================= */

void setUp(void)    { }
void tearDown(void) { }

void run_all_tests(void)
{
    RUN_TEST(status_codes_suite__test_every_status_value_is_distinct);
}
