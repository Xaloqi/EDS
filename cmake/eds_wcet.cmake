# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
# =============================================================================
# Xaloqi EDS
# cmake/eds_wcet.cmake
#
# PURPOSE: [EDS#796] The WCET measurement build (docs/PERFORMANCE.md):
#
#     west build ... -- -DDIAG_WCET_MEASURE=1
#
# Include this file before find_package(Zephyr): it adds
# platform/zephyr/wcet_measurement.conf to EXTRA_CONF_FILE. After
# find_package(Zephyr), call eds_wcet_sources(<DIAG_ROOT>): it defines
# DIAG_WCET_MEASURE=1 for the app and adds platform/zephyr/zephyr_wcet.c.
#
# The older form, -DEXTRA_CFLAGS=-DDIAG_WCET_MEASURE=1, turns the option on
# too, so it still links. Off by default: no shipped build defines it.
# =============================================================================

option(DIAG_WCET_MEASURE "Measurement only: DWT cycle counts on the console (docs/PERFORMANCE.md)" OFF)
if(NOT DIAG_WCET_MEASURE AND "${EXTRA_CFLAGS}" MATCHES "DIAG_WCET_MEASURE")
    set(DIAG_WCET_MEASURE ON)
endif()

if(DIAG_WCET_MEASURE)
    list(APPEND EXTRA_CONF_FILE "${CMAKE_CURRENT_LIST_DIR}/../platform/zephyr/wcet_measurement.conf")
endif()

function(eds_wcet_sources diag_root)
    if(NOT DIAG_WCET_MEASURE)
        return()
    endif()
    if(NOT CONFIG_TIMING_FUNCTIONS)
        message(FATAL_ERROR "[DIAG] DIAG_WCET_MEASURE needs CONFIG_TIMING_FUNCTIONS=y "
                            "(platform/zephyr/wcet_measurement.conf).")
    endif()
    target_compile_definitions(app PRIVATE DIAG_WCET_MEASURE=1)
    target_sources(app PRIVATE ${diag_root}/platform/zephyr/zephyr_wcet.c)
    message(STATUS "[DIAG] WCET measurement build (DIAG_WCET_MEASURE): not a firmware image")
endfunction()
