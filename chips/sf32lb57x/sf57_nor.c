/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/fs/fs.h>
#include <nuttx/cache.h>
#include <nuttx/mtd/mtd.h>
#include <nuttx/mutex.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <string.h>
#include <syslog.h>
#include "arm_internal.h"

#define MPI2_REG(off)   (0x50042000u + (off))
#define MPI2_CR         MPI2_REG(0x00)
#define MPI2_DR         MPI2_REG(0x04)
#define MPI2_SR         MPI2_REG(0x10)
#define MPI2_SCR        MPI2_REG(0x14)
#define MPI2_COMMAND    MPI2_REG(0x18)
#define MPI2_ADDRESS    MPI2_REG(0x1c)
#define MPI2_LENGTH     MPI2_REG(0x24)
#define MPI2_FORMAT     MPI2_REG(0x28)
#define MPI2_FIFO       MPI2_REG(0x54)
#define MPI_AHBDIS      (1u << 25)
#define MPI_DONE        1u
#define MPI_ERRORS      0x36u
#define MPI_W1C         (MPI_ERRORS | MPI_DONE)
#define MPI_FIFO_CLEAR  0x101u
#define SPI_COMMAND     1u
#define SPI_ADDR24      ((2u << 6) | (1u << 3))
#define SPI_DATA        (1u << 18)
#define SPI_WRITE       (1u << 21)
#define NOR_WREN        0x06u
#define NOR_RDSR        0x05u
#define NOR_RDID        0x9fu
#define NOR_PROGRAM     0x02u
#define NOR_QUAD_PROGRAM 0x32u
#define NOR_RDSR2       0x35u
#define NOR_VOLATILE_SR 0x50u
#define NOR_WRSR2       0x31u
#define NOR_ERASE_4K    0x20u
#define NOR_WIP         1u
#define NOR_WEL         2u
#define NOR_PAGE_SIZE   256u
#define NOR_SECTOR_SIZE 4096u
#define MPI_FIFO_BYTES  64u
#define SRAM_CODE       __attribute__((section(".ramfunc"), noinline, noclone))
#define REG32(addr)     (*(volatile uint32_t *)(addr))

struct sf57_nor_part
{
  struct mtd_dev_s dev;
  uintptr_t base;
  size_t bytes;
};

static bool g_quad;
static mutex_t g_nor_lock = NXMUTEX_INITIALIZER;

/* The chip cannot fetch any instructions from MPI2 while the NOR is busy.
 * Keep the whole command, status checks and timeout recovery in SRAM.
 */
static SRAM_CODE int mpi_command(uint32_t command, uint32_t format,
                                 uint32_t address, size_t count)
{
  unsigned int retries = 100000;
  uint32_t status;

  REG32(MPI2_SCR) = MPI_W1C;
  REG32(MPI2_FORMAT) = SPI_COMMAND | format;
  REG32(MPI2_ADDRESS) = address;
  REG32(MPI2_LENGTH) = count ? count - 1 : 0;
  REG32(MPI2_COMMAND) = command;
  do
    {
      status = REG32(MPI2_SR);
      if (status & MPI_ERRORS)
        {
          REG32(MPI2_SCR) = MPI_W1C;
          return -EIO;
        }

      if (status & MPI_DONE)
        {
          REG32(MPI2_SCR) = MPI_DONE;
          return OK;
        }
    }
  while (--retries);

  return -ETIMEDOUT;
}

static SRAM_CODE int nor_wait(void)
{
  unsigned int retries = 500000;

  do
    {
      int ret = mpi_command(NOR_RDSR, SPI_DATA, 0, 1);
      if (ret != OK)
        {
          return ret;
        }

      if ((REG32(MPI2_DR) & NOR_WIP) == 0)
        {
          return OK;
        }
    }
  while (--retries);

  return -ETIMEDOUT;
}

