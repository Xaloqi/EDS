# =============================================================================
# Xaloqi EDS
# examples/basic_ecu_doip/CMakeLists.txt
#
# PURPOSE: Stand-alone Zephyr build for the DoIP example ECU (v1.6.0).
#
# Mirrors examples/basic_ecu/CMakeLists.txt exactly, with three additions:
#   1. Networking include path (-I transport/doip, -I platform/zephyr)
#   2. DoIP transport sources (zephyr_lwip.c, platform_doip.c, doip_server.c)
#   3. CAN sources OMITTED (DoIP-only transport: no isotp.c, no zephyr_can.c)
#
# BUILDING:
#   west build -b native_sim examples/basic_ecu_doip
#
# CI target (native_sim loopback, no hardware required):
#   west build -b native_sim examples/basic_ecu_doip -- \
#       -DEXTRA_CONF_FILE=boards/native_sim/native_sim_doip.conf
#
# SAFETY CONTEXT : Example application — not safety-assessed.
# SPDX-License-Identifier: Apache-2.0
# =============================================================================

cmake_minimum_required(VERSION 3.20.0)

# [#414] EDS Kconfig comes from this tree, not whichever EDS module the
# workspace has. Must precede find_package(Zephyr).
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_zephyr_module.cmake)

# [EDS#423] Bench-only firmware-download build: RequestDownload writes to
# real flash (bank 2) through platform/zephyr/zephyr_flash_ops.c. Off by
# default; NUCLEO-H753ZI only. Nothing boots from the written image (that is
# EDS#425). Must precede find_package(Zephyr) to add the conf and overlay.
option(DIAG_DOIP_FLASH_BENCH "Bench only: DoIP firmware download into real flash (NUCLEO-H753ZI)" OFF)
if(DIAG_DOIP_FLASH_BENCH)
    if(NOT BOARD MATCHES "^nucleo_h753zi")
        message(FATAL_ERROR "[DIAG] DIAG_DOIP_FLASH_BENCH is defined for nucleo_h753zi only (got '${BOARD}').")
    endif()
    list(APPEND EXTRA_CONF_FILE
        "${CMAKE_CURRENT_SOURCE_DIR}/boards/nucleo_h753zi/nucleo_h753zi_flash_bench.conf")
    list(APPEND EXTRA_DTC_OVERLAY_FILE
        "${CMAKE_CURRENT_SOURCE_DIR}/boards/nucleo_h753zi/nucleo_h753zi_flash_bench.overlay")
endif()

# [EDS#197] Test only, native_sim: tests/zephyr_doip_selftest runs one
# scenario (SESSION_END or WDT_STALL) against this example over loopback and
# exits with its verdict. Adds a counter watchdog so the stall test can see
# the watchdog trip. Never a firmware image. Pass
# tests/zephyr_doip_selftest/selftest.conf last in EXTRA_CONF_FILE, after
# native_sim_doip.conf (whose CONFIG_WATCHDOG=n it overrides).
set(DIAG_DOIP_SELFTEST "" CACHE STRING "Test only (native_sim): SESSION_END or WDT_STALL")
if(DIAG_DOIP_SELFTEST)
    if(NOT BOARD MATCHES "^native_sim")
        message(FATAL_ERROR "[DIAG] DIAG_DOIP_SELFTEST is for native_sim only (got '${BOARD}').")
    endif()
    list(APPEND EXTRA_DTC_OVERLAY_FILE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/zephyr_doip_selftest/selftest_wdt.overlay")
endif()

# [EDS#796] WCET measurement build: -DDIAG_WCET_MEASURE=1 (docs/PERFORMANCE.md).
# Must precede find_package(Zephyr) to add its conf.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_wcet.cmake)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(basic_ecu_doip
    VERSION     1.6.0
    LANGUAGES   C
    DESCRIPTION "BasicECU DoIP example — Xaloqi EDS v1.6.0"
)

set(CMAKE_C_STANDARD          11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS        OFF)

# [#515] -Wundef (MISRA 20.9) below applies to EDS code only: Zephyr, module and
# HAL headers are system includes for this target. See the cmake file.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_third_party_headers.cmake)
eds_third_party_headers_are_system(app)

target_compile_options(app PRIVATE
    -Wall -Wextra -Wshadow -Wdouble-promotion -Wundef
    -Wno-unused-parameter -Wno-sign-conversion
    -fstack-usage
)

# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------
set(DIAG_ROOT         "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(DIAG_CONFIG_YAML  "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_config.yaml")
set(DIAG_CODEGEN_SCRIPT "${DIAG_ROOT}/tools/codegen.py")
set(DIAG_GENERATED_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/generated")
set(CODEGEN_SENTINEL    "${DIAG_GENERATED_DIR}/safety_config.h")

option(DIAG_SKIP_CODEGEN "Skip auto-running codegen.py" OFF)

# [EDS#796] -DDIAG_CONFIG_DIR=<dir>: another diagnostics_config.yaml and its
# generated/ (examples/max_table/).
include(${DIAG_ROOT}/cmake/eds_config_override.cmake)

if(NOT DIAG_SKIP_CODEGEN)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(NOT Python3_FOUND)
        message(FATAL_ERROR "[DIAG] Python3 not found — cannot run codegen.")
    endif()
    file(GLOB DIAG_TEMPLATES "${DIAG_ROOT}/tools/templates/*.j2")
    add_custom_command(
        OUTPUT   "${CODEGEN_SENTINEL}"
        COMMAND  "${Python3_EXECUTABLE}"
                 "${DIAG_CODEGEN_SCRIPT}"
                 --config "${DIAG_CONFIG_YAML}"
                 --out    "${DIAG_GENERATED_DIR}"
                 --safety-wrappers --asil-level B --no-manifest
        DEPENDS  "${DIAG_CONFIG_YAML}" "${DIAG_CODEGEN_SCRIPT}" ${DIAG_TEMPLATES}
        COMMENT  "[DIAG] Generating DoIP ECU sources from diagnostics_config.yaml..."
        VERBATIM
    )
    add_custom_target(run_codegen DEPENDS "${CODEGEN_SENTINEL}")
endif()

# ---------------------------------------------------------------------------
# Include directories
# ---------------------------------------------------------------------------
target_include_directories(app PRIVATE
    ${DIAG_ROOT}/core
    ${DIAG_ROOT}/core/uds_services
    ${DIAG_ROOT}/transport
    ${DIAG_ROOT}/transport/doip          # doip_server.h, zephyr_lwip.h
    ${DIAG_ROOT}/config
    ${DIAG_ROOT}/platform
    ${DIAG_ROOT}/platform/zephyr         # platform_doip.h, zephyr_port.h, etc.
    ${DIAG_GENERATED_DIR}
)

# ---------------------------------------------------------------------------
# Source files
# ---------------------------------------------------------------------------
# UDS service source list — set EDS_SERVICE_SRCS.
include(${DIAG_ROOT}/cmake/eds_service_sources.cmake)

# [EDS#830] Measurement builds only: -DDIAG_WCET_HEAD_PAD (cmake/eds_wcet.cmake).
eds_wcet_head_pad()

target_sources(app PRIVATE

    # ── Application entry point ──────────────────────────────────────────
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c

    # ── UDS core ─────────────────────────────────────────────────────────
    ${DIAG_ROOT}/core/uds_server.c
    ${DIAG_ROOT}/core/uds_session.c
    ${DIAG_ROOT}/core/uds_security.c
    ${DIAG_ROOT}/core/uds_safety.c
    ${DIAG_ROOT}/core/uds_security_algo.c
    ${DIAG_ROOT}/core/uds_access_table.c
    ${DIAG_ROOT}/core/uds_comm_control.c
    ${DIAG_ROOT}/core/uds_session_stats.c
    ${DIAG_ROOT}/core/uds_security_nvm.c
    ${DIAG_ROOT}/core/uds_aes_cmac.c

    # UDS service handlers (all 16 SIDs + dispatch table).
    ${EDS_SERVICE_SRCS}
    ${DIAG_ROOT}/core/uds_transfer_ctx.c
    ${DIAG_ROOT}/platform/uds_flash_ops.c
    ${DIAG_ROOT}/platform/uds_image_policy.c  # [#232] Image verification policy singleton

    # ── DoIP transport (Zephyr binding) ───────────────────────────────────
    ${DIAG_ROOT}/transport/doip/doip_server.c
    ${DIAG_ROOT}/transport/doip/zephyr_lwip.c
    ${DIAG_ROOT}/platform/zephyr/platform_doip.c

    # ── NOTE: No isotp.c / can_transport.c / zephyr_can.c ────────────────
    # This is a DoIP-only build (transport: doip in diagnostics_config.yaml).
    # For transport: both, add those sources alongside the DoIP sources.

    # ── Configuration databases ───────────────────────────────────────────
    ${DIAG_ROOT}/config/did_database.c
    ${DIAG_ROOT}/config/dtc_database.c
    ${DIAG_ROOT}/config/routine_database.c
    ${DIAG_ROOT}/config/dtc_mirror.c

    # ── Zephyr platform abstraction ───────────────────────────────────────
    # Minimal set for DoIP-only: no zephyr_can.c, no zephyr_timer.c
    # (CAN-path dependencies).
    ${DIAG_ROOT}/platform/zephyr/zephyr_platform_api.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_exec.c   # [EDS#197] the diagnostic executor
    ${DIAG_ROOT}/platform/zephyr/zephyr_wdt.c    # [EDS#399] no-op on native_sim (CONFIG_WATCHDOG=n)

    # ── Generated sources ─────────────────────────────────────────────────
    ${DIAG_GENERATED_DIR}/did_handlers.c
    ${DIAG_GENERATED_DIR}/uds_init.c
    ${DIAG_GENERATED_DIR}/did_safety_wrappers.c
    ${DIAG_GENERATED_DIR}/routine_handlers.c
)

# NVM store (EDS#408): the RAM mock on native_sim; on hardware the board's
# diag_nvs partition, append backend on NUCLEO-H743ZI/H753ZI and FRDM-MCXN947
# (cmake/eds_nvm_backend.cmake). Needs the board's diag_nvs partition: pass
# boards/<board>/<board>.overlay as DTC_OVERLAY_FILE (see README).
#
# [#31] DIAG_USE_MOCK_NVM: explicit opt-in escape hatch for a real board that
# has no diag_nvs partition, e.g. a one-off WCET measurement bring-up where
# persistent NVM is irrelevant to what's being measured. Links the RAM mock on
# any board; the DTC mirror then does not survive a reset. Defaults OFF.
option(DIAG_USE_MOCK_NVM "Link the RAM-backed NVM mock instead of the board's flash partition, even on real hardware" OFF)

# [EDS#52 A3] SID 0x29 Authentication: only with -DEXTRA_CONF_FILE=auth.conf
# (CONFIG_EDS_AUTH=y). Root and roles: `authentication:` in
# diagnostics_config.yaml, configured by the generated uds_init.c.
include(${DIAG_ROOT}/cmake/eds_auth.cmake)
eds_auth_sources(${DIAG_ROOT})
if(CONFIG_EDS_AUTH)
    target_sources(app PRIVATE ${DIAG_ROOT}/examples/common/auth/example_auth.c)
    target_include_directories(app PRIVATE ${DIAG_ROOT}/examples/common/auth)
endif()

include(${DIAG_ROOT}/cmake/eds_nvm_backend.cmake)
if(DIAG_USE_MOCK_NVM)
    eds_select_nvm_backend(app ${DIAG_ROOT} MOCK)
else()
    eds_select_nvm_backend(app ${DIAG_ROOT})
endif()

# [EDS#423] Bench flash-download build: see DIAG_DOIP_FLASH_BENCH above.
if(DIAG_DOIP_FLASH_BENCH)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/zephyr_flash_ops.c)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/uds_mcuboot_image.c)  # [#436]
    target_compile_definitions(app PRIVATE DIAG_DOIP_FLASH_BENCH=1)
