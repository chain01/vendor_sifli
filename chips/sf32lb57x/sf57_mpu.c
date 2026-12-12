/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <stdio.h>
#include <nuttx/cache.h>
#include <arch/board/sf57_layout.h>
#include "arm_internal.h"
#include "mpu.h"

/* Mapped NOR is read-only to the CPU. The indirect-write driver invalidates
 * changed data lines. PSRAM changes policy after the physical boot test. */
static unsigned int g_psram_region;
static const struct mpu_region_s g_regions[] =
{
  { SF57_NOR_BASE, SF57_APP_BASE - SF57_NOR_BASE,
    MPU_RBAR_AP_RORO, MPU_RLAR_NONCACHEABLE },
  { SF57_APP_BASE, SF57_APP_LIMIT, MPU_RBAR_AP_RORO, MPU_RLAR_WRITE_BACK },
  { SF57_APP_BASE + SF57_APP_LIMIT,
    SF57_NOR_BASE + SF57_NOR_SIZE - SF57_APP_BASE - SF57_APP_LIMIT,
    MPU_RBAR_AP_RORO | MPU_RBAR_XN,
#ifdef CONFIG_SF57_NOR_READCACHE
    MPU_RLAR_WRITE_BACK },
#else
    MPU_RLAR_NONCACHEABLE },
#endif
  { SF57_SRAM_BASE, 0x80000, MPU_RBAR_AP_RWRW, MPU_RLAR_NONCACHEABLE },
#ifdef CONFIG_SF57_BLUETOOTH
  /* LCPU patch, RF DMA scratch, ROM config and receive queue. */
  { 0x20400000, 0x18000, MPU_RBAR_AP_RWRW | MPU_RBAR_XN,
    MPU_RLAR_NONCACHEABLE },
#endif
  { 0x40000000, 0x20000000, MPU_RBAR_AP_RWRW | MPU_RBAR_XN, MPU_RLAR_DEVICE }
};

void sf57_memory_protection(void)
{
  up_disable_dcache();
  up_disable_icache();
  mpu_reset();
  mpu_initialize(g_regions, sizeof(g_regions) / sizeof(g_regions[0]), false, true);
  g_psram_region = mpu_configure_region(SF57_PSRAM_BASE, SF57_PSRAM_SIZE,
                                        MPU_RBAR_AP_RWRW | MPU_RBAR_XN,
                                        MPU_RLAR_NONCACHEABLE);
  up_enable_icache();
  up_enable_dcache();
}

#ifdef CONFIG_SF57_PSRAM_WRITEBACK
void sf57_psram_enable_writeback(void)
{
  /* One-way transition during boot, before allocating the first block.
   * No CPU lines for this range can be dirty under its previous policy. */
  irqstate_t flags = up_irq_save();
  UP_DSB();
  mpu_modify_region(g_psram_region, SF57_PSRAM_BASE, SF57_PSRAM_SIZE,
                    MPU_RBAR_AP_RWRW | MPU_RBAR_XN, MPU_RLAR_WRITE_BACK);
  UP_DSB();
  UP_ISB();
  up_irq_restore(flags);
}
#endif

#ifdef CONFIG_SF57_MEMSPEED
/* Read the live MPU entry rather than inferring memory attributes from
 * the global cache-enable bits. Preserve the selected region. */
void sf57_print_memory_map(uintptr_t ram, uintptr_t xip, uintptr_t raw)
{
  uintptr_t addresses[] = {ram, xip, raw};
  const char *names[] = {"psram", "nor_xip", "nor_data"};
  for (unsigned int p = 0; p < 3; p++)
    {
      irqstate_t flags = up_irq_save();
      uint32_t saved = getreg32(MPU_RNR);
      uint32_t attr = 0;
      uint32_t rbar = 0;
      uint32_t rlar = 0;
      unsigned int i;
      unsigned int nr = (getreg32(MPU_TYPE) >> 8) & 0xff;
      for (i = 0; i < nr; i++)
        {
          putreg32(i, MPU_RNR);
          rbar = getreg32(MPU_RBAR);
          rlar = getreg32(MPU_RLAR);
          if ((rlar & 1) && addresses[p] >= (rbar & MPU_RBAR_BASE_MASK) &&
              addresses[p] <= ((rlar & MPU_RLAR_LIMIT_MASK) | 31u))
            {
              unsigned int idx = (rlar & MPU_RLAR_INDX_MASK) >> MPU_RLAR_INDX_SHIFT;
              attr = (getreg32(MPU_MAIR(idx)) >> (8 * (idx % 4))) & 0xff;
              break;
            }
        }
      putreg32(saved, MPU_RNR);
      up_irq_restore(flags);
      printf("MPU %s region=%u rbar=%08lx rlar=%08lx attr=%02lx\n",
             names[p], i, (unsigned long)rbar, (unsigned long)rlar,
             (unsigned long)attr);
    }
}
#endif
