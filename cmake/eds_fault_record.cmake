# =============================================================================
# cmake/eds_fault_record.cmake — fault record over a reset [EDS#870]
#
# Included by zephyr/CMakeLists.txt (the module's CMake entry). With
# CONFIG_EDS_FAULT_RECORD (default n) it adds the core module and its Zephyr
# part to the app target, not to a library of their own: they use the DTC and
# DID databases, so they must see the same macros and include paths as the
# application's other EDS sources. Without the switch this file adds nothing.
# =============================================================================

if(CONFIG_EDS_FAULT_RECORD)
  get_filename_component(_eds_fr_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
  target_sources(app PRIVATE
    ${_eds_fr_root}/core/eds_fault_record.c
    ${_eds_fr_root}/platform/zephyr/zephyr_fault_record.c
  )
  target_include_directories(app PRIVATE
    ${_eds_fr_root}/core
    ${_eds_fr_root}/config
    ${_eds_fr_root}/platform/zephyr
  )
  if(CONFIG_BOARD_NATIVE_SIM)
    target_sources(native_simulator INTERFACE
      ${_eds_fr_root}/platform/zephyr/native_sim/native_sim_fault_record_host.c)
  endif()
endif()
