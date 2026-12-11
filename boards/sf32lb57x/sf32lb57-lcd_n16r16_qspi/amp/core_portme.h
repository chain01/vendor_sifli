/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SF57_CORE_PORTME_H
#define SF57_CORE_PORTME_H

#include <stdint.h>
#include <stddef.h>

#define HAS_FLOAT 1
#define HAS_STDIO 0
#define HAS_PRINTF 0
#define SEED_METHOD SEED_ARG
#define MEM_METHOD MEM_MALLOC
#define MULTITHREAD 2
#define MAIN_HAS_NOARGC 0
#define MAIN_HAS_NORETURN 0
#define PARALLEL_METHOD "SF57 AMP"
#define MEM_LOCATION "H: NOR XIP/DTCM; A: SRAM2 cached/private work"
#define COMPILER_VERSION "GCC " __VERSION__
#ifndef AMP_OPT
#  define AMP_OPT ""
#endif
#define CORE_DEBUG 0
#define COMPILER_REQUIRES_SORT_RETURN 0
#define COMPILER_FLAGS AMP_OPT " -mcpu=cortex-m33 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard -fno-strict-aliasing -fomit-frame-pointer"
#define crc16 sf57_mark_crc16
#define ee_printf printf

typedef uint8_t ee_u8;
typedef int16_t ee_s16;
typedef uint16_t ee_u16;
typedef signed int ee_s32;
typedef unsigned int ee_u32;
typedef double ee_f32;
typedef uintptr_t ee_ptr_int;
typedef size_t ee_size_t;
typedef uint32_t CORE_TICKS;

#define align_mem(x) ((void *)(((ee_ptr_int)(x) + 3u) & ~(ee_ptr_int)3))
typedef struct { ee_u8 portable_id; } core_portable;
extern ee_u32 default_num_contexts;
void portable_init(core_portable *p, int *argc, char *argv[]);
void portable_fini(core_portable *p);
int ee_printf(const char *fmt, ...);

#endif
