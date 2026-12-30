# =============================================================================
# cmake/eds_native_sim_reboot.cmake — native_sim reboot re-executes [EDS#869]
#
# Included by zephyr/CMakeLists.txt (the module's CMake entry), so every
# Zephyr build that loads EDS as a module gets it, examples or not.
#
# With CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC (default y on native_sim, see
# Kconfig): a strong sys_arch_reboot() in the Zephyr image, and its execv()
# half in the native simulator runner (host libc). Without it (every board,
# and native_sim with =n) this file adds nothing.
# =============================================================================

if(CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC)
  get_filename_component(_eds_ns_dir "${CMAKE_CURRENT_LIST_DIR}/../platform/zephyr/native_sim" ABSOLUTE)
  zephyr_library_named(eds_native_sim_reboot)
  zephyr_library_sources(${_eds_ns_dir}/native_sim_reboot.c)
  target_sources(native_simulator INTERFACE ${_eds_ns_dir}/native_sim_reboot_host.c)
endif()
