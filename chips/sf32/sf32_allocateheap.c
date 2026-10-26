/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_allocateheap.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* Single flat heap for the SF32LB57 HCPU.
 *
 * Layout produced by boards/sf32lb57gy_lcd/scripts/ld.script (low to high):
 *
 *   HPSYS RAM0 0x20000000  .ram_vectors (unused) | .data | .ramfunc | .bss
 *   _ebss                  IDLE thread stack (CONFIG_IDLETHREAD_STACKSIZE)
 *   g_idle_topstack        heap
 *   SF32LB57_NUTTX_RAM_LIMIT (0x20040000)  end of the first-round window
 *
 * Nothing above the window is added: HPSYS RAM2 is left for the bootloader
 * patch/ACPU evidence, the ACPU region and the IPC mailbox are off limits.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <assert.h>

#include <nuttx/arch.h>
#include <nuttx/kmalloc.h>

#include "arm_internal.h"
#include "sf32lb57x/sf32lb57_memorymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#if defined(CONFIG_BUILD_PROTECTED) || defined(CONFIG_BUILD_KERNEL)
#  error "SF32LB57: only the flat build is supported by this port"
#endif

#if CONFIG_MM_REGIONS > 1
#  error "SF32LB57: only one heap region is defined; do not enable extra regions"
#endif

#if defined(CONFIG_MM_KERNEL_HEAP)
#  error "SF32LB57: kernel heap is not supported by this port"
#endif

#if defined(CONFIG_ARCH_USE_TEXT_HEAP) || defined(CONFIG_ARCH_USE_DATA_HEAP)
#  error "SF32LB57: text/data heap helpers are not implemented"
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: up_allocate_heap
 *
 * Description:
 *   Return the single flat-build heap: from g_idle_topstack up to the end of
 *   the first-round NuttX RAM window.
 *
 ****************************************************************************/

void up_allocate_heap(void **heap_start, size_t *heap_size)
{
  uintptr_t start = (uintptr_t)g_idle_topstack;

  DEBUGASSERT(start >= (uintptr_t)_ebss);
  DEBUGASSERT(start < SF32LB57_NUTTX_RAM_LIMIT);

  *heap_start = (void *)start;
  *heap_size  = SF32LB57_NUTTX_RAM_LIMIT - start;
}
