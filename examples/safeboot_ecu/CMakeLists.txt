# examples/safeboot_ecu/CMakeLists.txt
# =============================================================================
# Xaloqi EDS — SafeBootECU example
# MCUboot DFU over UDS (0x34/0x36/0x37) — safeboot.enabled: true in YAML.
#
# The only difference from basic_ecu CMakeLists.txt:
#   1. Uses examples/safeboot_ecu/generated/ (own generated dir)
#   2. Adds platform/zephyr/zephyr_flash_ops.c to sources
#      (zephyr_flash_ops_init() is called from generated/uds_init.c)
# =============================================================================

cmake_minimum_required(VERSION 3.20.0)

# [#414] EDS Kconfig comes from this tree, not whichever EDS module the
# workspace has. Must precede find_package(Zephyr).
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_zephyr_module.cmake)

# [EDS#796] WCET measurement build: -DDIAG_WCET_MEASURE=1 (docs/PERFORMANCE.md).
# Must precede find_package(Zephyr) to add its conf.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_wcet.cmake)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(safeboot_ecu
    VERSION     1.0.0
    LANGUAGES   C
    DESCRIPTION "SafeBootECU — MCUboot DFU over UDS, Xaloqi EDS"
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

set(DIAG_ROOT           "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(DIAG_CONFIG_YAML    "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_config.yaml")
set(DIAG_CODEGEN_SCRIPT "${DIAG_ROOT}/tools/codegen.py")
set(DIAG_GENERATED_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/generated")
set(CODEGEN_SENTINEL    "${DIAG_GENERATED_DIR}/generated_config.h")

# Under sysbuild (MCUboot + this app in one build), a -D setting reaches this
# image only through zephyr_get(): -DDIAG_SKIP_CODEGEN=ON or
# -Dsafeboot_ecu_DIAG_SKIP_CODEGEN=ON. A plain build reads the cache as before.
zephyr_get(DIAG_SKIP_CODEGEN SYSBUILD GLOBAL)
option(DIAG_SKIP_CODEGEN "Skip codegen (use existing generated/ files)" OFF)

# [EDS#796] -DDIAG_CONFIG_DIR=<dir>: another diagnostics_config.yaml and its
# generated/ (examples/max_table/).
include(${DIAG_ROOT}/cmake/eds_config_override.cmake)

# ---------------------------------------------------------------------------
# Code generation
# ---------------------------------------------------------------------------

if(NOT DIAG_SKIP_CODEGEN)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(NOT Python3_FOUND)
        message(FATAL_ERROR "Python3 not found. Use -DDIAG_SKIP_CODEGEN=ON")
    endif()
    file(GLOB DIAG_TEMPLATES "${DIAG_ROOT}/tools/templates/*.j2")
    add_custom_command(
        OUTPUT   "${CODEGEN_SENTINEL}"
        COMMAND  "${Python3_EXECUTABLE}" "${DIAG_CODEGEN_SCRIPT}"
                 --config "${DIAG_CONFIG_YAML}"
                 --out    "${DIAG_GENERATED_DIR}"
                 --safety-wrappers --asil-level B --no-manifest
        DEPENDS  "${DIAG_CONFIG_YAML}" "${DIAG_CODEGEN_SCRIPT}" ${DIAG_TEMPLATES}
        COMMENT  "[safeboot_ecu] Generating sources (safeboot.enabled: true)..."
        VERBATIM
    )
    add_custom_target(run_codegen DEPENDS "${CODEGEN_SENTINEL}")
endif()

# ---------------------------------------------------------------------------
# Include paths
# ---------------------------------------------------------------------------

target_include_directories(app PRIVATE
    ${DIAG_ROOT}/core
    ${DIAG_ROOT}/core/uds_services
    ${DIAG_ROOT}/transport
    ${DIAG_ROOT}/config
    ${DIAG_ROOT}/platform
    ${DIAG_ROOT}/platform/zephyr
    ${DIAG_GENERATED_DIR}
)

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

# UDS service source list — set EDS_SERVICE_SRCS.
include(${DIAG_ROOT}/cmake/eds_service_sources.cmake)

target_sources(app PRIVATE

    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c

    # [EDS#56] SecurityAccess key source: placeholder / application / OTP
    ${DIAG_ROOT}/platform/zephyr/zephyr_key_source.c

    # UDS core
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
    ${DIAG_ROOT}/core/uds_transfer_ctx.c

    # UDS service handlers (all 16 SIDs + dispatch table).
    ${EDS_SERVICE_SRCS}

    # ISO-TP + CAN
    ${DIAG_ROOT}/transport/isotp.c
    ${DIAG_ROOT}/transport/can_transport.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_can.c  # moved from transport/ — phase-housekeeping

    # Databases
    ${DIAG_ROOT}/config/did_database.c
    ${DIAG_ROOT}/config/dtc_database.c
    ${DIAG_ROOT}/config/dtc_mirror.c
    ${DIAG_ROOT}/config/routine_database.c

    # Platform
    ${DIAG_ROOT}/platform/uds_flash_ops.c
    ${DIAG_ROOT}/platform/uds_image_policy.c  # [#232] Image verification policy singleton
    ${DIAG_ROOT}/platform/uds_sha256.c        # [#232 Phase 2] Streaming SHA-256
    ${DIAG_ROOT}/platform/uds_mcuboot_image.c # [#232 Phase 2] MCUboot header/TLV parser
    ${DIAG_ROOT}/platform/uds_mcuboot_image_policy.c # [EDS#319] MCUboot image policy, shared with FreeRTOS
    ${DIAG_ROOT}/platform/zephyr/zephyr_port.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_mutex.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_timer.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_wdt.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_platform_api.c
    # SafeBoot: MCUboot secondary-slot flash ops
    # Called from generated/uds_init.c (zephyr_flash_ops_init())
    ${DIAG_ROOT}/platform/zephyr/zephyr_flash_ops.c
    # SafeBoot: MCUboot reference image policy (digest verify + boot_request_upgrade)
    # Called from src/main.c (zephyr_mcuboot_image_policy_init()) — [#277/#232 Phase 2]
    ${DIAG_ROOT}/platform/zephyr/zephyr_mcuboot_image_policy.c

    # Generated
    ${DIAG_GENERATED_DIR}/did_handlers.c
    ${DIAG_GENERATED_DIR}/uds_init.c
    ${DIAG_GENERATED_DIR}/did_safety_wrappers.c
    ${DIAG_GENERATED_DIR}/routine_handlers.c
)

# NVM store — mock on native_sim; on hardware, the append-only backend
# (issue #304) for STM32H7 boards, whose 128 KB / up-to-4000ms-erase
# sectors make platform/zephyr/nvm_store.c's NVS backend architecturally
# unsound (nvs_mount() fails outright — #200/#304's real-hardware
# evidence), and plain NVS elsewhere until a board is confirmed to need
# the same treatment. native_sim does not have flash partitions at all;
# use basic_ecu for simulation.
if(CONFIG_BOARD_NATIVE_SIM)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store_mock.c)
elseif(CONFIG_BOARD_NUCLEO_H743ZI OR CONFIG_BOARD_NUCLEO_H753ZI)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store_append.c)
    target_compile_definitions(app PRIVATE DIAG_NVM_BACKEND_APPEND=1)
else()
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store.c)
endif()

# [EDS#796] The WCET measurement build's source and define (cmake/eds_wcet.cmake).
eds_wcet_sources(${DIAG_ROOT})

if(NOT DIAG_SKIP_CODEGEN AND TARGET run_codegen)
    add_dependencies(app run_codegen)
endif()

# Suppress the uds_msg_buf_t _Static_assert for all Zephyr example builds.
# The Zephyr task stacks for these examples (4096-6144 bytes) are large enough
# to hold the struct if needed, but all EDS stack buffers are module-level
# statics — the assert would fire as a false positive on every compilation unit.
# Zephyr's native_sim gets this via the CMakeLists.txt native_sim block;
# hardware targets need it here.
target_compile_definitions(app PRIVATE EDS_MSG_BUF_MAX_STACK_BYTES=8192)

# ISO-TP flow control: no override. The stack's own default is what the ECU
# advertises: STmin 0 and a block size of half the RX queue depth
# (transport/isotp.h, EDS#558). This block used to force BS 4 / STmin 1 ms
# (#313), the workaround for a burst overflowing the old 8-frame CAN RX queue;
# the deeper queue and the BS derived from it make it unnecessary.
