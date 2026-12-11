/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/kmalloc.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/perf.h>
#include <errno.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#define MPI_REG(offset)   (0x50041000u + (offset))
#define MPI_CR            MPI_REG(0x00)
#define MPI_DR            MPI_REG(0x04)
#define MPI_DCR           MPI_REG(0x08)
#define MPI_PSCLR         MPI_REG(0x0c)
#define MPI_SR            MPI_REG(0x10)
#define MPI_SCR           MPI_REG(0x14)
#define MPI_CMDR1         MPI_REG(0x18)
#define MPI_AR1           MPI_REG(0x1c)
#define MPI_ABR1          MPI_REG(0x20)
#define MPI_DLR1          MPI_REG(0x24)
#define MPI_CCR1          MPI_REG(0x28)
#define MPI_HRABR         MPI_REG(0x44)
#define MPI_HRCCR         MPI_REG(0x48)
#define MPI_HWCCR         MPI_REG(0x50)
#define MPI_FIFOCR        MPI_REG(0x54)
#define MPI_MISCR         MPI_REG(0x58)
#define MPI_CIR           MPI_REG(0x80)
#define MPI_TIMR          MPI_REG(0x8c)
#define MPI_CALCR         MPI_REG(0x5c)
#define MPI_CALRR         MPI_REG(0x60)
#define MPI_WDTR          MPI_REG(0x90)
#define MPI_ENABLE        (1u | (1u << 21))
#define MPI_FIFO_CLEAR    0x101u
#define MPI_DONE          1u

#define PMUC_LDO          0x500ca060u
#define PMUC_LDO_ENABLE   1u
#define PMUC_LDO_DISCHARGE (1u << 2)
#define PMUC_LDO_READY    (1u << 7)
#define HPSYS_IDR         0x5000b004u
#define HYPER_CMD         (7u | (7u << 3) | (3u << 6) | (7u << 8) | (7u << 18))
#define HYPER_WRITE_REG   0x60u
#define HYPER_CR0_ADDR    0x10000u
#define HYPER_CR0_DATA    0xe48fu

static int g_psram_status;
static size_t g_verified;
static bool g_fast_ram;

#ifdef CONFIG_SF57_CPUFREQ
static int calibrate_taps(uint32_t *taps)
{
  const uint32_t sample = 1u << 16;
  int first_zero = -1;
  int ret = -EIO;
  putreg32(1u << 31, MPI_CALCR);
  for (int n = 0; n < 128; n++)
    {
      bool want_high = first_zero >= 0;
      putreg32((uint32_t)n << 8, MPI_MISCR);
      /* The CPU is still on HXT48. Let the delay chain settle for 10 us. */
      uint32_t start = getreg32(0xe0001004u);
      while ((uint32_t)(getreg32(0xe0001004u) - start) < 480u) {}
      unsigned int stable = 0;
      for (; stable < 5; stable++)
        {
          if (((getreg32(MPI_CALRR) & sample) != 0) != want_high) break;
        }
      if (stable != 5) continue;
      if (first_zero < 0)
        {
          first_zero = n;
        }
      else
        {
          unsigned int midpoint = (n - first_zero) / 2;
          if (midpoint >= 5)
            {
              *taps = ((midpoint - 5u) << 8) | midpoint;
              ret = OK;
            }
          break;
        }
    }
  putreg32(1u << 30, MPI_CALCR);
  return ret;
}
#endif

static int hyper_init(bool fast)
{
  unsigned int retry;
  unsigned int pin;
  uint32_t mode;
  uint32_t taps = 0x1f1f;

  /* Package 1c uses x8 HyperBus pad map 2. The device receives half
   * the selected MPI clock: 24 MHz on the crystal or 144 MHz on DLL2. */
  if (((getreg32(HPSYS_IDR) >> 8) & 0xff) != 0x1c)
    {
      return -ENODEV;
    }

  modifyreg32(PMUC_LDO, PMUC_LDO_DISCHARGE, PMUC_LDO_ENABLE);
  for (retry = 480000; !(getreg32(PMUC_LDO) & PMUC_LDO_READY); )
    {
      if (--retry == 0)
        {
          return -ETIMEDOUT;
        }
    }

  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(1u << 1, SF57_RCC + 0x14);
  for (pin = 1; pin <= 12; pin++)
    {
      if (pin == 6)
        {
          continue;
        }

      mode = pin == 12 ? 2 : 1;
      if (pin != 5 && pin != 7)
        {
          mode |= 1u << 8; /* Enable pulldown on DQ and RWDS. */
        }

      mode |= (1u << 10) | (1u << 13);
      modifyreg32(0x50003000u + 4 * pin, 0x67ff, mode);
    }

  modifyreg32(SF57_RCC_CSR, 3u << 4, fast ? 2u << 4 : 0);
  putreg32(0, MPI_CR);
  putreg32(1, MPI_PSCLR);
  putreg32(0xff, MPI_TIMR);
  putreg32(0x50005000, MPI_CIR);
  putreg32(0xff, MPI_HRABR);

  /* HyperBus protocol, 1 KiB rows, CS low for 6 to 180 cycles,
   * and a three-cycle recovery period. */
  putreg32(7u | (2u << 4) | (180u << 6) | (6u << 18) | (3u << 26),
           MPI_DCR);
#ifdef CONFIG_SF57_CPUFREQ
  if (fast)
    {
      putreg32(1u << 21, MPI_CR);
      if (calibrate_taps(&taps) != OK) return -EIO;
      putreg32(7u | (2u << 4) | (1140u << 6) | (6u << 18) |
               (5u << 22) | (17u << 26), MPI_DCR);
    }
#endif
  putreg32(taps, MPI_MISCR);
  putreg32(MPI_ENABLE, MPI_CR);
  putreg32(MPI_FIFO_CLEAR, MPI_FIFOCR);
  putreg32(0, MPI_ABR1);
  putreg32(1, MPI_DLR1);       /* CR0 uses a two-byte transfer. */
  putreg32(HYPER_CMD | (1u << 21), MPI_CCR1);
  putreg32(fast ? 0x148fu : HYPER_CR0_DATA, MPI_DR); /* Three cycles, 128-byte burst. */
  putreg32(HYPER_CR0_ADDR, MPI_AR1);
  putreg32(MPI_DONE, MPI_SCR);
  putreg32(HYPER_WRITE_REG, MPI_CMDR1);
  for (retry = 100000; !(getreg32(MPI_SR) & MPI_DONE); )
    {
      if (--retry == 0)
        {
          return -ETIMEDOUT;
        }
    }

  putreg32(MPI_DONE, MPI_SCR);
  putreg32(HYPER_CMD | ((fast ? 5u : 2u) << 13), MPI_HRCCR);
  putreg32(HYPER_CMD | ((fast ? 5u : 2u) << 13), MPI_HWCCR);
  putreg32(0xffff, MPI_WDTR);
  return OK;
}

