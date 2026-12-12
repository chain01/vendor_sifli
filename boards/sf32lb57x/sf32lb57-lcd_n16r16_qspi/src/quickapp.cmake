# SPDX-License-Identifier: Apache-2.0
# The SF52 and SF57 HCPUs use the same Cortex-M33 hard-float ABI. Build
# vapp, UIKit and the feature manager from this tree, only import the
# runtime components that are missing from the open source checkout.
set(qa_libdir "${NUTTX_BOARD_ABS_DIR}/../../sf32lb52/libs/nsh_cmake")
foreach(lib gui_wrapper quickapp quickappfeatures quickapp_inspector)
  set(archive "${qa_libdir}/lib${lib}.a")
  if(EXISTS "${archive}")
    file(READ "${archive}" magic LIMIT 8 HEX)
  endif()
  if(NOT EXISTS "${archive}" OR NOT magic STREQUAL "213c617263683e0a")
    message(FATAL_ERROR "Missing SiFli archive ${archive}. Sync libs_sifli_sf32lb52 with Git LFS.")
  endif()
  nuttx_add_extra_library("${archive}")
endforeach()

if(CMAKE_HOST_APPLE)
  execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import mako, ply, jsonpath"
                  RESULT_VARIABLE deps_status ERROR_QUIET)
  if(NOT deps_status EQUAL 0)
    message(FATAL_ERROR "Install Mako, ply and jsonpath for ${Python3_EXECUTABLE}. See docs/SF57_QUICKAPP.md")
  endif()
endif()

# The open tree has no JIDL inputs for the two modules in
# libquickappfeatures. Add them after apps initializes the registry.
function(sf57_register_quickapp)
  # We ship plain JS. The host qjsc uses Linux-only types and tools on
  # macOS. libqjs for the board is a separate, required build target.
  if(CMAKE_HOST_APPLE AND CONFIG_INTERPRETERS_QUICKJS_NONE AND TARGET qjsc)
    set_property(TARGET qjsc PROPERTY EXCLUDE_FROM_ALL TRUE)
  endif()
  set(reg "${CMAKE_BINARY_DIR}/jidl_generated")
  # prompt_impl.cpp uses both generated "prompt.h" and "prompt/prompt.h".
  target_include_directories(feature_impls BEFORE PRIVATE "${reg}/jidl")
  if(CONFIG_SF57_LCD_AUDIO OR CONFIG_SF57_EPD_AUDIO)
    include("${NUTTX_BOARD_ABS_DIR}/quickapp_features/media.cmake")
  endif()
  if(CONFIG_FEATURE_SYSTEM_BRIGHTNESS)
    target_sources(feature_impls PRIVATE "${NUTTX_BOARD_ABS_DIR}/apps/sf57_brightness.c")
  endif()
  foreach(module app router)
    if(NOT TARGET quickapp_feature_system_${module})
      set(init "jse_system_${module}_initFeature")
      file(APPEND "${reg}/features_registry_list.h"
           "bool ${init}(FeatureRegistryHandle handle);\n")
      file(APPEND "${reg}/features_registry_table.h" "${init},\n")
    endif()
  endforeach()
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL sf57_register_quickapp)
target_link_options(nuttx PRIVATE -Wl,--wrap=lv_nuttx_uv_init)
if(CONFIG_SF57_BOARD_DISPLAY AND CONFIG_SF57_BOARD_INPUT)
  target_link_options(nuttx PRIVATE -Wl,--wrap=lv_group_add_obj)
endif()

# Keep the ROMFS small enough for the board-specific HCPU partition.
set(qa_data "${CMAKE_CURRENT_BINARY_DIR}/etc/data")
# The wrapper updates the selection file on incremental builds. Direct
# CMake builds default to the bundled app. Use a single LVGL owner.
set(selection "${CMAKE_BINARY_DIR}/sf57-quickapp-dir.txt")
if(NOT EXISTS "${selection}")
  file(WRITE "${selection}" "$ENV{SF57_QUICKAPP_DIR}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${selection}")
file(READ "${selection}" qa_dir)
if(NOT qa_dir AND CONFIG_SF57_BOARD_EPD)
  set(qa_dir "${NUTTX_BOARD_ABS_DIR}/quickapp/com.example.sf57.media")
