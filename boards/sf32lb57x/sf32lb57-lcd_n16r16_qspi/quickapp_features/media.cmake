# SPDX-License-Identifier: Apache-2.0
# Included from sf57_register_quickapp(), after apps creates feature_impls.
# The JIDL helper is defined under apps. Its directory variables are local
# to that subtree, so supply the same paths in this deferred call.
set(QUICKAPP_FEATURES_OUT_DIR "${CMAKE_BINARY_DIR}/jidl_generated")
set(JIDL_TOOL "${NUTTX_APPS_DIR}/../prebuilts/tools/rust/bin/jidl/jidl_gen_cpp")
target_include_directories(feature_impls PRIVATE "${NUTTX_BOARD_ABS_DIR}/apps")
# The deferred generator and the feature library live in different
# directory scopes. Older CMake policies keep GENERATED directory-local.
set_source_files_properties(
  "${QUICKAPP_FEATURES_OUT_DIR}/jidl/sf57_record.cpp"
  "${QUICKAPP_FEATURES_OUT_DIR}/jidl/sf57_audio.cpp"
  TARGET_DIRECTORY feature_impls PROPERTIES GENERATED TRUE)
nuttx_add_jidl(
  TARGET feature_impls
  FEATURE_SRCS "${CMAKE_CURRENT_LIST_DIR}/media.cpp"
               "${NUTTX_BOARD_ABS_DIR}/apps/sf57_qa_audio.c"
  JIDLS "${CMAKE_CURRENT_LIST_DIR}/sf57_record.jidl"
        "${CMAKE_CURRENT_LIST_DIR}/sf57_audio.jidl"
  FEATURE_NAMES system_record system_audio)

get_property(bench GLOBAL PROPERTY SF57_QUICKAPP_BENCH)
if(bench)
  target_sources(lvgl PRIVATE "${CMAKE_CURRENT_LIST_DIR}/bench_probe.c")
  set_source_files_properties("${QUICKAPP_FEATURES_OUT_DIR}/jidl/sf57_bench.cpp"
    TARGET_DIRECTORY feature_impls PROPERTIES GENERATED TRUE)
  nuttx_add_jidl(
    TARGET feature_impls
    FEATURE_SRCS "${CMAKE_CURRENT_LIST_DIR}/bench.cpp"
    JIDLS "${CMAKE_CURRENT_LIST_DIR}/sf57_bench.jidl"
    FEATURE_NAMES system_bench)
endif()