endif()

# [EDS#796] The WCET measurement build's source and define (cmake/eds_wcet.cmake).
eds_wcet_sources(${DIAG_ROOT})

if(NOT DIAG_SKIP_CODEGEN AND TARGET run_codegen)
    add_dependencies(app run_codegen)
endif()

target_compile_definitions(app PRIVATE
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
    EDS_DOIP_ONLY_BUILD=1
)

# [EDS#282] Bench only: a RoutineControl (RID 0xF0F0) that answers NRC 0x78
# and busy-waits in bounded steps, to measure the response-pending path.
option(DIAG_BENCH_SLOW_ROUTINE "Bench only: slow 0x31 routine for the response-pending path" OFF)
if(DIAG_BENCH_SLOW_ROUTINE)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/bench_slow_routine.c)
    target_compile_definitions(app PRIVATE DIAG_BENCH_SLOW_ROUTINE=1)
endif()

# [EDS#197] Test only: see DIAG_DOIP_SELFTEST above. EDS_RACE_POINTS turns
# the race-point hook on (core/eds_race_point.h); UNIT_TEST stays host-only.
if(DIAG_DOIP_SELFTEST)
    if(NOT CONFIG_WDT_COUNTER)
        message(FATAL_ERROR "[DIAG] DIAG_DOIP_SELFTEST: no counter watchdog. Put "
                "tests/zephyr_doip_selftest/selftest.conf last in EXTRA_CONF_FILE.")
    endif()
    set(_selftest ${DIAG_ROOT}/tests/zephyr_doip_selftest/doip_selftest.c)
    target_sources(app PRIVATE ${_selftest})
    target_compile_definitions(app PRIVATE DIAG_DOIP_SELFTEST_${DIAG_DOIP_SELFTEST}=1
        EDS_RACE_POINTS=1)
endif()
