# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# Module CMake entry (zephyr/module.yml build: cmake: zephyr). It adds only
# sources that a Kconfig switch turns on, so a build with every switch off is
# unchanged. Application sources stay in each example's own CMakeLists.txt
# (see the FIX note in module.yml: the root CMakeLists.txt is an app).
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/eds_native_sim_reboot.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/eds_fault_record.cmake)
