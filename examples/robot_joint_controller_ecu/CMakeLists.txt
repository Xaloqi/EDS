# examples/robot_joint_controller_ecu/CMakeLists.txt
cmake_minimum_required(VERSION 3.20.0)

# [#414] EDS Kconfig comes from this tree, not whichever EDS module the
# workspace has. Must precede find_package(Zephyr).
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/eds_zephyr_module.cmake)

# [EDS#870] The fault record's retained area, for the boards that EDS has one for.
# Another board: pass your own overlay with -DEXTRA_DTC_OVERLAY_FILE=
# (docs/INTEGRATION_GUIDE.md 4b.5). BOARD is not a CMake variable yet when it
# comes from the environment.
set(_robot_board "${BOARD}")
if(NOT _robot_board)
    set(_robot_board "$ENV{BOARD}")
endif()
string(REGEX REPLACE "[/@].*$" "" _robot_board "${_robot_board}")
set(_robot_fr_overlay
    "${CMAKE_CURRENT_SOURCE_DIR}/../../boards/${_robot_board}/${_robot_board}_fault_record.overlay")
if(_robot_board AND EXISTS "${_robot_fr_overlay}")
    list(APPEND EXTRA_DTC_OVERLAY_FILE "${_robot_fr_overlay}")
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(robot_joint_controller_ecu
    VERSION     1.0.0
    LANGUAGES   C
    DESCRIPTION "Robot Joint Controller ECU — Xaloqi EDS robotics example"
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

set(DIAG_ROOT           "${CMAKE_CURRENT_SOURCE_DIR}/../..")
# The same firmware for another joint: -DROBOT_JOINT_CONFIG_DIR=<dir> takes the
# YAML and generated/ from <dir> instead of this directory, e.g. one of
# examples/robot_arm_three_joints/joint1..3 (distinct CAN IDs; see its README).
set(ROBOT_JOINT_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH
    "Directory holding diagnostics_config.yaml and generated/ for this build")
set(DIAG_CONFIG_YAML    "${ROBOT_JOINT_CONFIG_DIR}/diagnostics_config.yaml")
set(DIAG_CODEGEN_SCRIPT "${DIAG_ROOT}/tools/codegen.py")
set(DIAG_GENERATED_DIR  "${ROBOT_JOINT_CONFIG_DIR}/generated")
if(NOT EXISTS "${DIAG_CONFIG_YAML}")
    message(FATAL_ERROR "ROBOT_JOINT_CONFIG_DIR=${ROBOT_JOINT_CONFIG_DIR} has no diagnostics_config.yaml")
endif()
set(CODEGEN_SENTINEL    "${DIAG_GENERATED_DIR}/generated_config.h")

option(DIAG_SKIP_CODEGEN "Skip codegen (use existing generated/ files)" OFF)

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
        COMMENT  "[robot_ecu] Generating sources..."
        VERBATIM
    )
    add_custom_target(run_codegen DEPENDS "${CODEGEN_SENTINEL}")
endif()

target_include_directories(app PRIVATE
    ${DIAG_ROOT}/core
    ${DIAG_ROOT}/core/uds_services
    ${DIAG_ROOT}/transport
    ${DIAG_ROOT}/config
    ${DIAG_ROOT}/platform
    ${DIAG_ROOT}/platform/zephyr
    ${DIAG_GENERATED_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# UDS service source list — set EDS_SERVICE_SRCS.
include(${DIAG_ROOT}/cmake/eds_service_sources.cmake)

target_sources(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/joint_sim.c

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
    ${DIAG_ROOT}/platform/zephyr/zephyr_port.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_mutex.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_timer.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_wdt.c
    ${DIAG_ROOT}/platform/zephyr/zephyr_platform_api.c

    # Generated
    ${DIAG_GENERATED_DIR}/did_handlers.c
    ${DIAG_GENERATED_DIR}/uds_init.c
    ${DIAG_GENERATED_DIR}/did_safety_wrappers.c
    ${DIAG_GENERATED_DIR}/routine_handlers.c
)

# [EDS#755] On native_sim the over-temperature fault can be injected and healed
# from the host (-joint_fault / -joint_fault_file, src/joint_fault_native_sim.c).
# Every other board takes the ramp alone.
# BENCH ONLY, off by default, never in a release image: -DDIAG_BENCH_CAN_FAULT=ON
# sets and heals it from a raw CAN frame instead, on any board
# (examples/common/bench/bench_can_fault.h, scripts/bench_roe_dtc.py).
option(DIAG_BENCH_CAN_FAULT "Bench only: set and heal the over-temperature fault from a CAN frame (0x6F0)" OFF)
if(DIAG_BENCH_CAN_FAULT)
    target_sources(app PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/joint_fault_bench_can.c
        ${DIAG_ROOT}/examples/common/bench/bench_can_fault.c)
    target_include_directories(app PRIVATE ${DIAG_ROOT}/examples/common/bench)
    target_compile_definitions(app PRIVATE DIAG_BENCH_CAN_FAULT=1)
elseif(CONFIG_BOARD_NATIVE_SIM)
    target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/joint_fault_native_sim.c)
else()
    target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/joint_fault_fixed.c)
endif()

# [EDS#580] Bench only: mark DTC 0xA00101 permanent once it is confirmed, and
# (with boards/native_sim/native_sim_bench_nvs.conf) keep the DTC mirror in
# NVS on native_sim's flash simulator, so the permanent-DTC behaviour of
# EDS#534 / #537 can be shown over a reboot. Off by default.
option(DIAG_BENCH_PERMANENT_DTC "Bench only: mark the over-temperature DTC permanent when confirmed" OFF)
if(DIAG_BENCH_PERMANENT_DTC)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/bench_permanent_dtc.c)
    target_compile_definitions(app PRIVATE DIAG_BENCH_PERMANENT_DTC=1)
endif()

# [EDS#870] Bench only: UDS routine 0xFDF0 raises a real fatal error, so that a
# tester can see the fault record end to end (scripts/e2e_fault_record.py).
# Off by default, never in a release image (scripts/verify_no_test_hooks.py).
option(DIAG_BENCH_FAULT_INJECT "Bench only: routine 0xFDF0 raises a fatal error" OFF)
if(DIAG_BENCH_FAULT_INJECT)
    target_sources(app PRIVATE ${DIAG_ROOT}/examples/common/bench/bench_fault_inject.c)
    target_include_directories(app PRIVATE ${DIAG_ROOT}/examples/common/bench)
    target_compile_definitions(app PRIVATE DIAG_BENCH_FAULT_INJECT=1)
endif()

# [EDS#640] The append-only backend (#304) instead of NVS, on the same partition:
# for flash whose write block NVS cannot take (the MCX N947's is 128 bytes, NVS
# maximum 32). On by default on frdm_mcxn947; on native_sim pass
# -DDIAG_NVM_BACKEND_APPEND=ON with native_sim_bench_nvs_wb128.overlay.
option(DIAG_NVM_BACKEND_APPEND "Use the append-only NVM backend instead of NVS" OFF)

if(CONFIG_BOARD_NATIVE_SIM AND NOT (DIAG_BENCH_PERMANENT_DTC AND CONFIG_NVS))
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store_mock.c)
elseif(DIAG_NVM_BACKEND_APPEND OR CONFIG_BOARD_FRDM_MCXN947)
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store_append.c)
    target_compile_definitions(app PRIVATE DIAG_NVM_BACKEND_APPEND=1)
else()
    target_sources(app PRIVATE ${DIAG_ROOT}/platform/zephyr/nvm_store.c)
endif()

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
