# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# [EDS#52 A1] SID 0x29 crypto provider, Zephyr binding, on native_sim:
# NIST CAVP P-256 vectors through PSA with Zephyr's own mbedTLS configuration
# (CONFIG_EDS_AUTH_CRYPTO_PSA), and the mbedTLS arena checked after each verify.
cmake_minimum_required(VERSION 3.20.0)

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_zephyr_module.cmake)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(eds_zephyr_auth_crypto)

set(DIAG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

target_include_directories(app PRIVATE
    ${DIAG_ROOT}/core
    ${DIAG_ROOT}/transport
    ${DIAG_ROOT}/config
    ${DIAG_ROOT}/platform
    ${DIAG_ROOT}/platform/zephyr
    ${DIAG_ROOT}/examples/basic_ecu/generated
    ${DIAG_ROOT}/tests/auth_crypto_psa
)
target_sources(app PRIVATE
    src/main.c
    ${DIAG_ROOT}/core/eds_auth_crypto.c
    ${DIAG_ROOT}/core/eds_auth_cert.c
    ${DIAG_ROOT}/platform/uds_sha256.c
    ${DIAG_ROOT}/platform/crypto/eds_auth_crypto_psa.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_auth_crypto.c
)
# eds_mbedtls_user_config.h (via this test's own user config, which adds the
# allocator counters) must be visible to the mbedTLS library itself.
zephyr_include_directories(${DIAG_ROOT}/platform/crypto ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(app PRIVATE EDS_MSG_BUF_MAX_STACK_BYTES=8192)

# [EDS#52 A2] The root key as a product gets it: a header generated at build
# time from a PEM (here the test PKI's root).
include(${DIAG_ROOT}/cmake/eds_auth_root_key.cmake)
eds_auth_root_key(${DIAG_ROOT}/tests/auth_cert/pki/root_pub.pem)