static SRAM_CODE noreturn_function void nor_reset(void)
{
  /* When the flash state is unknown, returning to XIP may fetch corrupt
   * instructions. A system reset returns control to the ROM.
   */
  REG32(0xe000ed0cu) = 0x05fa0004u;
  __asm__ volatile ("dsb sy" ::: "memory");
  for (;;)
    {
      __asm__ volatile ("wfe");
    }
}

static inline __attribute__((always_inline)) void nor_exclude_xip(void)
{
  REG32(MPI2_CR) |= MPI_AHBDIS;
  __asm__ volatile ("dsb sy" ::: "memory");
}

static inline __attribute__((always_inline)) void nor_allow_xip(void)
{
  REG32(MPI2_CR) &= ~MPI_AHBDIS;
  __asm__ volatile ("dsb sy; isb" ::: "memory");
}

#ifdef CONFIG_SF57_CPUFREQ
/* Access the serial status protocol entirely from SRAM during XIP changes. */
static SRAM_CODE int read_register(uint32_t command, uint32_t bytes,
                                    uint32_t *result)
{
  int ret = mpi_command(command, SPI_DATA, 0, bytes);
  if (ret == OK)
    {
      *result = REG32(MPI2_DR);
    }
  return ret;
}

SRAM_CODE int sf57_nor_bus_clock(void)
{
  const uint32_t csr_reg = 0x50000020u;
  uint32_t old_clock = REG32(csr_reg);
  uint32_t old_div = REG32(MPI2_REG(0x0c));
  uint32_t old_sample = REG32(MPI2_REG(0x58));
  uint32_t id = 0;
  uint32_t sr2 = 0;
  int ret = OK;

  nor_exclude_xip();
  REG32(MPI2_FIFO) = MPI_FIFO_CLEAR;
  ret = read_register(NOR_RDID, 3, &id);
  if (ret < 0 || (id & 0xffffff) != 0x182085)
    {
      nor_allow_xip();
      return -ENODEV;
    }

  /* PY25Q128HA status-2 QE, volatile status enable only. Preserve the
   * protection bits; use the original single-line protocol if unavailable. */
  ret = read_register(NOR_RDSR2, 1, &sr2);
  if (ret == OK && !(sr2 & 2))
    {
      ret = mpi_command(NOR_VOLATILE_SR, 0, 0, 0);
      if (ret == OK)
        {
          REG32(MPI2_DR) = (sr2 & 0xff) | 2;
          ret = mpi_command(NOR_WRSR2, SPI_DATA | SPI_WRITE, 0, 1);
          if (nor_wait() < 0)
            {
              nor_reset();
            }
        }
      if (ret == OK) ret = read_register(NOR_RDSR2, 1, &sr2);
    }

  bool quad = ret == OK && (sr2 & 2);
  REG32(MPI2_REG(0x0c)) = 3;       /* DLL2 / 3 = 96 MHz */
  REG32(MPI2_REG(0x58)) = old_sample | (1u << 16);
  REG32(csr_reg) = (old_clock & ~(3u << 6)) | (2u << 6);
  __asm__ volatile ("dsb sy");
  id = 0;
  ret = read_register(NOR_RDID, 3, &id);
  if (ret < 0 || (id & 0xffffff) != 0x182085)
    {
      REG32(csr_reg) = old_clock;
      REG32(MPI2_REG(0x0c)) = old_div;
      REG32(MPI2_REG(0x58)) = old_sample;
      nor_allow_xip();
      return -EIO;
    }

  if (quad)
    {
      REG32(MPI2_REG(0x44)) = 0xff;   /* 1-4-4, mode byte, 4 dummy clocks */
      REG32(MPI2_REG(0x48)) = (3u << 18) | (4u << 13) | (3u << 8) |
                              (2u << 6) | (3u << 3) | 1u;
      REG32(MPI2_REG(0x40)) = (REG32(MPI2_REG(0x40)) & ~0xffu) | 0xebu;
    }
  g_quad = quad;
  nor_allow_xip();
  return OK;
}
#endif

static SRAM_CODE int nor_read_id(uint32_t *id)
{
  int ret = OK;

  nor_exclude_xip();
  ret = mpi_command(NOR_RDID, SPI_DATA, 0, 3);
  if (ret == OK)
    {
      *id = REG32(MPI2_DR) & 0x00ffffff;
    }

  nor_allow_xip();
  return ret;
}

