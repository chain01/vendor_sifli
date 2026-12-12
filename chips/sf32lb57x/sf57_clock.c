/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/mutex.h>
#include <arch/chip/perf.h>
#ifdef CONFIG_SF57_TIMER
#  include <arch/chip/sf57_timer.h>
#endif
#include <errno.h>
#include "arm_internal.h"
#include "sf57_regs.h"

#define RCC_DLL1        (SF57_RCC + 0x2c)
#define RCC_DLL2        (SF57_RCC + 0x30)
#define DLL_ENABLE      1u
#define DLL_STAGE       (15u << 2)
#define DLL_IN_DIV2     (1u << 13)
#define DLL_OUT_DIV2    (1u << 14)
#define DLL_READY       (1u << 31)
#define SYSTICK_XTAL    (3u << 13)
#define EFUSE_BASE      0x5000c000u
#define PMU_HP_VOUT     0x500ca090u
#define PMU_BUCK_VOUT   0x500ca098u
#define HP_SYSCR        0x5000b010u
#define HP_ULPMCR       0x5000b01cu
#define HP_ANAU         0x5000b044u
#define DEMCR           0xe000edfcu
#define DWT_CONTROL     0xe0001000u
#define DWT_CYCLES      0xe0001004u

static uint32_t dll_hz(uintptr_t reg)
{
  uint32_t value = getreg32(reg);
  if (!(value & DLL_ENABLE)) return 0;
  uint32_t hz = (1u + ((value & DLL_STAGE) >> 2)) * 24000000u;
  return value & DLL_OUT_DIV2 ? hz / 2 : hz;
}

uint32_t sf57_hclk_hz(void)
{
  uint32_t source = getreg32(SF57_RCC_CSR) & 3;
  uint32_t div = getreg32(SF57_RCC_CFGR) & 255;
  uint32_t hz = source == 3 ? dll_hz(RCC_DLL1) : SF57_XTAL_HZ;
  return hz / (div ? div : 1);
}

uint32_t sf57_mpi_hz(unsigned int port)
{
  uintptr_t base = port == 1 ? 0x50041000u : 0x50042000u;
  uint32_t sel = (getreg32(SF57_RCC_CSR) >> (port == 1 ? 4 : 6)) & 3;
  uint32_t hz = SF57_XTAL_HZ;
  if (sel == 2)
    {
      hz = dll_hz(RCC_DLL2);
    }
  else if (sel == 1 || (sel == 0 && (getreg32(SF57_RCC_CSR) & 3) == 3))
    {
      hz = dll_hz(RCC_DLL1);
    }
  uint32_t div = getreg32(base + 0x0c) & 255;
  return hz / (div ? div : 1) / (port == 1 ? 2 : 1);
}

void sf57_tick_clock(void)
{
  /* SysTick REFCLK = HXT48 / 48. The reference and the UART oscillator
   * are independent of HCLK and run across all frequency changes. */
  modifyreg32(SF57_RCC_CSR, SYSTICK_XTAL, SYSTICK_XTAL);
  modifyreg32(SF57_RCC_CFGR, 63u << 16, 48u << 16);
}

#ifdef CONFIG_SF57_CPUFREQ
#include <nuttx/cpufreq.h>
#include <nuttx/devfreq.h>

static const uint32_t g_rates[] =
{
  48000, 96000, 144000, 192000, 240000, DEVFREQ_ENTRY_END
};

static struct qos_request_s *g_request;
static mutex_t g_request_lock = NXMUTEX_INITIALIZER;
static mutex_t g_experiment_lock = NXMUTEX_INITIALIZER;
static uint8_t g_low_trim = 11;
static uint8_t g_high_trim = 14;
static bool g_bus_ready;
static bool g_registered;

int sf57_perf_lock(void)
{
  return nxmutex_lock(&g_experiment_lock);
}

void sf57_perf_unlock(void)
{
  nxmutex_unlock(&g_experiment_lock);
}

