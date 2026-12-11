# SPDX-License-Identifier: Apache-2.0
get_filename_component(amp_source "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
get_filename_component(core "${amp_source}/../../../../../../apps/benchmarks/coremark/coremark" ABSOLUTE)
set(worker_dir "${CMAKE_CURRENT_BINARY_DIR}/worker")
set(payload "${worker_dir}/worker.bin")
set(opt -Os)
if(CONFIG_DEBUG_CUSTOMOPT)
  set(opt "${CONFIG_DEBUG_OPTLEVEL}")
endif()
set(algorithms core_main core_list_join core_matrix core_state core_util)
foreach(name IN LISTS algorithms)
  list(APPEND algorithm_sources "${core}/${name}.c")
  list(APPEND algorithm_objects "${worker_dir}/${name}.c.o")
endforeach()
# Both linkers consume the very same five CoreMark object files.
add_custom_command(OUTPUT "${payload}" ${algorithm_objects}
  COMMAND bash "${CMAKE_CURRENT_LIST_DIR}/build-worker.sh" "${core}"
               "${worker_dir}" "${CMAKE_C_COMPILER}" "${CMAKE_OBJCOPY}" "${opt}"
  DEPENDS build-worker.sh worker.c worker_vectors.S worker.ld amp.h core_portme.h
          ${algorithm_sources} ${core}/coremark.h ${core}/coremark.md5
  VERBATIM)
configure_file(worker_image.S.in "${CMAKE_CURRENT_BINARY_DIR}/worker_image.S" @ONLY)
set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/worker_image.S" PROPERTY OBJECT_DEPENDS "${payload}")
set_source_files_properties(${algorithm_objects} PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
nuttx_add_application(NAME ampmark STACKSIZE 8192
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}" "${core}"
  SRCS host.c "${CMAKE_CURRENT_BINARY_DIR}/worker_image.S" ${algorithm_objects})