static SRAM_CODE int nor_mutate_locked(uint32_t address,
                                      const uint32_t *words)
{
  unsigned int i;
  int ret = OK;
  int waitret;

  if (nor_wait() != OK)
    {
      nor_reset();
    }

  ret = mpi_command(NOR_WREN, 0, 0, 0);
  if (ret != OK)
    {
      return ret;
    }

  ret = mpi_command(NOR_RDSR, SPI_DATA, 0, 1);
  if (ret != OK || !(REG32(MPI2_DR) & NOR_WEL))
    {
      return ret != OK ? ret : -EACCES;
    }

  if (words)
    {
      /* A complete aligned 256-byte page needs one internal program
       * cycle. Preload the 64-byte FIFO, then replenish it from SRAM. */
      uint32_t format = SPI_COMMAND | SPI_ADDR24 | SPI_WRITE |
                        (g_quad ? 3u << 18 : SPI_DATA);
      unsigned int timeout = 100000;
      REG32(MPI2_FIFO) = MPI_FIFO_CLEAR;
      for (i = 0; i < MPI_FIFO_BYTES / 4; i++)
        {
          REG32(MPI2_DR) = words[i];
        }

      REG32(MPI2_SCR) = MPI_W1C;
      REG32(MPI2_FORMAT) = format;
      REG32(MPI2_ADDRESS) = address;
      REG32(MPI2_LENGTH) = NOR_PAGE_SIZE - 1;
      REG32(MPI2_COMMAND) = g_quad ? NOR_QUAD_PROGRAM : NOR_PROGRAM;
      for (; i < NOR_PAGE_SIZE / 4; i++)
        {
          while (REG32(MPI2_FIFO) & (1u << 9))
            {
              if (--timeout == 0)
                {
                  nor_reset();
                }
            }
          REG32(MPI2_DR) = words[i];
        }
      while (!(REG32(MPI2_SR) & MPI_DONE))
        {
          if (--timeout == 0)
            {
              nor_reset();
            }
        }
      ret = REG32(MPI2_SR) & MPI_ERRORS ? -EIO : OK;
      REG32(MPI2_SCR) = MPI_W1C;
    }
  else
    {
      ret = mpi_command(NOR_ERASE_4K, SPI_ADDR24, address, 0);
    }

  waitret = nor_wait();
  if (waitret != OK)
    {
      nor_reset();
    }

  return ret;
}

static SRAM_CODE int nor_mutate(uint32_t address, const uint32_t *words)
{
  int ret = OK;

  nor_exclude_xip();
  ret = nor_mutate_locked(address, words);
  nor_allow_xip();
  return ret;
}

static inline uint8_t nor_irq_save(void)
{
  uint8_t flags = getprimask();
  __asm__ volatile ("cpsid i" ::: "memory");
  return flags;
}

/* Both addresses are aligned to complete cache lines. The CPU mapping is
 * read-only, so no legitimate dirty lines can exist in this range. */
static inline void nor_invalidate(size_t offset, size_t bytes)
{
#ifdef CONFIG_SF57_NOR_READCACHE
  up_invalidate_dcache(SF57_NOR_BASE + offset,
                       SF57_NOR_BASE + offset + bytes);
#endif
}

static bool nor_bounds(off_t first, size_t count, size_t limit)
{
  return first >= 0 && (uintmax_t)first <= limit &&
         count <= limit - (size_t)first;
}

#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
/* Sample only the masked interval. Convert cycles after restoring PRIMASK.
 * No logging or extra flash access inside the SRAM command sequence.
 */
static struct sf57_nor_stats_s g_nor_stats;

static void nor_record(bool erase, uint32_t cycles, uint32_t hz)
{
  if (cycles == 0 || hz == 0) return;
  uint32_t us = ((uint64_t)cycles * 1000000u + hz - 1) / hz;
  uint32_t *peak = erase ? &g_nor_stats.erase_us : &g_nor_stats.program_us;
  if (us > *peak) *peak = us;
  if (erase) g_nor_stats.erases++;
  else g_nor_stats.programs++;
}

