# SPDX-License-Identifier: Apache-2.0
set(image "${CMAKE_CURRENT_BINARY_DIR}/sf57_acpu.bin")
set(elf "${CMAKE_CURRENT_BINARY_DIR}/sf57_acpu.elf")
set(wrapper "${CMAKE_CURRENT_BINARY_DIR}/sf57_acpu_image.S")
add_custom_command(
  OUTPUT "${image}"
  BYPRODUCTS "${elf}"
  COMMAND "${CMAKE_C_COMPILER}" -mcpu=cortex-m33 -mthumb -mfloat-abi=soft
          -Os -ffreestanding -fno-builtin -nostdlib -Wall -Wextra -Werror
          "-T${CMAKE_CURRENT_SOURCE_DIR}/worker.ld" -Wl,--build-id=none
          "${CMAKE_CURRENT_SOURCE_DIR}/vectors.S"
          "${CMAKE_CURRENT_SOURCE_DIR}/worker.c" -o "${elf}"
  COMMAND "${CMAKE_OBJCOPY}" -O binary "${elf}" "${image}"
  DEPENDS worker.ld vectors.S worker.c wire.h ../include/sf57_acpu.h
  VERBATIM)
configure_file(image.S.in "${wrapper}" @ONLY)
add_custom_target(sf57_acpu_image DEPENDS "${image}")
add_dependencies(arch sf57_acpu_image)
target_sources(arch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../sf57_acpu.c"
                            "${wrapper}")
set_property(SOURCE "${wrapper}" TARGET_DIRECTORY arch
             PROPERTY OBJECT_DEPENDS "${image}")
# rpmsg_port.h is NuttX's in-tree transport-side interface.
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../sf57_acpu.c"
             TARGET_DIRECTORY arch APPEND PROPERTY INCLUDE_DIRECTORIES
             "${CMAKE_SOURCE_DIR}/drivers/rpmsg")