/* Clock and voltage programming always takes place on the 48 MHz crystal.
 * CYCCNT counts HCLK cycles, including while interrupts are masked. */
static void xtal_delay(unsigned int us)
{
  uint32_t start = getreg32(DWT_CYCLES);
  while ((uint32_t)(getreg32(DWT_CYCLES) - start) < us * 48u)
    {
    }
}

static void read_trim(void)
{
  /* Only use the read command for ATE bank 1. ROM may have already read
   * this bank. Use the same fixed fallback values as the 57x reference. */
  putreg32(1u << 11, SF57_RCC_ESR1);
  putreg32(1, EFUSE_BASE + 8);
  putreg32(1u << 2, EFUSE_BASE);
  putreg32((1u << 2) | 1u, EFUSE_BASE);
  for (unsigned int n = 0; n < 200000; n++)
    {
      if (getreg32(EFUSE_BASE + 8) & 1)
        {
          uint8_t lo = (getreg32(EFUSE_BASE + 0x50) >> 4) & 15;
          uint8_t hi = (getreg32(EFUSE_BASE + 0x5c) >> 12) & 15;
          putreg32(1, EFUSE_BASE + 8);
          if (lo && hi && hi >= lo)
            {
              g_low_trim = lo;
              g_high_trim = hi;
            }
          return;
        }
    }
}

static int enable_dll(uintptr_t reg, uint32_t hz)
{
  uint32_t stage = (hz / 24000000u - 1u) << 2;
  modifyreg32(HP_ANAU, 0, 1);
  modifyreg32(reg, DLL_ENABLE, 0);
  modifyreg32(reg, DLL_STAGE | DLL_OUT_DIV2,
              stage | DLL_ENABLE | DLL_IN_DIV2);
  xtal_delay(10);
  for (unsigned int n = 0; n < 20000; n++)
    {
      if (getreg32(reg) & DLL_READY) return OK;
    }
  return -ETIMEDOUT;
}

static void set_voltage(bool high)
{
  modifyreg32(PMU_BUCK_VOUT, 15, high ? 15 : 13);
  modifyreg32(PMU_HP_VOUT, 15, high ? g_high_trim : g_low_trim);
  modifyreg32(HP_SYSCR, 1, 0);  /* S-mode rail selection */
  xtal_delay(250);
  putreg32(0x00130213, HP_ULPMCR);
}

static int change_hclk(uint32_t hz)
{
  uint32_t old = sf57_hclk_hz();
  if (hz == old)
    {
      return OK;
    }
  irqstate_t flags = enter_critical_section();
#ifdef CONFIG_SF57_TIMER
  if (sf57_timer_pclk_busy())
    {
      leave_critical_section(flags);
      return -EBUSY;
    }
#endif
  modifyreg32(SF57_RCC_CSR, 3, SF57_SYSCLK_HXT48);
  __asm__ volatile ("dsb sy; isb" ::: "memory");
  /* PCLK1 is <=120 MHz. MPI1/2 and SysTick have independent parents. */
  modifyreg32(SF57_RCC_CFGR, 0x77ff, 1u | (1u << 8) | (6u << 12));
  set_voltage(hz > 144000000u);
  int ret = OK;
  if (hz > SF57_XTAL_HZ)
    {
      ret = enable_dll(RCC_DLL1, hz);
      if (ret == OK)
        {
          modifyreg32(SF57_RCC_CSR, 3, 3);
        }
      else if (old > SF57_XTAL_HZ)
        {
          set_voltage(old > 144000000u);
          if (enable_dll(RCC_DLL1, old) == OK)
            {
              modifyreg32(SF57_RCC_CSR, 3, 3);
            }
        }
    }
  else
    {
      modifyreg32(RCC_DLL1, DLL_ENABLE, 0);
    }
  __asm__ volatile ("dsb sy; isb" ::: "memory");
  leave_critical_section(flags);
  return ret;
}