int sf57_nor_stats(struct sf57_nor_stats_s *stats)
{
  if (!stats) return -EINVAL;
  int ret = nxmutex_lock(&g_nor_lock);
  if (ret < 0) return ret;
  *stats = g_nor_stats;
  nxmutex_unlock(&g_nor_lock);
  return 0;
}
#endif

/* Call with g_nor_lock held. A NULL page requests one sector erase. */

static int nor_update(uint32_t offset, const uint32_t *page)
{
  uint8_t flags;
  int ret;
#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
  uint32_t hz = sf57_hclk_hz();
  uint32_t start;
  uint32_t cycles;
#endif

  flags = nor_irq_save();
#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
  start = REG32(0xe0001004u); /* DWT_CYCCNT */
#endif
  ret = nor_mutate(offset, page);
  nor_invalidate(offset, page ? NOR_PAGE_SIZE : NOR_SECTOR_SIZE);
#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
  cycles = REG32(0xe0001004u) - start;
#endif
  setprimask(flags);
#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
  nor_record(page == NULL, cycles, hz);
#endif
  return ret;
}

static int nor_erase(struct mtd_dev_s *dev, off_t first, size_t count)
{
  struct sf57_nor_part *part = (struct sf57_nor_part *)dev;
  unsigned int offset;
  size_t i;
  int ret = OK;

  if (!nor_bounds(first, count, part->bytes / NOR_SECTOR_SIZE))
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_nor_lock);
  if (ret < 0)
    {
      return ret;
    }

  offset = part->base - SF57_NOR_BASE + (size_t)first * NOR_SECTOR_SIZE;
  for (i = 0; i < count; i++, offset += NOR_SECTOR_SIZE)
    {
      ret = nor_update(offset, NULL);
      if (ret < 0)
        {
          break;
        }
    }

  nxmutex_unlock(&g_nor_lock);
  return ret;
}

static ssize_t nor_read(struct mtd_dev_s *dev, off_t first, size_t count,
                        uint8_t *buffer)
{
  struct sf57_nor_part *part = (struct sf57_nor_part *)dev;
  int ret = OK;

  if (!nor_bounds(first, count, part->bytes))
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_nor_lock);
  if (ret < 0)
    {
      return ret;
    }

  memcpy(buffer, (const void *)(part->base + (size_t)first), count);
  nxmutex_unlock(&g_nor_lock);
  return count;
}

static ssize_t nor_bread(struct mtd_dev_s *dev, off_t first, size_t count,
                         uint8_t *buffer)
{
  struct sf57_nor_part *part = (struct sf57_nor_part *)dev;
  ssize_t ret;

  if (!nor_bounds(first, count, part->bytes / NOR_PAGE_SIZE))
    {
      return -EINVAL;
    }

  ret = nor_read(dev, first * NOR_PAGE_SIZE, count * NOR_PAGE_SIZE, buffer);
  return ret < 0 ? ret : (ssize_t)count;
}

static ssize_t nor_bwrite(struct mtd_dev_s *dev, off_t first, size_t count,
                          const uint8_t *buffer)
{
  struct sf57_nor_part *part = (struct sf57_nor_part *)dev;
  size_t offset;
  size_t left;
  uint32_t data[NOR_PAGE_SIZE / sizeof(uint32_t)];
  int ret = OK;

  if (!nor_bounds(first, count, part->bytes / NOR_PAGE_SIZE))
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_nor_lock);
  if (ret < 0)
    {
      return ret;
    }

  offset = part->base - SF57_NOR_BASE + first * NOR_PAGE_SIZE;
  for (left = count * NOR_PAGE_SIZE; left > 0; left -= sizeof(data))
    {
      /* Copy while XIP is available. The caller can supply a flash buffer. */
      memcpy(data, buffer, sizeof(data));
      ret = nor_update(offset, data);

      if (ret < 0 || memcmp((const void *)(SF57_NOR_BASE + offset),
                            data, sizeof(data)) != 0)
        {
          ret = ret < 0 ? ret : -EIO;
          break;
        }

      offset += sizeof(data);
      buffer += sizeof(data);
    }

  nxmutex_unlock(&g_nor_lock);
  return ret < 0 ? ret : (ssize_t)count;
}

