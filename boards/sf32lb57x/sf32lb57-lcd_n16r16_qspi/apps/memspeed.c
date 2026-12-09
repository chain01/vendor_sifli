/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <nuttx/mtd/mtd.h>
#include <nuttx/mutex.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <inttypes.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REG32(a)         (*(volatile uint32_t *)(a))
#define DWT_CTRL         REG32(0xe0001000)
#define DWT_COUNT        REG32(0xe0001004)
#define TRACE_CONTROL    REG32(0xe000edfc)
#define SRAM_WORDS       (32768 / 4)
#define PSRAM_WORDS      (131072 / 4)
#define STREAM_BYTES     (1024 * 1024)
#define SEED             0x9e3779b9u
#define NOR_PAGE         256
#define NOR_SECTOR       4096

static mutex_t g_bench_lock = NXMUTEX_INITIALIZER;

static uint32_t cycles(void)
{
  __asm__ volatile ("dsb sy; isb" ::: "memory");
  return DWT_COUNT;
}

static void record(const char *mem, const char *op, size_t bytes,
                   uint32_t elapsed, unsigned int round)
{
  printf("BENCH %s %s bytes=%lu cycles=%" PRIu32 " hz=%" PRIu32
         " round=%u\n", mem, op, (unsigned long)bytes,
         elapsed, sf57_hclk_hz(), round);
}

/* Volatile forces real CPU loads. The active MPU policy controls caching.
 * Four independent accumulators avoid a single dependency chain. */
static uint32_t stream_read(const volatile uint32_t *buf, size_t words)
{
  uint32_t a = 0, b = 0, c = 0, d = 0;
  for (size_t i = 0; i < words; i += 4)
    {
      a += buf[i];
      b += buf[i + 1];
      c += buf[i + 2];
      d += buf[i + 3];
    }
  return a + b + c + d;
}

static void stream_write(volatile uint32_t *buf, size_t words, uint32_t seed)
{
  for (size_t i = 0; i < words; i += 4)
    {
      buf[i] = seed + i;
      buf[i + 1] = seed + i + 1;
      buf[i + 2] = seed + i + 2;
      buf[i + 3] = seed + i + 3;
    }
}

static int ram_bench(const char *label, volatile uint32_t *buf, size_t words,
                     unsigned int round)
{
  size_t repeats = STREAM_BYTES / (words * 4);
  uint32_t start;
  uint32_t sum = 0;
  uint32_t reference = 0;
  uint32_t seed = SEED + round;
  start = cycles();
  for (size_t j = 0; j < repeats; j++)
    {
      stream_write(buf, words, seed + j);
    }
#ifdef CONFIG_SF57_PSRAM_WRITEBACK
  uintptr_t addr = (uintptr_t)buf;
  if (addr >= SF57_PSRAM_BASE && addr < SF57_PSRAM_BASE + SF57_PSRAM_SIZE)
    {
      up_clean_dcache(addr, addr + words * sizeof(*buf));
    }
#endif
  uint32_t wr = cycles() - start;
#ifdef CONFIG_SF57_PSRAM_WRITEBACK
  if (addr >= SF57_PSRAM_BASE && addr < SF57_PSRAM_BASE + SF57_PSRAM_SIZE)
    {
      up_invalidate_dcache(addr, addr + words * sizeof(*buf));
    }
#endif
  seed += repeats - 1;
  for (size_t i = 0; i < words; i++)
    {
      if (buf[i] != seed + i) return -EIO;
      reference += seed + i;
    }
  start = cycles();
  for (size_t j = 0; j < repeats; j++)
    {
      sum += stream_read(buf, words);
    }
  uint32_t rd = cycles() - start;
  if (sum != reference * repeats) return -EIO;
  record(label, "read", STREAM_BYTES, rd, round);
  record(label, "write", STREAM_BYTES, wr, round);
  return OK;
}

static int run_ram(unsigned int round)
{
  /* Ask the allocator for ownership of a contiguous extent crossing into
   * SRAM1/SRAM2. Do not measure DTCM or write unallocated addresses. */
  const size_t internal_bytes = 192 * 1024;
  void *internal = memalign(32, internal_bytes);
  void *external = memalign(32, 512 * 1024);
  uintptr_t sram = (uintptr_t)internal;
  uintptr_t psram = (uintptr_t)external;
  int ret = -ENOMEM;
  if (!internal || !external) goto done;
  if (sram < 0x20020000u) sram = 0x20020000u;
  if (sram + SRAM_WORDS * 4 > (uintptr_t)internal + internal_bytes ||
      sram + SRAM_WORDS * 4 > SF57_SRAM_BASE + SF57_SRAM_SIZE ||
      psram < SF57_PSRAM_BASE ||
      psram + PSRAM_WORDS * 4 > SF57_PSRAM_BASE + SF57_PSRAM_SIZE)
    {
      printf("benchmark pools unavailable: %p %p\n", internal, external);
      goto done;
    }
  printf("RANGES SRAM=%08" PRIxPTR " PSRAM=%08" PRIxPTR "\n", sram, psram);
  ret = ram_bench("SRAM", (void *)sram, SRAM_WORDS, round);
  if (ret == OK) ret = ram_bench("PSRAM", external, PSRAM_WORDS, round);
done:
  free(external);
  free(internal);
  return ret;
}