static int prepare_clock_tree(void)
{
  modifyreg32(DEMCR, 0, 1u << 24);
  putreg32(0xc5acce55u, 0xe0000fb0u);
  modifyreg32(DWT_CONTROL, 0, 1);
  uint32_t count = getreg32(DWT_CYCLES);
  __asm__ volatile ("nop; nop; nop; nop; nop");
  if (getreg32(DWT_CYCLES) == count) return -ENODEV;
  /* The custom stage 2 leaves the crystal-to-DLL analog output off.
   * Keep the crystal requested for both UART and the DLL reference. */
  modifyreg32(0x500c0008u, 0, 1u << 1);
  unsigned int wait = 200000;
  while (!(getreg32(0x500c0008u) & (1u << 31)) && --wait) {}
  if (!wait) return -ETIMEDOUT;
  modifyreg32(0x500ca06cu, 0, 1u << 5);
  xtal_delay(100);
  read_trim();
  set_voltage(false);
  if (enable_dll(RCC_DLL2, 288000000u) != OK) return -ETIMEDOUT;
  /* PSRAM is still unused. MPI2 is executing XIP: change its divider and
   * parent from an SRAM routine which holds off AHB until both are stable. */
  if (sf57_nor_bus_clock() != OK) return -EIO;
  return OK;
}

void sf57_clock_boot(void)
{
  /* A failure leaves the crystal and the ROM NOR protocol available.
   * Report the unavailable high-speed tree when device registration runs. */
  g_bus_ready = prepare_clock_tree() == OK;
}

bool sf57_fast_bus(void)
{
  return g_bus_ready;
}

static const uint32_t *clock_table(struct cpufreq_policy *policy)
{
  return g_rates;
}

static int clock_get(struct cpufreq_policy *policy)
{
  return sf57_hclk_hz() / 1000;
}

static int clock_target(struct cpufreq_policy *policy, unsigned int i)
{
  return change_hclk(g_rates[i] * 1000u);
}

static int clock_pm(struct cpufreq_policy *policy)
{
  /* These operating points retain oscillator and memory clocks in idle. */
  return OK;
}

static struct cpufreq_driver g_driver =
{
  .get_table = clock_table, .get_frequency = clock_get,
  .target_index = clock_target, .suspend = clock_pm, .resume = clock_pm
};

int sf57_request_mhz(unsigned int mhz)
{
  if (!g_registered) return -ENODEV;
  bool found = false;
  uint32_t khz = mhz * 1000u;
  for (unsigned int i = 0; g_rates[i] != DEVFREQ_ENTRY_END; i++)
    {
      if (mhz == g_rates[i] / 1000u) found = true;
    }
  if (!found) return -EINVAL;
  int ret = nxmutex_lock(&g_request_lock);
  if (ret < 0) return ret;
  if (!g_request)
    {
      g_request = cpufreq_qos_add_request(cpufreq_policy_get(), khz, khz);
      ret = g_request ? OK : -ENOMEM;
    }
  else
    {
      ret = cpufreq_qos_update_request(g_request, khz, khz);
    }
  if (ret >= 0 && sf57_hclk_hz() / 1000000u != mhz) ret = -EIO;
  nxmutex_unlock(&g_request_lock);
  return ret;
}

int sf57_cpufreq_register(void)
{
  if (!g_bus_ready)
    {
      return -ENODEV;
    }
#if CONFIG_MM_REGIONS > 1
  /* A fallback RAM bank follows the system source. Keep it at its tested
   * 24 MHz instead of changing HCLK under a live heap. */
  if (!sf57_psram_fast())
    {
      return -EIO;
    }
#endif
  int ret = cpufreq_init(&g_driver);
  if (ret >= 0)
    {
      g_registered = true;
      ret = sf57_request_mhz(CONFIG_SF57_BOOT_MHZ);
    }
  return ret;
}
#endif