static int nor_ioctl(struct mtd_dev_s *dev, int command, unsigned long arg)
{
  struct sf57_nor_part *part = (struct sf57_nor_part *)dev;
  struct mtd_geometry_s *geometry = (struct mtd_geometry_s *)arg;

  switch (command)
    {
      case MTDIOC_GEOMETRY:
        if (!geometry)
          {
            return -EINVAL;
          }

        *geometry = (struct mtd_geometry_s)
          {
            .blocksize = NOR_PAGE_SIZE,
            .erasesize = NOR_SECTOR_SIZE,
            .neraseblocks = part->bytes / NOR_SECTOR_SIZE
          };
        return OK;

      case MTDIOC_ERASESTATE:
        if (!arg)
          {
            return -EINVAL;
          }

        *(uint8_t *)arg = 0xff;
        return OK;

      default:
        return -ENOTTY;
    }
}

static const struct mtd_dev_s g_nor_ops =
{
  .erase = nor_erase, .bread = nor_bread, .bwrite = nor_bwrite,
  .read = nor_read, .ioctl = nor_ioctl, .name = "sf57-nor"
};

static struct sf57_nor_part g_data =
{
  .base = SF57_FS_BASE, .bytes = SF57_FS_SIZE
};

#ifdef CONFIG_SF57_MEMSPEED
static struct sf57_nor_part g_scratch =
{
  .base = SF57_BENCH_BASE, .bytes = SF57_BENCH_SIZE
};

struct mtd_dev_s *sf57_benchmark_mtd(void)
{
  return g_scratch.dev.bwrite ? &g_scratch.dev : NULL;
}
#endif

int sf57_nor_register(const char *path)
{
  uint32_t jedec = 0;
  uint8_t flags = nor_irq_save();
  int ret = nor_read_id(&jedec);
  setprimask(flags);
  if (ret < 0)
    {
      return ret;
    }

  if (((jedec >> 16) != 0x18) || ((jedec & 0xff) == 0) ||
      ((jedec & 0xff) == 0xff))
    {
      syslog(LOG_ERR, "SF57 NOR: unsupported JEDEC id %06lx\n",
             (unsigned long)jedec);
      return -ENODEV;
    }

  syslog(LOG_INFO, "SF57 NOR: JEDEC id %06lx, data partition %u bytes\n",
         (unsigned long)jedec, SF57_FS_SIZE);
  g_data.dev = g_nor_ops;
#ifdef CONFIG_SF57_MEMSPEED
  g_scratch.dev = g_nor_ops;
#endif
  return register_mtddriver(path, &g_data.dev, 0660, NULL);
}

/* Inspect one erase block before formatting a new volume. Existing
 * or unknown contents are left untouched. */
int sf57_nor_is_blank(bool *blank)
{
  uint8_t sample[256];
  size_t offset;
  int ret;
  if (!blank) return -EINVAL;
  ret = nxmutex_lock(&g_nor_lock);
  if (ret < 0) return ret;
  *blank = true;
  for (offset = 0; offset < g_data.bytes; offset += sizeof(sample))
    {
      size_t count = g_data.bytes - offset;
      if (count > sizeof(sample)) count = sizeof(sample);
      /* Use the mapped XIP window while holding the NOR lock. Calling
       * nor_read() here would try to acquire the same non-recursive lock. */
      memcpy(sample, (const void *)(SF57_FS_BASE + offset), count);
      for (size_t i = 0; i < count; i++)
        if (sample[i] != 0xff)
          {
            *blank = false;
            goto done;
          }
    }
  ret = OK;
done:
  nxmutex_unlock(&g_nor_lock);
  return ret;
}
