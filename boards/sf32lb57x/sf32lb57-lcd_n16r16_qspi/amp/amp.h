/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SF57_AMP_H
#define SF57_AMP_H
#include "coremark.h"

/* Board partition layout. Only the worker owns the private cached region
 * while running. Commands and responses are uncached on both processors. */
#define A_VECTORS    0x2006fc00u
#define A_WORK       0x2007c000u
#define A_STACK_TOP  0x2007f800u
#define A_READY      0x414d5031u
#define A_FAULT      0x4641554cu
#define A_IRQ        80u
#define A_IRQn       (16u + A_IRQ)
#define MMIO32(a)    (*(volatile uint32_t *)(uintptr_t)(a))
#define A_CONTROL    MMIO32(0x500020acu)
#define A_WAIT       (1u << 0)
#define A_RESET      (1u << 3)
#define A_ENABLE     (1u << 4)
#define A_VTOR_MASK  0xffffff80u
#define RCC_ESR1     MMIO32(0x50000010u)
#define MAILBOX_EN   (1u << 1)
#define C3_BASE      0x50082030u
#define C4_BASE      0x50082048u
#define MB_IER(b)    MMIO32((b) + 0x00u)
#define MB_TRIGGER(b) MMIO32((b) + 0x04u)
#define MB_CLEAR(b)  MMIO32((b) + 0x08u)
#define MB_PENDING(b) MMIO32((b) + 0x10u)
#define DOORBELL     1u
#define CYCCNT       MMIO32(0xe0001004u)

enum amp_operation { AMP_PING = 1, AMP_CLOCK, AMP_ITERATE };

struct amp_request
{
  uint32_t sequence;
  uint32_t operation;
  uint32_t gate;
  core_results context;
};

struct amp_reply
{
  uint32_t status;
  uint32_t sequence;
  uint32_t rx_irqs;
  uint32_t clock_started;
  uint32_t cycles;
  uint32_t vtor;
  uint32_t cpuid;
  uint32_t ccr;
  uint32_t fault_status;
  uint32_t fault_address;
  uint16_t crc;
  uint16_t crclist;
  uint16_t crcmatrix;
  uint16_t crcstate;
};

#define REQUEST ((volatile struct amp_request *)0x2007f800u)
#define REPLY   ((volatile struct amp_reply *)0x2007fa00u)
_Static_assert(sizeof(struct amp_request) <= 512, "request exceeds board mailbox");
_Static_assert(sizeof(struct amp_reply) <= 512, "reply exceeds board mailbox");

static inline void amp_barrier(void)
{
  __asm__ volatile ("dsb sy" ::: "memory");
}
#endif
