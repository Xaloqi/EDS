# =============================================================================
# Xaloqi EDS
# FILE: tests/CMakeLists.txt
#
# PURPOSE: Host-native CMake build for every unit test module in
#          tests/unit_runnable/. The FULL diagnostics stack (mirroring
#          build_tests.sh's STACK_SRCS) is linked into every test executable
#          alongside the Unity framework. CTest then runs each executable and
#          reports pass/fail based on exit code.
#
#          Architecture:
#            tests/CMakeLists.txt (this file)
#              -> tests/runner/test_main.c         (Unity main + lifecycle)
#              -> tests/runner/ztest_shim.h        (ZTEST-to-Unity macro map)
#              -> project/unity/unity.c            (Unity assertion engine)
#              -> tests/unit_runnable/test_<module>.c  (canonical test cases)
#              -> <production sources>             (the entire diagnostics stack)
#              -> examples/basic_ecu/generated/ did_handlers.c etc. (generated stubs)
#
#          This design allows every module to be tested on a CI runner
#          without a Zephyr SDK or hardware target, using only GCC/Clang
#          and CMake.
#
#          [#151] BUILD ONCE, LINK N TIMES
#          The stack used to be listed in every single add_diag_test() call,
#          so CMake compiled all ~44 stack sources once per test target
#          (~1,900 translation units). It is now compiled once into an
#          OBJECT library whose objects are linked into every test
#          executable; only each module's own driver .c is compiled
#          per-target. This mirrors build_tests.sh's libeds_testable.a.
#
#          Why an OBJECT library and not a STATIC one: every object must end
#          up in every test binary, exactly as when the sources were listed
#          per-target. A plain static-archive link would extract only the
#          members needed to resolve an already-undefined symbol and would
#          silently drop the rest (measured on this codebase: 279 symbols,
#          including g_uds_service_table and the whole DID handler set, with
#          the affected module still reporting PASS). build_tests.sh gets
#          that guarantee from GNU ld's --whole-archive; the portable CMake
#          equivalent, on the 3.16 baseline this file targets, is an OBJECT
#          library. Same semantics, expressed in each build system's idiom —
#          what O-26 requires the two paths to keep in lockstep is the source
#          list and the compile definitions, and those remain mirrored 1:1.
#
#          Two modules need the SHARED sources compiled in a different
#          configuration and therefore get their own OBJECT library variant;
#          see eds_stack_objects() and build_tests.sh's extra_flags_for_test().
#
#          [EDS#88 FIX] This file previously (a) pointed generated sources at
#          <repo-root>/generated/, which does not exist — the real location
#          is examples/basic_ecu/generated/, matching build_tests.sh; (b) did
#          not define the compile flags build_tests.sh's CFLAGS array passes
#          (UNIT_TEST, NVM_STORE_HOST_MOCK, ISOTP_ENABLE_CAN_FD,
#          ISOTP_TX_PADDING, EDS_MSG_BUF_MAX_STACK_BYTES), so every target
#          failed core/uds_types.h's _Static_assert; and (c) gave each
#          add_diag_test() call its own hand-maintained, drifted SOURCES list
#          instead of linking the whole stack the way build_tests.sh does,
#          so targets failed to link with undefined-reference errors. Fixed
#          by introducing DIAG_STACK_SRCS below, which mirrors
#          build_tests.sh's STACK_SRCS array file-for-file.
#
# USAGE:
#   # Build and run all tests:
#   cmake -S tests -B build
#   cmake --build build -j4
#   ctest --test-dir build --output-on-failure
#
#   # Run a single test module:
#   ./build/test_uds_session
#
#   # Run with verbose output:
#   ctest --test-dir build -V
#
# CI INTEGRATION:
#   ctest returns 0 on all pass, non-zero on any failure.
#   Use --output-on-failure to see test output only when something fails.
#   Use --parallel <N> to run test executables concurrently.
#
# SAFETY CONTEXT : Test infrastructure — not safety-assessed.
# CODING STANDARD: MISRA C:2012 alignment intended (advisory for test code).
# VERSION        : 1.9.0 (shared stack OBJECT library — see #151; module list
#                  stays at parity with build_tests.sh's TESTS array, see EDS#88)
# SPDX-License-Identifier: Apache-2.0
# =============================================================================

cmake_minimum_required(VERSION 3.16)

project(diag_unit_tests
    VERSION     1.9.0
    LANGUAGES   C
    DESCRIPTION "Host-native Unity unit tests — Xaloqi EDS"
)

# ---------------------------------------------------------------------------
# C standard
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD          11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS        OFF)

# ---------------------------------------------------------------------------
# Build type default
# ---------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# CTest integration
# ---------------------------------------------------------------------------
enable_testing()

