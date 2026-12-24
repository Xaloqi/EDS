# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
# =============================================================================
# Xaloqi EDS
# cmake/eds_config_override.cmake
#
# PURPOSE: [EDS#796] Build an example's application with another
# configuration directory: a diagnostics_config.yaml with its generated/
# sources next to it, such as the table-ceiling configs of examples/max_table/:
#
#     west build ... examples/safeboot_ecu -- -DDIAG_SKIP_CODEGEN=ON \
#         -DDIAG_CONFIG_DIR=$PWD/examples/max_table/safeboot_ecu
#
# The directory replaces the example's own diagnostics_config.yaml and
# generated/; everything else (DIAG_SKIP_CODEGEN included) works as without
# it. Include after DIAG_CONFIG_YAML and DIAG_GENERATED_DIR are set and before
# the codegen block.
# =============================================================================

set(DIAG_CONFIG_DIR "" CACHE PATH
    "Another configuration directory: diagnostics_config.yaml + generated/ (examples/max_table/)")

if(DIAG_CONFIG_DIR)
    get_filename_component(_eds_cfg_dir "${DIAG_CONFIG_DIR}" ABSOLUTE)
    if(NOT EXISTS "${_eds_cfg_dir}/diagnostics_config.yaml")
        message(FATAL_ERROR "[DIAG] DIAG_CONFIG_DIR: no diagnostics_config.yaml in ${_eds_cfg_dir}")
    endif()
    set(DIAG_CONFIG_YAML   "${_eds_cfg_dir}/diagnostics_config.yaml")
    set(DIAG_GENERATED_DIR "${_eds_cfg_dir}/generated")
    get_filename_component(_eds_sentinel_name "${CODEGEN_SENTINEL}" NAME)
    set(CODEGEN_SENTINEL   "${DIAG_GENERATED_DIR}/${_eds_sentinel_name}")
    message(STATUS "[DIAG] Configuration directory: ${_eds_cfg_dir}")
endif()