/* This bank is unused until the test succeeds. Each fill completes before
 * readback, so overlapping addresses anywhere in the bank are detected. */
static int ram_test(size_t *tested)
{
  volatile uint32_t *ram = (volatile uint32_t *)SF57_PSRAM_BASE;
  unsigned int i;

  /* Check data bits and address decode across the 16 MiB device. */
  for (i = 0; i < 32; i++)
    {
      uint32_t one = 1u << i;
      ram[0] = one;
      if (ram[0] != one) return -EIO;
      ram[0] = ~one;
      if (ram[0] != ~one) return -EIO;
    }

#ifdef CONFIG_SF57_PSRAM_FULL_TEST
  {
    const unsigned int words = SF57_PSRAM_SIZE / sizeof(*ram);
    for (unsigned int pass = 0; pass < 2; pass++)
      {
        uint32_t mask = pass ? 0x5a5a5a5au : 0xa5a5a5a5u;
        for (i = 0; i < words; i++) ram[i] = i ^ mask;
        __asm__ volatile ("dsb sy" ::: "memory");
        for (i = 0; i < words; i++)
          if (ram[i] != (i ^ mask)) return -EIO;
      }
    *tested = SF57_PSRAM_SIZE;
  }
#else
  {
    enum { ADDRESS_LINES = 22, SAMPLE_WORDS = 1024 };
    uint32_t expected[ADDRESS_LINES];
    ram[0] = 0x57a55a3cu;
    for (i = 0; i < ADDRESS_LINES; i++)
      {
        expected[i] = 0xac000000u | i;
        ram[1u << i] = expected[i];
      }
    __asm__ volatile ("dsb sy" ::: "memory");
    if (ram[0] != 0x57a55a3cu) return -EIO;
    for (i = 0; i < ADDRESS_LINES; i++)
      if (ram[1u << i] != expected[i]) return -EIO;

    const unsigned int total_words = SF57_PSRAM_SIZE / sizeof(*ram);
    const unsigned int stride = total_words / SAMPLE_WORDS;
    for (i = 0; i < SAMPLE_WORDS; i++)
      ram[i * stride] = (i * 0x9e3779b9u) ^ 0x57a55a3cu;
    __asm__ volatile ("dsb sy" ::: "memory");
    for (i = 0; i < SAMPLE_WORDS; i++)
      if (ram[i * stride] != ((i * 0x9e3779b9u) ^ 0x57a55a3cu))
        return -EIO;

    *tested = (ADDRESS_LINES + SAMPLE_WORDS + 1u) * sizeof(*ram);
  }
#endif
  return OK;
}

void arm_addregion(void)
{
  bool fast = false;
#ifdef CONFIG_SF57_CPUFREQ
  fast = sf57_fast_bus();
#endif
  g_psram_status = hyper_init(fast);
  if (g_psram_status == OK)
    {
      g_psram_status = ram_test(&g_verified);
    }

  if (g_psram_status != OK && fast)
    {
      fast = false;
      g_psram_status = hyper_init(false);
      if (g_psram_status == OK) g_psram_status = ram_test(&g_verified);
    }
  if (g_psram_status == OK)
    {
      g_fast_ram = fast;
#ifdef CONFIG_SF57_PSRAM_WRITEBACK
      sf57_psram_enable_writeback();
#endif
      kumm_addregion((void *)SF57_PSRAM_BASE, SF57_PSRAM_SIZE);
    }
}

int sf57_psram_result(size_t *bytes)
{
  *bytes = g_verified;
  return g_psram_status;
}

bool sf57_psram_fast(void)
{
  return g_fast_ram;
}
