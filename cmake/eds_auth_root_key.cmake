# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# [EDS#52 A2] SID 0x29 root public key, compiled into the image.
#
#   include(${EDS_ROOT}/cmake/eds_auth_root_key.cmake)
#   eds_auth_root_key(${CMAKE_CURRENT_SOURCE_DIR}/keys/root_pub.pem)
#
# Generates <build>/eds_auth/eds_auth_root_key.h (k_eds_auth_root_pubkey[65])
# from the PEM at build time, regenerates it when the PEM changes, and puts it
# on the app's include path. The build fails if the PEM is not a P-256 key.
function(eds_auth_root_key PEM)
    get_filename_component(_pem "${PEM}" ABSOLUTE)
    set(_dir "${CMAKE_BINARY_DIR}/eds_auth")
    set(_hdr "${_dir}/eds_auth_root_key.h")
    get_filename_component(_eds "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_custom_command(
        OUTPUT  "${_hdr}"
        COMMAND ${Python3_EXECUTABLE} "${_eds}/scripts/gen_auth_root_key.py"
                --pem "${_pem}" --out "${_hdr}"
        DEPENDS "${_pem}" "${_eds}/scripts/gen_auth_root_key.py"
        COMMENT "SID 0x29 root key header from ${PEM}"
        VERBATIM)
    add_custom_target(eds_auth_root_key_hdr DEPENDS "${_hdr}")
    add_dependencies(app eds_auth_root_key_hdr)
    target_include_directories(app PRIVATE "${_dir}")
endfunction()