static int run_nor(unsigned int round)
{
  struct mtd_dev_s *dev = sf57_benchmark_mtd();
  const volatile uint32_t *flash = (void *)SF57_BENCH_BASE;
  const size_t nwords = SF57_BENCH_SIZE / 4;
  uint32_t *data;
  uint32_t reference = 0, sum = 0;
  uint32_t start, wr, rd = 0, er;
  int ret;
  if (!dev) return -ENODEV;
  /* Preserve any unexpected content. Test and cleanup target only the
   * dedicated benchmark partition. No filesystem sectors are touched. */
  for (size_t i = 0; i < nwords; i++)
    {
      if (flash[i] != UINT32_MAX) return -EEXIST;
    }
  data = memalign(32, SF57_BENCH_SIZE);
  if (!data) return -ENOMEM;
  for (size_t i = 0; i < nwords; i++)
    {
      data[i] = (SEED ^ round) + i;
      reference += data[i];
    }
  start = cycles();
  ret = MTD_BWRITE(dev, 0, SF57_BENCH_SIZE / NOR_PAGE, (uint8_t *)data);
  wr = cycles() - start;
  if (ret != SF57_BENCH_SIZE / NOR_PAGE ||
      memcmp(data, (const void *)flash, SF57_BENCH_SIZE) != 0)
    {
      ret = -EIO;
      goto cleanup;
    }
  start = cycles();
  for (size_t j = 0; j < STREAM_BYTES / SF57_BENCH_SIZE; j++)
    {
      sum += stream_read(flash, nwords);
    }
  rd = cycles() - start;
  ret = sum == reference * (STREAM_BYTES / SF57_BENCH_SIZE) ? OK : -EIO;
cleanup:
  start = cycles();
  if (MTD_ERASE(dev, 0, SF57_BENCH_SIZE / NOR_SECTOR) < 0) ret = -EIO;
  er = cycles() - start;
  for (size_t i = 0; i < nwords; i++)
    {
      if (flash[i] != UINT32_MAX) ret = -EIO;
    }
  free(data);
  if (ret == OK)
    {
      record("NOR", "read", STREAM_BYTES, rd, round);
      record("NOR", "program", SF57_BENCH_SIZE, wr, round);
      record("NOR", "erase", SF57_BENCH_SIZE, er, round);
    }
  return ret;
}

int main(int argc, char *argv[])
{
  unsigned int rounds = 3;
  bool ram = argc == 1 || strcmp(argv[1], "all") == 0 ||
             strcmp(argv[1], "ram") == 0;
  bool nor = argc == 1 || strcmp(argv[1], "all") == 0 ||
             strcmp(argv[1], "nor") == 0;
  if (argc == 3)
    {
      char *end;
      unsigned long count = strtoul(argv[2], &end, 10);
      if (!*argv[2] || *end || count < 1 || count > 12)
        {
          puts("rounds must be 1..12");
          return 1;
        }
      rounds = count;
    }
  if ((!ram && !nor) || argc > 3)
    {
      puts("usage: memspeed [all|ram|nor] [1..12]");
      return 1;
    }
  TRACE_CONTROL |= 1u << 24;
  DWT_CTRL |= 1;
  uint32_t a = cycles();
  if (cycles() == a)
    {
      puts("DWT cycle counter unavailable");
      return 1;
    }
  if (nxmutex_lock(&g_bench_lock) < 0) return 1;
#ifdef CONFIG_SF57_CPUFREQ
  if (sf57_perf_lock() < 0)
    {
      nxmutex_unlock(&g_bench_lock);
      return 1;
    }
#endif
  for (unsigned int n = 1; n <= rounds; n++)
    {
      int ret = ram ? run_ram(n) : OK;
      if (ret == OK && nor) ret = run_nor(n);
      if (ret < 0)
        {
#ifdef CONFIG_SF57_CPUFREQ
          sf57_perf_unlock();
#endif
          nxmutex_unlock(&g_bench_lock);
          printf("memspeed error %d round=%u\n", ret, n);
          return 1;
        }
    }
#ifdef CONFIG_SF57_CPUFREQ
  sf57_perf_unlock();
#endif
  nxmutex_unlock(&g_bench_lock);
  puts("memspeed PASS");
  return 0;
}
