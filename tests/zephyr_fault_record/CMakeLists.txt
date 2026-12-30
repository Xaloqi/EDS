# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# EDS#870: the fault record on native_sim, through real fatal errors and real
# reboots (the process re-executes itself, EDS#869). See src/main.c. Run it in
# an empty directory: it keeps ./fault_record.bin there.
#
#   west build -b native_sim EDS/tests/zephyr_fault_record
#   mkdir run && cd run && ../build/zephyr/zephyr.exe
cmake_minimum_required(VERSION 3.20.0)

set(DIAG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
list(APPEND EXTRA_DTC_OVERLAY_FILE
    "${DIAG_ROOT}/boards/native_sim/native_sim_fault_record.overlay"
    "${CMAKE_CURRENT_SOURCE_DIR}/stage.overlay")

include(${DIAG_ROOT}/cmake/eds_zephyr_module.cmake)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(eds_zephyr_fault_record)

target_include_directories(app PRIVATE
    ${DIAG_ROOT}/core
    ${DIAG_ROOT}/config
    ${DIAG_ROOT}/platform
    ${DIAG_ROOT}/platform/zephyr
)
# core/eds_fault_record.c and platform/zephyr/zephyr_fault_record.c come from
# the module (cmake/eds_fault_record.cmake).
target_sources(app PRIVATE
    src/main.c
    ${DIAG_ROOT}/core/uds_comm_control.c
    ${DIAG_ROOT}/config/did_database.c
    ${DIAG_ROOT}/config/dtc_database.c
    ${DIAG_ROOT}/config/dtc_data_store.c
    ${DIAG_ROOT}/config/dtc_mirror.c
    ${DIAG_ROOT}/platform/zephyr/nvm_store_mock.c
    ${DIAG_ROOT}/core/uds_transfer_ctx.c
)
target_compile_definitions(app PRIVATE EDS_MSG_BUF_MAX_STACK_BYTES=8192)

# The control: Zephyr's default handler in place of EDS's. The test must fail.
option(FAULT_RECORD_NO_HANDLER "Do not install the fault record's handler" OFF)
if(FAULT_RECORD_NO_HANDLER)
  target_compile_definitions(app PRIVATE FAULT_RECORD_NO_HANDLER=1)
endif()
