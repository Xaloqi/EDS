# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# [EDS#52 A3] SID 0x29 Authentication in a Zephyr application. Does nothing
# unless CONFIG_EDS_AUTH=y, so a build without 0x29 is unchanged.
#
#   include(${EDS_ROOT}/cmake/eds_auth.cmake)
#   eds_auth_sources(${EDS_ROOT} [${CMAKE_CURRENT_SOURCE_DIR}/keys/root_cert.pem])
#
# Adds the service, the certificate parser and the crypto provider (PSA +
# p256-m, A1). With a PEM, also the root key header generated from it (A2's
# cmake/eds_auth_root_key.cmake): k_eds_auth_root_pubkey, and, for a
# CERTIFICATE PEM, k_eds_auth_root_subject, for an application that calls
# eds_auth_configure() itself. Without one the root comes from the
# generated uds_init.c (`authentication:` in diagnostics_config.yaml, A4).
function(eds_auth_sources EDS_ROOT)
    if(NOT CONFIG_EDS_AUTH)
        return()
    endif()
    target_sources(app PRIVATE
        ${EDS_ROOT}/core/uds_services/service_0x29.c
        ${EDS_ROOT}/core/eds_auth_cert.c
        ${EDS_ROOT}/core/eds_auth_crypto.c
        ${EDS_ROOT}/platform/uds_sha256.c
        ${EDS_ROOT}/platform/crypto/eds_auth_crypto_psa.c
        ${EDS_ROOT}/platform/zephyr/zephyr_auth_crypto.c
    )
    # mbedTLS itself includes eds_mbedtls_user_config.h (A1).
    zephyr_include_directories(${EDS_ROOT}/platform/crypto)
    if(ARGC GREATER 1)
        include(${EDS_ROOT}/cmake/eds_auth_root_key.cmake)
        eds_auth_root_key(${ARGV1})
    endif()
endfunction()