# ---------------------------------------------------------------------------
# Path configuration
#
# All paths are relative to this file's directory (tests/).
# DIAG_ROOT is the repository root (parent of tests/).
# ---------------------------------------------------------------------------
set(DIAG_ROOT          "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DIAG_CORE          "${DIAG_ROOT}/core")
set(DIAG_SERVICES      "${DIAG_ROOT}/core/uds_services")
set(DIAG_TRANSPORT     "${DIAG_ROOT}/transport")
set(DIAG_TRANSPORT_DOIP "${DIAG_ROOT}/transport/doip")
set(DIAG_CONFIG        "${DIAG_ROOT}/config")
set(DIAG_PLATFORM      "${DIAG_ROOT}/platform")
set(DIAG_PLATFORM_ZEPHYR "${DIAG_ROOT}/platform/zephyr")
# [EDS#88] Generated sources live under the example that owns them, not at
# <repo-root>/generated/ (which does not exist — see .gitignore comment "Root
# generated/ removed — each example owns its own generated/ subfolder").
# This matches build_tests.sh's STACK_SRCS / INCLUDES exactly.
set(DIAG_GENERATED     "${DIAG_ROOT}/examples/basic_ecu/generated")
set(DIAG_UNITY         "${DIAG_ROOT}/project/unity")
# [M2] Canonical test directory is unit_runnable/.
# tests/legacy_unit/ has been removed — unit_runnable/ is the single source of truth.
# build_tests.sh and this CMakeLists.txt both reference unit_runnable/.
set(TEST_UNIT_DIR      "${CMAKE_CURRENT_SOURCE_DIR}/unit_runnable")
set(TEST_RUNNER_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/runner")
set(TEST_MOCKS_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/mocks")

# ---------------------------------------------------------------------------
# Global compile definitions [EDS#88 — Level 2 fix]
#
# Mirrors build_tests.sh's CFLAGS array exactly. Applied to every target in
# this directory (the unity library and all add_diag_test() executables),
# the same way build_tests.sh applies its CFLAGS to every gcc invocation.
#
#   UNIT_TEST=1                  activates test-only resets/hooks
#   EDS_TEST_HOOKS=1             compiles the 12 test-only accessors (EDS#599)
#   NVM_STORE_HOST_MOCK=1        substitutes a malloc-backed NVM store for
#                                 the Zephyr flash driver
#   ISOTP_ENABLE_CAN_FD=1        enables CAN FD ISO-TP paths (test_isotp_canfd)
#   ISOTP_TX_PADDING=1           enables TX padding code path
#   EDS_MSG_BUF_MAX_STACK_BYTES=8192
#                                 suppresses the uds_msg_buf_t stack-size
#                                 _Static_assert in core/uds_types.h on host
#                                 builds (host has an 8 MB process stack; the
#                                 assert exists to guard embedded targets,
#                                 which default to 256 bytes)
#
# ZTEST_HOST_SHIM=1 is defined below via DIAG_TEST_COMPILE_OPTIONS (it was
# already correct and applies only to test executables, not the unity lib).
# ---------------------------------------------------------------------------
add_compile_definitions(
    UNIT_TEST=1
    EDS_TEST_HOOKS=1             # [EDS#599] the test-only accessors
    NVM_STORE_HOST_MOCK=1
    ISOTP_ENABLE_CAN_FD=1
    ISOTP_TX_PADDING=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
)

# ---------------------------------------------------------------------------
# Unity static library
#
# Built once and linked into every test executable.
# Compiled without Zephyr headers — pure ISO C11.
# ---------------------------------------------------------------------------
add_library(unity STATIC
    "${DIAG_UNITY}/unity.c"
)
target_include_directories(unity PUBLIC
    "${DIAG_UNITY}"
)
target_compile_options(unity PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-pedantic
)

# ---------------------------------------------------------------------------
# Common include directories for production code
#
# Mirrors build_tests.sh's INCLUDES array (adds transport/doip and
# tests/mocks, which the previous version of this file omitted).
# ---------------------------------------------------------------------------
set(DIAG_INCLUDE_DIRS
    "${DIAG_CORE}"
    "${DIAG_SERVICES}"
    "${DIAG_TRANSPORT}"
    "${DIAG_TRANSPORT_DOIP}"
    "${DIAG_CONFIG}"
    "${DIAG_PLATFORM}"
    "${DIAG_PLATFORM_ZEPHYR}"
    "${DIAG_GENERATED}"
    "${DIAG_UNITY}"
    "${TEST_RUNNER_DIR}"
    "${TEST_MOCKS_DIR}"
)

# ---------------------------------------------------------------------------
# Common compile options for test executables
# ---------------------------------------------------------------------------
set(DIAG_TEST_COMPILE_OPTIONS
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-pedantic
    # Inject ztest_shim.h as the first include, replacing <zephyr/ztest.h>
    # with the Unity-compatible macro definitions.
    -include "${TEST_RUNNER_DIR}/ztest_shim.h"
    # Stub out Zephyr ztest include guard so the real header is never opened.
    "-DZTEST_HOST_SHIM=1"
)

# ---------------------------------------------------------------------------
# [#151] eds_stack_objects(OUT_VAR [<defines>...])
#
# Returns (in OUT_VAR) the name of the OBJECT library holding the whole
# diagnostics stack compiled with the given extra compile definitions,
# creating it on first use. One library per distinct definition set:
#
#   no defines                            -> eds_stack_default
#   CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0   -> eds_stack_config_diag_placeholder_keys_only_0
#   UDS_ACL_ALLOW_UNLISTED_SERVICES=1     -> eds_stack_uds_acl_allow_unlisted_services_1
#
# The library name is DERIVED FROM THE DEFINES, exactly as build_tests.sh
# derives its archive variant id from extra_flags_for_test()'s output. That
# is the point: a module that needs a third compile-time configuration of the
# shared sources automatically gets a third library, instead of silently
# linking the default one and "proving" a configuration it never compiled.
#
# test_main.c is part of the stack here (it is identical for every module and
# carries the weak setUp/tearDown defaults each test_*.c overrides), matching
# build_tests.sh's STACK_SRCS. unity.c is NOT: it is provided by the 'unity'
# static library below, which is compiled once and shared by every target.
# ---------------------------------------------------------------------------
function(eds_stack_objects OUT_VAR)
    set(_defs ${ARGN})

    if(NOT _defs)
        set(_objlib "eds_stack_default")
    else()
        string(REPLACE ";" "_" _slug "${_defs}")
        string(REGEX REPLACE "[^A-Za-z0-9]+" "_" _slug "${_slug}")
        string(REGEX REPLACE "^_+|_+$" "" _slug "${_slug}")
        string(TOLOWER "${_slug}" _slug)
        set(_objlib "eds_stack_${_slug}")
    endif()

    if(NOT TARGET ${_objlib})
        add_library(${_objlib} OBJECT
            "${TEST_RUNNER_DIR}/test_main.c"
            ${DIAG_STACK_SRCS}
        )
        target_include_directories(${_objlib} PRIVATE ${DIAG_INCLUDE_DIRS})
        target_compile_options(${_objlib} PRIVATE ${DIAG_TEST_COMPILE_OPTIONS})
        if(_defs)
            target_compile_definitions(${_objlib} PRIVATE ${_defs})
        endif()
    endif()

    set(${OUT_VAR} ${_objlib} PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# Helper function: add_diag_test(name SOURCES sources... [DEFINES ...])
#
# Creates a test executable named 'name' that:
#   - Compiles the listed source files (just the module's own driver .c)
#   - Links in every object of the shared stack OBJECT library built with
#     this target's DEFINES  [#151]
#   - Links against Unity
#   - Includes all DIAG_INCLUDE_DIRS
#   - Applies DIAG_TEST_COMPILE_OPTIONS
#   - Registers with CTest via add_test()
#
# NOTE: neither test_main.c nor unity.c may be listed in a call's SOURCES.
# test_main.c comes from the stack OBJECT library and unity.c from the
# 'unity' link library; listing either again would duplicate its symbols.
# ---------------------------------------------------------------------------
function(add_diag_test TEST_NAME)
    cmake_parse_arguments(ARG "" "" "SOURCES;DEFINES" ${ARGN})

    eds_stack_objects(_stack_objlib ${ARG_DEFINES})

    add_executable(${TEST_NAME}
        ${ARG_SOURCES}
        $<TARGET_OBJECTS:${_stack_objlib}>
    )

    target_include_directories(${TEST_NAME} PRIVATE
        ${DIAG_INCLUDE_DIRS}
    )

    target_compile_options(${TEST_NAME} PRIVATE
        ${DIAG_TEST_COMPILE_OPTIONS}
    )

    if(ARG_DEFINES)
        target_compile_definitions(${TEST_NAME} PRIVATE ${ARG_DEFINES})
    endif()

    target_link_libraries(${TEST_NAME} PRIVATE unity)

    # Register with CTest. Exit code 0 = all pass, non-zero = failures.
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})

    # Propagate test failure to CTest if the binary aborts.
    set_tests_properties(${TEST_NAME} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS"
        FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
        TIMEOUT 30
    )
endfunction()

# ===========================================================================
# DIAG_STACK_SRCS [EDS#88 — Level 3 fix]
#
# The FULL diagnostics stack, linked into EVERY test executable — exactly
# mirroring build_tests.sh's STACK_SRCS array (same files, same order,
# 1:1). Every test module exercises integration between modules, not just
# the module under test in isolation. This is what makes the individual
# per-target hand-maintained SOURCES lists (previously the pattern in this
# file) unnecessary and prone to drift: one dependency graph, one list.
#
# [#151] This list is now compiled ONCE per configuration, into the OBJECT
# library that eds_stack_objects() creates, rather than once per test target.
#
# Two files from STACK_SRCS's bash array are deliberately NOT repeated here:
#   - project/unity/unity.c   — provided via the 'unity' static library
#                                (target_link_libraries), not as a direct
#                                source; listing it again would double-link
#                                its symbols.
#   - tests/runner/test_main.c — added inside eds_stack_objects() above, so
#                                 it is compiled once with the stack rather
#                                 than once per test target.
# ===========================================================================
set(DIAG_STACK_SRCS
    # UDS core
    "${DIAG_CORE}/uds_server.c"
    "${DIAG_CORE}/uds_session.c"
    "${DIAG_CORE}/uds_session_stats.c"
    "${DIAG_CORE}/uds_security.c"
    "${DIAG_CORE}/uds_aes_cmac.c"          # [P1-SEC] AES-128-CMAC primitive
    "${DIAG_CORE}/uds_security_algo.c"
    "${DIAG_CORE}/uds_security_nvm.c"
    "${DIAG_CORE}/uds_safety.c"
    "${DIAG_CORE}/uds_access_table.c"
    "${DIAG_CORE}/uds_comm_control.c"
    # Service handlers
    "${DIAG_SERVICES}/service_registration.c"
    "${DIAG_SERVICES}/service_0x10.c"
    "${DIAG_SERVICES}/service_0x11.c"
    "${DIAG_SERVICES}/service_0x14.c"
    "${DIAG_SERVICES}/service_0x19.c"
    "${DIAG_CORE}/uds_core_dids.c"       # [EDS#651] DIDs the stack serves itself
    "${DIAG_SERVICES}/service_0x22.c"
    "${DIAG_SERVICES}/service_0x27.c"
    "${DIAG_SERVICES}/service_0x28.c"
    "${DIAG_SERVICES}/service_0x2A.c"   # [0x2A] ReadDataByPeriodicIdentifier
    "${DIAG_CORE}/uds_periodic.c"       # [0x2A] periodic scheduler
    "${DIAG_CORE}/uds_io_control.c"     # [EDS#654] I/O control state + hand-back
    "${DIAG_CORE}/uds_exec.c"           # [EDS#197] diagnostic executor (RTOS-free)
    "${DIAG_SERVICES}/service_0x2E.c"
    "${DIAG_SERVICES}/service_0x2F.c"   # InputOutputControlByIdentifier
    "${DIAG_SERVICES}/service_0x31.c"
    "${DIAG_SERVICES}/service_0x3E.c"
    "${DIAG_SERVICES}/service_0x85.c"
    # DFU services — service_registration.c references all three handlers
    # in g_uds_service_table[]; omitting any of these causes every test
    # binary to fail at link with undefined reference errors.
    "${DIAG_SERVICES}/service_0x23.c"   # ReadMemoryByAddress
    "${DIAG_SERVICES}/service_0x34.c"   # RequestDownload
    "${DIAG_SERVICES}/service_0x35.c"   # RequestUpload
    "${DIAG_SERVICES}/service_0x36.c"   # TransferData
    "${DIAG_SERVICES}/service_0x37.c"   # RequestTransferExit
    "${DIAG_SERVICES}/service_0x3D.c"   # WriteMemoryByAddress
    "${DIAG_CORE}/uds_transfer_ctx.c"   # DFU transfer state machine
    "${DIAG_PLATFORM}/uds_flash_ops.c"  # Flash ops singleton
    "${DIAG_PLATFORM}/uds_image_policy.c"  # [#232] Image verification policy singleton
    "${DIAG_PLATFORM}/uds_sha256.c"        # [#232 Phase 2] Streaming SHA-256
    "${DIAG_CORE}/eds_auth_crypto.c"       # [EDS#52 A1] SID 0x29 crypto provider dispatch
    "${DIAG_CORE}/eds_auth_cert.c"         # [EDS#52 A2] SID 0x29 certificate parser
    "${DIAG_SERVICES}/service_0x29.c"     # [EDS#52 A3] SID 0x29 (empty unless EDS_AUTH_ENABLED)
    "${DIAG_CORE}/uds_roe.c"               # [EDS#828] SID 0x86 event logic (empty unless EDS_ROE_ENABLED)
    "${DIAG_SERVICES}/service_0x86.c"     # [EDS#828] SID 0x86 (empty unless EDS_ROE_ENABLED)
    "${DIAG_PLATFORM}/uds_mcuboot_image.c" # [#232 Phase 2] MCUboot hdr/TLV parser
    "${DIAG_PLATFORM}/uds_mcuboot_image_policy.c" # [EDS#319] MCUboot image policy (Zephyr + FreeRTOS)
    # Transport
    "${DIAG_TRANSPORT}/isotp.c"
    "${DIAG_TRANSPORT}/can_transport.c"
    # DoIP transport (core logic only, no platform/network deps)
    "${DIAG_TRANSPORT_DOIP}/doip_server.c"
    # Config databases
    "${DIAG_CONFIG}/did_database.c"
    "${DIAG_CONFIG}/dtc_database.c"
    "${DIAG_CONFIG}/dtc_mirror.c"
    "${DIAG_CONFIG}/dtc_data_store.c"   # [EDS#388] snapshot / extended data
    "${DIAG_CONFIG}/routine_database.c"
    # Generated sources (pre-committed under examples/basic_ecu/generated/;
    # run tools/codegen.py to regenerate — see build_tests.sh header)
    "${DIAG_GENERATED}/did_handlers.c"
    "${DIAG_GENERATED}/did_safety_wrappers.c"
    "${DIAG_GENERATED}/routine_handlers.c"
    # Platform: host mock replaces Zephyr flash driver
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store_mock.c"
    # Host mocks for Zephyr kernel APIs
    "${TEST_MOCKS_DIR}/zephyr_port_mock.c"
)

# ===========================================================================
# Test targets — one per module under test, matching build_tests.sh's
# TESTS array 1:1 (see EDS#88). The count is deliberately not written down
# here: ci.yml's "Verify test count" step and scripts/verify_doc_counts.py
# are what keep it honest, and a number in a comment has drifted twice.
# ===========================================================================

add_diag_test(test_uds_session
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_session.c"
)

add_diag_test(test_uds_security
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_security.c"
)

add_diag_test(test_uds_safety
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_safety.c"
)

# [EDS#795] uds_safety before init and before the DID database (own process).
add_diag_test(test_uds_safety_preinit
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_safety_preinit.c"
)

add_diag_test(test_uds_server
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_server.c"
)

add_diag_test(test_did_database
    SOURCES
        "${TEST_UNIT_DIR}/test_did_database.c"
)

add_diag_test(test_dtc_database
    SOURCES
        "${TEST_UNIT_DIR}/test_dtc_database.c"
)

add_diag_test(test_dtc_mirror
    SOURCES
        "${TEST_UNIT_DIR}/test_dtc_mirror.c"
)

# [EDS#388] The store compiles out without pools (every other target); these
# targets build it with pools, as build_tests.sh's extra_flags_for_test().
set(EDS_DTC_STORE_TEST_DEFINES
    EDS_DTC_SNAPSHOT_POOL_BYTES=600
    EDS_DTC_EXTDATA_POOL_BYTES=64
)
# [EDS#734] ...with the stored-data pool (0x19 0x05) too, as build_tests.sh.
set(EDS_DTC_STORED_TEST_DEFINES
    ${EDS_DTC_STORE_TEST_DEFINES}
    EDS_DTC_STORED_DATA_POOL_BYTES=1400
)

add_diag_test(test_dtc_data_store
    SOURCES
        "${TEST_UNIT_DIR}/test_dtc_data_store.c"
    DEFINES
        ${EDS_DTC_STORED_TEST_DEFINES}
)

# [EDS#734] The #388 pools without the stored-data pool: 0x05 stays NRC 0x12
# and a layout's stored-data fields are not read.
add_diag_test(test_dtc_stored_data_off
    SOURCES
        "${TEST_UNIT_DIR}/test_dtc_stored_data_off.c"
    DEFINES
        ${EDS_DTC_STORE_TEST_DEFINES}
)

# [EDS#827] Operation cycles and aging compile out by default; this target
# builds them in, with the #388 pools (the aging_counter extended-data
# record), as build_tests.sh's extra_flags_for_test().
add_diag_test(test_dtc_operation_cycle
    SOURCES
        "${TEST_UNIT_DIR}/test_dtc_operation_cycle.c"
    DEFINES
        EDS_DTC_OPERATION_CYCLE=1
        ${EDS_DTC_STORE_TEST_DEFINES}
)

add_diag_test(test_routine_database
    SOURCES
        "${TEST_UNIT_DIR}/test_routine_database.c"
)

add_diag_test(test_did_handlers
    SOURCES
        "${TEST_UNIT_DIR}/test_did_handlers.c"
)

add_diag_test(test_did_safety_wrappers
    SOURCES
        "${TEST_UNIT_DIR}/test_did_safety_wrappers.c"
)

add_diag_test(test_can_transport
    SOURCES
        "${TEST_UNIT_DIR}/test_can_transport.c"
)

add_diag_test(test_isotp
    SOURCES
        "${TEST_UNIT_DIR}/test_isotp.c"
)

add_diag_test(test_isotp_concurrent
    SOURCES
        "${TEST_UNIT_DIR}/test_isotp_concurrent.c"
)

# [EDS#361] Independent ISO 15765-2 conformance vectors — see the file's
# own header for full provenance (pylessard/python-can-isotp, MIT).
add_diag_test(test_isotp_conformance_vectors
    SOURCES
        "${TEST_UNIT_DIR}/test_isotp_conformance_vectors.c"
)

add_diag_test(test_service_0x10
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x10.c"
)

add_diag_test(test_service_0x11
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x11.c"
)

add_diag_test(test_service_0x14
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x14.c"
)

add_diag_test(test_service_0x19
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x19.c"
    DEFINES
        ${EDS_DTC_STORED_TEST_DEFINES}
)

add_diag_test(test_service_0x22
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x22.c"
)

add_diag_test(test_service_0x27
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x27.c"
)

add_diag_test(test_service_0x28
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x28.c"
)

add_diag_test(test_service_0x2E
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x2E.c"
)

add_diag_test(test_uds_periodic
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_periodic.c"
)

add_diag_test(test_service_0x2A
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x2A.c"
)

add_diag_test(test_service_0x2F
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x2F.c"
)

add_diag_test(test_service_0x31
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x31.c"
)

add_diag_test(test_service_0x23_0x3D
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x23_0x3D.c"
)

add_diag_test(test_service_0x34
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x34.c"
)

add_diag_test(test_service_0x34_chunked_erase
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x34_chunked_erase.c"
)

add_diag_test(test_uds_server_pending
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_server_pending.c"
)

add_diag_test(test_uds_exec
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_exec.c"
)

# [EDS#662] The executor built without its periodic message buffer.
add_diag_test(test_uds_exec_no_periodic
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_exec_no_periodic.c"
    DEFINES
        EDS_EXEC_PERIODIC_TX=0
)

# [EDS#828] SID 0x86 ResponseOnEvent (EDS_ROE_ENABLED=1): the event logic,
# the request table, the executor's events with and without periodic TX.
# The default build without it: test_service_0x29_absent (7F 86 11).
add_diag_test(test_uds_roe
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_roe.c"
    DEFINES
        EDS_ROE_ENABLED=1
        EDS_DTC_OPERATION_CYCLE=1
        ${EDS_DTC_STORE_TEST_DEFINES}
)
add_diag_test(test_service_0x86
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x86.c"
    DEFINES
        EDS_ROE_ENABLED=1
        EDS_ROE_CLIENT_MASK=0x01U
        ${EDS_DTC_STORE_TEST_DEFINES}
)
add_diag_test(test_uds_exec_roe
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_exec_roe.c"
    DEFINES
        EDS_ROE_ENABLED=1
)
add_diag_test(test_uds_exec_roe_no_periodic
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_exec_roe_no_periodic.c"
    DEFINES
        EDS_ROE_ENABLED=1
        EDS_EXEC_PERIODIC_TX=0
)

add_diag_test(test_service_0x35
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x35.c"
)

add_diag_test(test_service_0x36
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x36.c"
)

add_diag_test(test_service_0x36_block_verify
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x36_block_verify.c"
)

add_diag_test(test_service_0x37
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x37.c"
)

add_diag_test(test_service_0x3E
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x3E.c"
)

add_diag_test(test_service_0x85
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x85.c"
)

# [EDS#374] Independent ISO 14229-1 UDS SID framing conformance vectors
# ported from pylessard/python-udsoncan (MIT) — see the file's own header
# for full provenance.
add_diag_test(test_uds_sid_conformance_vectors
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_sid_conformance_vectors.c"
)

add_diag_test(test_phase2_suppress_bit
    SOURCES
        "${TEST_UNIT_DIR}/test_phase2_suppress_bit.c"
)

add_diag_test(test_phase2_session_matrix
    SOURCES
        "${TEST_UNIT_DIR}/test_phase2_session_matrix.c"
)

add_diag_test(test_phase2_isotp_stmin
    SOURCES
        "${TEST_UNIT_DIR}/test_phase2_isotp_stmin.c"
)

add_diag_test(test_phase3_nvm_security
    SOURCES
        "${TEST_UNIT_DIR}/test_phase3_nvm_security.c"
)

add_diag_test(test_phase3_nvm_dtc
    SOURCES
        "${TEST_UNIT_DIR}/test_phase3_nvm_dtc.c"
)

add_diag_test(test_phase3_nvm_integration
    SOURCES
        "${TEST_UNIT_DIR}/test_phase3_nvm_integration.c"
)

# ---------------------------------------------------------------------------
# test_phase5_security_algo  [P1-SEC — AES-128-CMAC + TRNG]
#     Module under test: core/uds_security_algo.c + core/uds_aes_cmac.c
#     Covers: known-answer tests, OEM override, key injection, replay
#     protection. uds_safety.c is required (already part of DIAG_STACK_SRCS):
#     uds_security_algo.c calls uds_safety_record_platform_violation() on
#     TRNG fault, and the dev-mode TRNG regression tests assert on the
#     safety context.
# ---------------------------------------------------------------------------
add_diag_test(test_phase5_security_algo
    SOURCES
        "${TEST_UNIT_DIR}/test_phase5_security_algo.c"
)

add_diag_test(test_phase5_access_table
    SOURCES
        "${TEST_UNIT_DIR}/test_phase5_access_table.c"
)

add_diag_test(test_phase5_server_access
    SOURCES
        "${TEST_UNIT_DIR}/test_phase5_server_access.c"
)

add_diag_test(test_phase5_replay_protection
    SOURCES
        "${TEST_UNIT_DIR}/test_phase5_replay_protection.c"
)

add_diag_test(test_doip_server
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_server.c"
)

# [EDS#361] Independent ISO 13400-2 (DoIP) conformance vectors — see the
# file's own header for full provenance (jacobschaer/python-doipclient, MIT).
add_diag_test(test_doip_conformance_vectors
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_conformance_vectors.c"
)

# [EDS#400, EDS#399] Connection lifecycle of eds_doip_server_run() itself.
add_diag_test(test_doip_lifecycle
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_lifecycle.c"
)
add_diag_test(test_doip_roe
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_roe.c"
    DEFINES
        EDS_ROE_ENABLED=1
)

# [EDS#777] The one DoIP protocol version is a build option; this build uses 0x04.
add_diag_test(test_doip_protocol_version
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_protocol_version.c"
    DEFINES
        EDS_DOIP_PROTOCOL_VERSION=4
)

# [EDS#392] Vehicle discovery over UDP.
add_diag_test(test_doip_discovery
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_discovery.c"
)

# [EDS#418] FreeRTOS tick-to-ms conversion behind eds_platform_uptime_ms().
add_diag_test(test_freertos_ticks
    SOURCES
        "${TEST_UNIT_DIR}/test_freertos_ticks.c"
)

# [EDS#890] The FreeRTOS binding's waiter handle. freertos_exec.c is compiled
# into the module against a fake kernel.
add_diag_test(test_freertos_exec_waiter
    SOURCES
        "${TEST_UNIT_DIR}/test_freertos_exec_waiter.c"
)
target_include_directories(test_freertos_exec_waiter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes/freertos_kernel"
    "${DIAG_PLATFORM}/freertos"
)

# [EDS#56] platform/eds_key_source.h: key installation, refusals, wipe.
add_diag_test(test_key_source
    SOURCES
        "${TEST_UNIT_DIR}/test_key_source.c"
)

# [EDS#57] platform/eds_device_uid.h: the mapping behind eds_platform_get_device_uid().
add_diag_test(test_device_uid
    SOURCES
        "${TEST_UNIT_DIR}/test_device_uid.c"
)

# [EDS#711] core/uds_types.h: every uds_status_t value is distinct (checked
# by the compiler).
add_diag_test(test_status_codes
    SOURCES
        "${TEST_UNIT_DIR}/test_status_codes.c"
)

# [EDS#411, EDS#412] core/eds_elapsed.h: carry, saturation, wrap.
add_diag_test(test_eds_elapsed
    SOURCES
        "${TEST_UNIT_DIR}/test_eds_elapsed.c"
)

# ---------------------------------------------------------------------------
# test_trng_fail_closed  [SEC-TRNG-FAILCLOSED-01]
#      Module under test: core/uds_security_algo.c in its PRODUCTION
#      configuration, plus core/uds_security.c end-to-end.
#      Compiled with CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0 so the entropy gate
#      selects fail-closed; that cannot be reached from the default host
#      build used by every other module here. Mirrors build_tests.sh's
#      extra_flags_for_test().
# ---------------------------------------------------------------------------
add_diag_test(test_trng_fail_closed
    SOURCES
        "${TEST_UNIT_DIR}/test_trng_fail_closed.c"
    DEFINES
        CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0
)

# ---------------------------------------------------------------------------
# test_doip_lock_required  [EDS#358]
#      Module under test: transport/doip/doip_server.c in its PRODUCTION
#      configuration -- eds_doip_server_run() must refuse to run unless
#      eds_doip_set_lock_callbacks() was called with both callbacks
#      non-NULL. Compiled with CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0 so
#      EDS_BUILD_IS_PRODUCTION selects that behaviour; that cannot be
#      reached from the default host build test_doip_server.c uses. Mirrors
#      build_tests.sh's extra_flags_for_test().
# ---------------------------------------------------------------------------
add_diag_test(test_doip_lock_required
    SOURCES
        "${TEST_UNIT_DIR}/test_doip_lock_required.c"
    DEFINES
        CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0
)

# ---------------------------------------------------------------------------
# test_uds_acl_permissive_opt_in  [#113]
#      Module under test: core/uds_access_table.c / core/uds_server.c in
#      the UDS_ACL_ALLOW_UNLISTED_SERVICES=1 (permissive opt-in) build
#      configuration, which cannot be reached from the default host build
#      used by every other test module here. Mirrors test_trng_fail_closed's
#      per-target DEFINES pattern.
# ---------------------------------------------------------------------------
add_diag_test(test_uds_acl_permissive_opt_in
    SOURCES
        "${TEST_UNIT_DIR}/test_uds_acl_permissive_opt_in.c"
    DEFINES
        UDS_ACL_ALLOW_UNLISTED_SERVICES=1
)

# ---------------------------------------------------------------------------
# test_image_policy  [#232 Phase 1] [#279]
#      Module under test: platform/uds_image_policy.c plus the policy call
#      sites in core/uds_services/service_0x34.c, service_0x36.c and
#      service_0x37.c.  Default (development) build configuration: covers
#      registration validation, the begin/update/finalise/commit/abort
#      wiring, the verdict->NRC mapping, the #279 crc_check_requested
#      binding and parameter-record ownership.
# ---------------------------------------------------------------------------
add_diag_test(test_image_policy
    SOURCES
        "${TEST_UNIT_DIR}/test_image_policy.c"
)

# ---------------------------------------------------------------------------
# test_image_policy_fail_closed  [#232 Phase 1]
#      Module under test: the PRODUCTION-configuration fail-closed DFU gates
#      in core/uds_services/service_0x34.c and service_0x37.c.  Compiled
#      with CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0 so EDS_BUILD_IS_PRODUCTION
#      is 1 and those two refusals are compiled in; they cannot be reached
#      from the default host build used by every other module here.  Mirrors
#      test_trng_fail_closed's per-target DEFINES pattern.
# ---------------------------------------------------------------------------
add_diag_test(test_image_policy_fail_closed
    SOURCES
        "${TEST_UNIT_DIR}/test_image_policy_fail_closed.c"
    DEFINES
        CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0
)

# ---------------------------------------------------------------------------
# test_sha256  [#232 Phase 2]
#      Module under test: platform/uds_sha256.c — the streaming SHA-256
#      (FIPS 180-4) primitive the Phase 2 reference image policy will use to
#      digest a firmware image incrementally across 0x36 TransferData
#      blocks.  Hardware-independent and unwired: nothing in core/,
#      transport/ or config/ calls it yet, so this module is proven here on
#      the host against the published NIST vectors and against chunk-split
#      equivalence, well before the hardware-dependent half of Phase 2
#      binds it into service_0x36.c.  Default build configuration.
# ---------------------------------------------------------------------------
add_diag_test(test_sha256
    SOURCES
        "${TEST_UNIT_DIR}/test_sha256.c"
)

# ---------------------------------------------------------------------------
# test_auth_crypto / test_auth_crypto_dev_lfsr  [EDS#52 A1]
#      Module under test: core/eds_auth_crypto.c, the SID 0x29 crypto
#      provider dispatch. The second build turns on the development option
#      that lets a challenge come from the 0x27 LFSR.
# ---------------------------------------------------------------------------
add_diag_test(test_auth_crypto
    SOURCES
        "${TEST_UNIT_DIR}/test_auth_crypto.c"
)
add_diag_test(test_auth_crypto_dev_lfsr
    SOURCES
        "${TEST_UNIT_DIR}/test_auth_crypto_dev_lfsr.c"
    DEFINES
        EDS_AUTH_DEV_LFSR_CHALLENGE=1
)
# test_auth_cert  [EDS#52 A2] core/eds_auth_cert.c, the 0x29 certificate parser.
add_diag_test(test_auth_cert
    SOURCES
        "${TEST_UNIT_DIR}/test_auth_cert.c"
)
# test_service_0x29 / test_service_0x29_absent  [EDS#52 A3] SID 0x29 with
# EDS_AUTH_ENABLED=1, and the default build without it.
add_diag_test(test_service_0x29
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x29.c"
    DEFINES
        EDS_AUTH_ENABLED=1
)
add_diag_test(test_service_0x29_absent
    SOURCES
        "${TEST_UNIT_DIR}/test_service_0x29_absent.c"
)

# ---------------------------------------------------------------------------
# test_mcuboot_image  [#232 Phase 2]
#      Module under test: platform/uds_mcuboot_image.c — the defensive
#      parser for the MCUboot image header and TLV trailer, which is where
#      the Phase 2 reference policy finds the image's own SHA-256 digest and
#      its signature.  Hardware-independent and unwired, for the same reason
#      as test_sha256 above.  The fixtures are hand-built little-endian byte
#      buffers, so the suite is weighted towards malformed input: truncated
#      TLV areas, lying length fields and wrong magics must fail closed and
#      must stay distinguishable from a clean end of area.  Default build
#      configuration.
# ---------------------------------------------------------------------------
add_diag_test(test_mcuboot_image
    SOURCES
        "${TEST_UNIT_DIR}/test_mcuboot_image.c"
)

# test_freertos_mcuboot_policy  [EDS#319] the FreeRTOS download path with the
#      MCUboot image policy. Includes platform/freertos/freertos_flash_ops.c
#      itself (RAM stub); see the file's header.
add_diag_test(test_freertos_mcuboot_policy
    SOURCES
        "${TEST_UNIT_DIR}/test_freertos_mcuboot_policy.c"
)

# ---------------------------------------------------------------------------
# test_platform_opaque_alignment  [#302]
#      diag_mutex_t/diag_timer_t/diag_wdt_t opaque-storage alignment —
#      host-testable via plain C11 _Alignof even though the actual fault
#      (Usage Fault, unaligned LDRD/STRD in sys_dlist_init()) only ever
#      manifested on real Cortex-M7 hardware. See that test file's own
#      header comment for the full story.
# ---------------------------------------------------------------------------
add_diag_test(test_platform_opaque_alignment
    SOURCES
        "${TEST_UNIT_DIR}/test_platform_opaque_alignment.c"
)

# ---------------------------------------------------------------------------
# test_nvm_store_append  [#304]
#
# DELIBERATELY NOT an add_diag_test() call: that macro links the ONE fixed
# DIAG_STACK_SRCS object library into every test, which already includes
# platform/zephyr/nvm_store_mock.c. platform/zephyr/nvm_store_append.c (the
# module this test exercises) defines the exact same public symbols
# (nvm_store_init/write/read/delete/erase_all/is_ready) — linking both into
# one binary is a duplicate-symbol error, not a wiring gap to close. This
# module needs only the small subset of the stack it actually depends on
# (itself + core/uds_transfer_ctx.c for the shared CRC-32 helper), built as
# its own standalone target instead.
#
# build_tests.sh IS present in its TESTS array, via the analogous
# direct_link_srcs_for_test() special case — see that function's comment for
# the same reasoning applied there.
#
# See test_nvm_store_append.c's own header comment for what this backend is
# and the real hardware-caught regression (schema check always wiping
# NVM_KEY_SEC_STATE on every boot) TC-005 specifically proves against.
# ---------------------------------------------------------------------------
add_executable(test_nvm_store_append
    "${TEST_RUNNER_DIR}/test_main.c"
    "${TEST_UNIT_DIR}/test_nvm_store_append.c"
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store_append.c"
    "${DIAG_CORE}/uds_transfer_ctx.c"
)

target_include_directories(test_nvm_store_append PRIVATE
    ${DIAG_INCLUDE_DIRS}
)

target_compile_options(test_nvm_store_append PRIVATE
    ${DIAG_TEST_COMPILE_OPTIONS}
)

target_compile_definitions(test_nvm_store_append PRIVATE
    UNIT_TEST=1
    NVM_STORE_HOST_MOCK=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
)

target_link_libraries(test_nvm_store_append PRIVATE unity)

add_test(NAME test_nvm_store_append COMMAND test_nvm_store_append)

set_tests_properties(test_nvm_store_append PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS"
    FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
    TIMEOUT 30
)

# ---------------------------------------------------------------------------
# test_dtc_data_store_power  [EDS#388]
#
# The store's persistence over the append NVM backend, with its host mock's
# power-cut injection (EDS#709). Standalone for the reason given at
# test_nvm_store_append: nvm_store_append.c and nvm_store_mock.c define the
# same symbols.
# ---------------------------------------------------------------------------
add_executable(test_dtc_data_store_power
    "${TEST_RUNNER_DIR}/test_main.c"
    "${TEST_UNIT_DIR}/test_dtc_data_store_power.c"
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store_append.c"
    "${DIAG_CORE}/uds_transfer_ctx.c"
    "${DIAG_CORE}/uds_comm_control.c"
    "${DIAG_CONFIG}/did_database.c"
    "${DIAG_CONFIG}/dtc_database.c"
    "${DIAG_CONFIG}/dtc_mirror.c"
    "${DIAG_CONFIG}/dtc_data_store.c"
)

target_include_directories(test_dtc_data_store_power PRIVATE
    ${DIAG_INCLUDE_DIRS}
)

target_compile_options(test_dtc_data_store_power PRIVATE
    ${DIAG_TEST_COMPILE_OPTIONS}
)

target_compile_definitions(test_dtc_data_store_power PRIVATE
    UNIT_TEST=1
    NVM_STORE_HOST_MOCK=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
    ${EDS_DTC_STORE_TEST_DEFINES}
)

target_link_libraries(test_dtc_data_store_power PRIVATE unity)

add_test(NAME test_dtc_data_store_power COMMAND test_dtc_data_store_power)

set_tests_properties(test_dtc_data_store_power PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS"
    FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
    TIMEOUT 30
)

# ---------------------------------------------------------------------------
# test_fault_record  [EDS#870]
#
# The fault record's core module over an area in host RAM. Standalone, because
# a default build does not have the module and its port functions exist only in
# the test and in the Zephyr part.
# ---------------------------------------------------------------------------
add_executable(test_fault_record
    "${TEST_RUNNER_DIR}/test_main.c"
    "${TEST_UNIT_DIR}/test_fault_record.c"
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store_mock.c"
    "${DIAG_CORE}/eds_fault_record.c"
    "${DIAG_CORE}/uds_transfer_ctx.c"
    "${DIAG_CORE}/uds_comm_control.c"
    "${DIAG_CONFIG}/did_database.c"
    "${DIAG_CONFIG}/dtc_database.c"
    "${DIAG_CONFIG}/dtc_mirror.c"
    "${DIAG_CONFIG}/dtc_data_store.c"
)

target_include_directories(test_fault_record PRIVATE
    ${DIAG_INCLUDE_DIRS}
)

target_compile_options(test_fault_record PRIVATE
    ${DIAG_TEST_COMPILE_OPTIONS}
)

target_compile_definitions(test_fault_record PRIVATE
    UNIT_TEST=1
    NVM_STORE_HOST_MOCK=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
    ${EDS_DTC_STORE_TEST_DEFINES}
)

target_link_libraries(test_fault_record PRIVATE unity)

add_test(NAME test_fault_record COMMAND test_fault_record)

set_tests_properties(test_fault_record PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS"
    FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
    TIMEOUT 30
)

# ---------------------------------------------------------------------------
# test_nvm_store_zephyr_ops  [#304 Stage 1]
#
# Same reasoning as test_nvm_store_append above, and for the same reason:
# platform/zephyr/nvm_store.c (the module under test here) defines the exact
# same public symbols (nvm_store_init/write/read/...) as
# platform/zephyr/nvm_store_mock.c, which STACK_SRCS already includes —
# linking both is a duplicate-symbol error. Built and linked directly
# against only its own dependencies, bypassing the shared archive.
#
# Exercises the eds_nvm_ops_t dispatch path added to honour "Ignored on
# Zephyr" no longer (platform_api.h) — see test_nvm_store_zephyr_ops.c's own
# header comment for full coverage and the pre-fix build failure this test
# was confirmed to produce (undefined references to
# zephyr_nvm_store_register_ops()/nvm_store_*, naming the real defect: that
# registration entry point did not exist at all before this fix).
# ---------------------------------------------------------------------------
add_executable(test_nvm_store_zephyr_ops
    "${TEST_RUNNER_DIR}/test_main.c"
    "${TEST_UNIT_DIR}/test_nvm_store_zephyr_ops.c"
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store.c"
)

target_include_directories(test_nvm_store_zephyr_ops PRIVATE
    ${DIAG_INCLUDE_DIRS}
)

target_compile_options(test_nvm_store_zephyr_ops PRIVATE
    ${DIAG_TEST_COMPILE_OPTIONS}
)

target_compile_definitions(test_nvm_store_zephyr_ops PRIVATE
    UNIT_TEST=1
    NVM_STORE_HOST_MOCK=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
)

target_link_libraries(test_nvm_store_zephyr_ops PRIVATE unity)

add_test(NAME test_nvm_store_zephyr_ops COMMAND test_nvm_store_zephyr_ops)

set_tests_properties(test_nvm_store_zephyr_ops PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS"
    FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
    TIMEOUT 30
)

# ---------------------------------------------------------------------------
# test_nvm_store_nvs: the built-in NVS path of platform/zephyr/nvm_store.c,
# compiled without NVM_STORE_HOST_MOCK against the fake headers in fakes/nvs.
# ---------------------------------------------------------------------------
add_executable(test_nvm_store_nvs
    "${TEST_RUNNER_DIR}/test_main.c"
    "${TEST_UNIT_DIR}/test_nvm_store_nvs.c"
    "${DIAG_PLATFORM_ZEPHYR}/nvm_store.c"
)

target_include_directories(test_nvm_store_nvs PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes/nvs"
    ${DIAG_INCLUDE_DIRS}
)

target_compile_options(test_nvm_store_nvs PRIVATE
    ${DIAG_TEST_COMPILE_OPTIONS}
    -UNVM_STORE_HOST_MOCK
)

target_compile_definitions(test_nvm_store_nvs PRIVATE
    UNIT_TEST=1
    EDS_TEST_HOOKS=1
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
)

target_link_libraries(test_nvm_store_nvs PRIVATE unity)

add_test(NAME test_nvm_store_nvs COMMAND test_nvm_store_nvs)

set_tests_properties(test_nvm_store_nvs PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS"
    FAIL_REGULAR_EXPRESSION "FAIL;ERROR;Segmentation fault"
    TIMEOUT 30
)

# ===========================================================================
# Summary target: print all registered tests
# ===========================================================================
add_custom_target(list_tests
    COMMAND ${CMAKE_CTEST_COMMAND} -N
    COMMENT "[DIAG TEST] Registered test modules:"
)

# End of tests/CMakeLists.txt