elseif(NOT qa_dir)
  set(qa_dir "${NUTTX_BOARD_ABS_DIR}/quickapp/com.example.sf57")
endif()
file(REAL_PATH "${qa_dir}" qa_dir)
cmake_path(IS_PREFIX CMAKE_BINARY_DIR "${qa_dir}" NORMALIZE in_build_tree)
if(in_build_tree OR EXISTS "${qa_dir}/.git")
  message(FATAL_ERROR "Pass an unpacked application outside the build tree, not a repository")
endif()
file(READ "${qa_dir}/manifest.json" qa_manifest)
string(JSON qa_pkg GET "${qa_manifest}" package)
if(NOT qa_pkg MATCHES "^[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+$"
   OR NOT EXISTS "${qa_dir}/app.js")
  message(FATAL_ERROR "Expected an unpacked QuickApp with a package name and app.js in ${qa_dir}")
endif()
# genromfs copies into an existing staging directory. Drop stale files
# when changing apps or deleting assets, without touching the source app.
file(REMOVE_RECURSE "${qa_data}/app" "${CMAKE_CURRENT_BINARY_DIR}/romfs_etc/data/app")
file(GLOB_RECURSE qa_assets CONFIGURE_DEPENDS RELATIVE "${qa_dir}" "${qa_dir}/*")
foreach(asset IN LISTS qa_assets)
  if(IS_SYMLINK "${qa_dir}/${asset}")
    message(FATAL_ERROR "QuickApp resources must be regular files: ${asset}")
  endif()
  set(dst "${qa_data}/app/${qa_pkg}/${asset}")
  configure_file("${qa_dir}/${asset}" "${dst}" COPYONLY)
  list(APPEND romfs_assets "${dst}")
endforeach()
set(rc "${CMAKE_CURRENT_BINARY_DIR}/etc/init.d/rcS")
set(qa_test_server "")
if(qa_pkg STREQUAL "com.example.sf57.bench")
  if(NOT CONFIG_SF57_BOARD_DISPLAY OR CONFIG_SF57_BOARD_EPD)
    message(FATAL_ERROR "The SF57 benchmark needs the LCD quickapp profile")
  endif()
  # Only the test package links the timing probe. The JIDL registration
  # runs in the deferred apps pass, outside the current directory scope.
  set_property(GLOBAL PROPERTY SF57_QUICKAPP_BENCH TRUE)
  target_link_options(nuttx PRIVATE -Wl,--wrap=sf57_lcdc_blit)
  set(qa_test_server "qaloop &")
elseif(qa_pkg STREQUAL "com.example.sf57.media" AND CONFIG_SF57_WIFI_AIC)
  set(qa_test_server "qaloop &")
endif()
configure_file(etc/init.d/rcS.quickapp.in "${rc}" @ONLY)
set(qa_model SF32LB57-LCD)
if(CONFIG_SF57_BOARD_EPD)
  set(qa_model SF32LB57-EPD)
endif()
configure_file(etc/build.prop "${CMAKE_CURRENT_BINARY_DIR}/etc/build.prop" @ONLY)
list(APPEND romfs_assets "${rc}" "${CMAKE_CURRENT_BINARY_DIR}/etc/build.prop")
set(font "${NUTTX_DIR}/../vendor/openvela/boards/vela/resource/font/MiSans-Regular.ttf")
if(CONFIG_SF57_BOARD_EPD)
  # Keep all EPD partitions intact. Include printable ASCII and the actual
  # application's strings, with no font modification on the source tree.
  set(subsetter "${NUTTX_BOARD_ABS_DIR}/tools/quickapp-font.py")
  file(MAKE_DIRECTORY "${qa_data}/font")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${font}" "${subsetter}")
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${subsetter}" "${font}"
                  "${qa_dir}" "${qa_data}/font/MiSans-Regular.ttf"
                  COMMAND_ERROR_IS_FATAL ANY)
else()
  configure_file("${font}" "${qa_data}/font/MiSans-Regular.ttf" COPYONLY)
endif()
list(APPEND romfs_assets "${qa_data}/font/MiSans-Regular.ttf")
