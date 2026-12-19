// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_doip_protocol_version.c
 *
 * MODULE UNDER TEST: transport/doip/doip_server.h, doip_server.c
 *   (doip_encode_header(), doip_parse_header(), EDS_DOIP_PROTOCOL_VERSION)
 *
 * PURPOSE [EDS#777]:
 *   A DoIP server supports exactly one protocol version and uses it in every
 *   response (ISO 13400-2 Table 16, DoIP-195). The version is a build option;
 *   this module is compiled with -DEDS_DOIP_PROTOCOL_VERSION=4 (the 2025
 *   edition) so the non-default path is exercised on the host. The default
 *   build (0x02) is covered by test_doip_server and the byte-exact vectors in
 *   test_doip_conformance_vectors.
 *
 *   - test_version_constants:         DOIP_VERSION is 0x04, its inverse 0xFB
 *   - test_encode_uses_configured:    every header the server builds carries it
 *   - test_parse_accepts_configured:  the configured version parses
 *   - test_parse_refuses_the_others:  0x02 and 0x03 (valid inverse bytes), 0x00,
 *                                     0x01, 0x05 and 0xFF are refused: a server
 *                                     does not accept a second version
 *   - test_parse_refuses_bad_inverse: right version, wrong inverse byte
 *
 *   Refusal on the wire (generic header NACK 0x00, socket closed on TCP, NACK
 *   on UDP, Figure 16) is pinned at the default version by
 *   test_doip_lifecycle (bad header, default version on TCP) and
 *   test_doip_discovery; the code path does not depend on the version value.
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <stdint.h>

#define EDS_MSG_BUF_MAX_STACK_BYTES 8192
#include "doip_server.h"

#if EDS_DOIP_PROTOCOL_VERSION != 4
#error "this module is built with -DEDS_DOIP_PROTOCOL_VERSION=4"
#endif

static void make_header(uint8_t *buf, uint8_t version, uint8_t inverse)
{
    (void)doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, 0U);
    buf[0] = version;
    buf[1] = inverse;
}

ZTEST(doip_protocol_version_suite, test_version_constants)
{
    zassert_equal(DOIP_VERSION, 0x04U, "version");
    zassert_equal(DOIP_VERSION_INV, 0xFBU, "inverse");
}

ZTEST(doip_protocol_version_suite, test_encode_uses_configured)
{
    uint8_t buf[DOIP_HEADER_LEN];
    (void)doip_encode_header(buf, DOIP_PT_ALIVE_CHECK_REQ, 0U);
    zassert_equal(buf[0], 0x04U, "version byte");
    zassert_equal(buf[1], 0xFBU, "inverse byte");
}

ZTEST(doip_protocol_version_suite, test_parse_accepts_configured)
{
    uint8_t buf[DOIP_HEADER_LEN];
    uint16_t pt = 0U;
    uint32_t len = 1U;
    (void)doip_encode_header(buf, DOIP_PT_DIAGNOSTIC_MSG, 42U);
    zassert_equal(doip_parse_header(buf, &pt, &len), UDS_STATUS_OK, "configured version refused");
    zassert_equal(pt, (uint16_t)DOIP_PT_DIAGNOSTIC_MSG, "type");
    zassert_equal(len, 42U, "length");
}

ZTEST(doip_protocol_version_suite, test_parse_refuses_the_others)
{
    static const uint8_t others[] = { 0x00U, 0x01U, 0x02U, 0x03U, 0x05U, 0xFFU };
    uint8_t buf[DOIP_HEADER_LEN];
    uint16_t pt = 0U;
    uint32_t len = 0U;
    for (size_t i = 0U; i < sizeof(others); i++) {
        make_header(buf, others[i], (uint8_t)(others[i] ^ 0xFFU));
        zassert_equal(doip_parse_header(buf, &pt, &len), UDS_STATUS_ERR_TP_FRAME_INVALID,
                      "version 0x%02x with a matching inverse byte was accepted", others[i]);
    }
}

ZTEST(doip_protocol_version_suite, test_parse_refuses_bad_inverse)
{
    uint8_t buf[DOIP_HEADER_LEN];
    uint16_t pt = 0U;
    uint32_t len = 0U;
    make_header(buf, 0x04U, 0xFDU);   /* the 0x02 inverse */
    zassert_equal(doip_parse_header(buf, &pt, &len), UDS_STATUS_ERR_TP_FRAME_INVALID, "inverse");
}

void setUp(void)    { }
void tearDown(void) { }

void run_all_tests(void)
{
    RUN_TEST(doip_protocol_version_suite__test_version_constants);
    RUN_TEST(doip_protocol_version_suite__test_encode_uses_configured);
    RUN_TEST(doip_protocol_version_suite__test_parse_accepts_configured);
    RUN_TEST(doip_protocol_version_suite__test_parse_refuses_the_others);
    RUN_TEST(doip_protocol_version_suite__test_parse_refuses_bad_inverse);
}
