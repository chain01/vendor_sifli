/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SF57_ACPU_WIRE_H
#define SF57_ACPU_WIRE_H

#include <stdint.h>
#include "../include/sf57_acpu.h"

/* SiFli-SDK drivers/cmsis/sf32lb57x/{mem_map,register}.h. C3 is H->A,
 * C4 is A->H. C1 and 0x2007fc00 onward belong to HCPU/LCPU communications.
 */

#define AC_VTOR       0x2006fc00u
#define AC_STACK      0x2007f800u
#define AC_REQUEST    ((volatile struct ac_frame *)0x2007f800u)
#define AC_REPLY      ((volatile struct ac_reply *)0x2007fa00u)
#define AC_MMIO(a)    (*(volatile uint32_t *)(uintptr_t)(a))
#define AC_C3         0x50082030u
#define AC_C4         0x50082048u
#define AC_IER(c)     AC_MMIO((c) + 0x00u)
#define AC_TRIGGER(c) AC_MMIO((c) + 0x04u)
#define AC_CLEAR(c)   AC_MMIO((c) + 0x08u)
#define AC_PENDING(c) AC_MMIO((c) + 0x10u)
#define AC_BIT        1u
#define AC_IRQ        80u

#define AC_READY      0x41435031u
#define AC_FAULT      0x4641554cu
#define AC_CONTROL    60u
#define AC_ECHO       SF57_ACPU_ECHO
#define AC_CRC32      SF57_ACPU_CRC32
#define AC_STALL      63u
#define AC_LOAD       SF57_ACPU_LOAD
#define AC_MAX_DATA   SF57_ACPU_MAX_DATA

/* One outstanding RPMsg frame. Writer publishes sequence last, then
 * issues DSB and rings the doorbell. Only the writer modifies a slot.
 */

struct ac_frame
{
  uint32_t sequence;
  uint32_t src;
  uint32_t dst;
  uint32_t reserved;
  uint16_t len;
  uint16_t flags;
  uint8_t data[AC_MAX_DATA];
};

struct ac_reply
{
  uint32_t state;
  uint32_t vtor;
  uint32_t cpuid;
  uint32_t irqs;
  uint32_t accepted;
  uint32_t cfsr;
  struct ac_frame frame;
};

_Static_assert(sizeof(struct ac_frame) <= 512, "HCPU TX slot overflow");
_Static_assert(sizeof(struct ac_reply) <= 512, "ACPU TX slot overflow");

static inline void ac_barrier(void)
{
  __asm__ volatile ("dsb sy" ::: "memory");
}

#endif
