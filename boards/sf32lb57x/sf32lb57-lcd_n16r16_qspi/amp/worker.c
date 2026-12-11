/* SPDX-License-Identifier: Apache-2.0 */
#include "amp.h"

#define SCB_VTOR MMIO32(0xe000ed08u)
#define SCB_CCR  MMIO32(0xe000ed14u)
#define MPU_CTRL MMIO32(0xe000ed94u)
#define MPU_RNR  MMIO32(0xe000ed98u)
#define MPU_RBAR MMIO32(0xe000ed9cu)
#define MPU_RLAR MMIO32(0xe000eda0u)
#define MPU_MAIR MMIO32(0xe000edc0u)
#define LINE_BYTES 32u
#define WORK_WINDOW 2048u

extern uint32_t _bss_start, _bss_end;
static volatile uint32_t pending;

static void region(unsigned index, uint32_t base, uint32_t last,
                   unsigned attributes, unsigned access)
{
  MPU_RNR = index;
  MPU_RBAR = base | access;
  MPU_RLAR = (last & ~31u) | (attributes << 1) | 1u;
}

static void setup_memory(void)
{
  /* System reset and clock gating between experiments. Only the work area
   * is cacheable for data; mailbox, stack and other local data are uncached.
   * The host has written the new image while this CPU was held in reset. */
  MPU_CTRL = 0;
  amp_barrier();
  unsigned regions = (MMIO32(0xe000ed90u) >> 8) & 255u;
  for (unsigned i = 0; i < regions; i++)
    {
      MPU_RNR = i;
      MPU_RLAR = 0;
    }
  MPU_MAIR = 0x44ffu;
  region(0, A_VECTORS, A_WORK - 1, 0, 4u);                 /* RO, X */
  region(1, A_WORK, A_WORK + WORK_WINDOW - 1, 0, 1u);       /* RW, XN */
  region(2, A_WORK + WORK_WINDOW, 0x2007ffffu, 1, 1u);      /* RW, XN */
  MPU_CTRL = 5u;                                            /* priv default */
  amp_barrier();
  __asm__ volatile ("isb" ::: "memory");
  MMIO32(0xe000ef50u) = 0;                                 /* ICIALLU */
  /* A reset leaves the caches disabled. Invalidate all D-cache sets/ways
   * using the geometry on this processor before enabling line allocation. */
  MMIO32(0xe000ed84u) = 0;                                 /* CSSELR L1D */
  amp_barrier();
  uint32_t id = MMIO32(0xe000ed80u);
  unsigned ways = (id >> 3) & 0x3ffu;
  unsigned sets = (id >> 13) & 0x7fffu;
  unsigned way_shift = ways ? __builtin_clz(ways) : 0;
  unsigned line_shift = (id & 7u) + 4u;
  for (unsigned s = 0; s <= sets; s++)
    for (unsigned w = 0; w <= ways; w++)
      MMIO32(0xe000ef60u) = (s << line_shift) | (w << way_shift);
  amp_barrier();
  SCB_CCR |= (1u << 16) | (1u << 17);
  amp_barrier();
  __asm__ volatile ("isb" ::: "memory");
}

static void transfer_work(uintptr_t maintenance_reg)
{
  for (uintptr_t a = A_WORK; a < A_WORK + WORK_WINDOW; a += LINE_BYTES)
    MMIO32(maintenance_reg) = a;
  amp_barrier();
}

void acpu_fault(void)
{
  REPLY->fault_status = MMIO32(0xe000ed28u);
  REPLY->fault_address = MMIO32(0xe000ed38u);
  REPLY->status = A_FAULT;
  amp_barrier();
  MB_TRIGGER(C4_BASE) = DOORBELL;
  for (;;) __asm__ volatile ("wfi");
}

void acpu_mailbox_irq(void)
{
  if (MB_PENDING(C3_BASE) & DOORBELL)
    {
      MB_CLEAR(C3_BASE) = DOORBELL;
      REPLY->rx_irqs++;
      pending = 1;
    }
  amp_barrier();
}

static void execute_request(void)
{
  uint32_t sequence = REQUEST->sequence;
  switch (REQUEST->operation)
    {
      case AMP_PING:
        break;

      case AMP_CLOCK:
        {
          uint32_t start = CYCCNT;
          REPLY->clock_started = sequence;
          amp_barrier();
          while (!REQUEST->gate) {}
          REPLY->cycles = CYCCNT - start;
        }
        break;

      case AMP_ITERATE:
        {
          core_results r = REQUEST->context;
          transfer_work(0xe000ef5cu); /* DCIMVAC before accepting host data */
          iterate(&r);
          transfer_work(0xe000ef70u); /* DCCIMVAC before returning ownership */
          REPLY->crc = r.crc;
          REPLY->crclist = r.crclist;
          REPLY->crcmatrix = r.crcmatrix;
          REPLY->crcstate = r.crcstate;
        }
        break;
      default:
        acpu_fault();
    }

  amp_barrier();
  REPLY->sequence = sequence;
  amp_barrier();
  MB_TRIGGER(C4_BASE) = DOORBELL;
}

void acpu_reset(void)
{
  __asm__ volatile ("cpsid i" ::: "memory");
  for (uint32_t *p = &_bss_start; p < &_bss_end; p++) *p = 0;
  SCB_VTOR = A_VECTORS;
  setup_memory();
  MMIO32(0xe000edfcu) |= 1u << 24;                         /* TRCENA */
  MMIO32(0xe0000fb0u) = 0xc5acce55u;                        /* DWT unlock */
  MMIO32(0xe0001000u) |= 1u;
  MB_CLEAR(C3_BASE) = DOORBELL;
  MB_IER(C3_BASE) |= DOORBELL;
  MMIO32(0xe000e280u + 4u * (A_IRQ / 32)) = 1u << (A_IRQ % 32);
  MMIO32(0xe000e100u + 4u * (A_IRQ / 32)) = 1u << (A_IRQ % 32);
  REPLY->vtor = SCB_VTOR;
  REPLY->cpuid = MMIO32(0xe000ed00u);
  REPLY->ccr = SCB_CCR;
  REPLY->status = A_READY;
  amp_barrier();
  MB_TRIGGER(C4_BASE) = DOORBELL;
  for (;;)
    {
      __asm__ volatile ("cpsid i" ::: "memory");
      if (!pending) __asm__ volatile ("dsb sy; wfi" ::: "memory");
      __asm__ volatile ("cpsie i; isb" ::: "memory");
      if (pending)
        {
          pending = 0;
          execute_request();
        }
    }
}
