/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <inttypes.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_WINDOW   (2 * 1024u)
#define RAM_WINDOW    (256 * 1024u)
#define NOR_WINDOW    (64 * 1024u)
#define SAMPLE_BYTES  (1024 * 1024u)
#define REG32(addr)   (*(volatile uint32_t *)(addr))

/* This loop consumes all 64 bytes per iteration, with two multiple-word
 * loads. The caller checks the XOR; the inner loop never stores payload. */
extern uint32_t sf57_read_bursts(const uint32_t *data, size_t bytes);
extern void sf57_fill_bursts(uint32_t *data, size_t bytes, uint32_t seed);

static uint32_t stamp(void)
{
  __asm__ volatile ("dsb sy; isb" ::: "memory");
  return REG32(0xe0001004);
}

static void sample(const char *medium, const char *mode, size_t bytes,
                   uint32_t ticks, unsigned int round)
{
  printf("BUS %s %s bytes=%lu cycles=%" PRIu32 " hz=%" PRIu32
         " round=%u\n", medium, mode, (unsigned long)bytes, ticks,
         sf57_hclk_hz(), round);
}

static uintptr_t readonly_window(void)
{
  extern const uint8_t _etext[];
  /* Use only fully occupied immutable text; include the vector table but exclude the
   * unprogrammed tail of the 7 MiB application slot. */
  uintptr_t base = SF57_APP_BASE;
  return base + NOR_WINDOW <= (uintptr_t)_etext ? base : 0;
}

static uint32_t checksum(const uint32_t *p, size_t size)
{
  uint32_t sum = 0;
  for (size_t i = 0; i < size / sizeof(*p); i++)
    {
      sum ^= p[i];
    }
  return sum;
}

static int read_sample(const char *medium, const char *mode,
                       const uint32_t *data, size_t window,
                       bool invalidate, unsigned int round)
{
  const size_t repeat = SAMPLE_BYTES / window;
  uintptr_t addr = (uintptr_t)data;
  uint32_t expected = checksum(data, window);
  uint32_t elapsed = 0;

  if (!invalidate && sf57_read_bursts(data, window) != expected)
    {
      return -EIO;
    }

  for (size_t i = 0; i < repeat; i++)
    {
      if (invalidate)
        {
          /* Read-only flash or a clean RAM buffer owned by this command.
           * Eviction and all verification are outside the timed interval. */
          up_invalidate_dcache(addr, addr + window);
        }

      uint32_t start = stamp();
      uint32_t observed = sf57_read_bursts(data, window);
      elapsed += stamp() - start;
      if (observed != expected)
        {
          return -EIO;
        }
    }

  sample(medium, mode, SAMPLE_BYTES, elapsed, round);
  return OK;
}

static int write_sample(uint32_t *data, unsigned int round, bool bursts)
{
  uint32_t start;
  uint32_t elapsed = 0;
  uint8_t pattern;
  uint32_t seed;
  uintptr_t addr = (uintptr_t)data;
  for (unsigned int i = 0; i < SAMPLE_BYTES / RAM_WINDOW; i++)
    {
      pattern = (uint8_t)(0x71 + i + round);
      seed = UINT32_C(0x7584bc10) + i * 8 + round;
      start = stamp();
      if (bursts)
        {
          sf57_fill_bursts(data, RAM_WINDOW, seed);
        }
      else
        {
          memset(data, pattern, RAM_WINDOW);
        }
      up_clean_dcache(addr, addr + RAM_WINDOW);
      elapsed += stamp() - start;
      up_invalidate_dcache(addr, addr + RAM_WINDOW);
      for (size_t j = 0; j < RAM_WINDOW / 4; j++)
        {
          uint32_t expected = bursts ? seed + (j & 7) :
                                      pattern * UINT32_C(0x01010101);
          if (data[j] != expected)
            {
              return -EIO;
            }
        }
    }
  sample("psram", bursts ? "burst_write_clean" : "fill_clean",
         SAMPLE_BYTES, elapsed, round);
  return OK;
}

int main(int argc, char *argv[])
{
  unsigned int rounds = 5;
  if (argc > 2)
    {
      puts("usage: busread [1..12]");
      return 1;
    }
  if (argc == 2)
    {
      char *end;
      unsigned long val = strtoul(argv[1], &end, 10);
      if (!*argv[1] || *end || val < 1 || val > 12)
        {
          puts("usage: busread [1..12]");
          return 1;
        }
      rounds = val;
    }

  if (sf57_perf_lock() < 0)
    {
      return 1;
    }
  size_t line = up_get_dcache_linesize();
  size_t capacity = up_get_dcache_size();
  uint32_t *ram = NULL;
  int ret = -EINVAL;
  if (line == 0 || RAM_WINDOW % line || LINE_WINDOW >= capacity ||
      NOR_WINDOW <= capacity || RAM_WINDOW <= capacity)
    {
      goto out;
    }
  /* A 512 KiB allocation cannot fit in the internal heap. Check placement. */
  ram = memalign(line, 512 * 1024);
  if (!ram || (uintptr_t)ram < SF57_PSRAM_BASE ||
      (uintptr_t)ram > SF57_PSRAM_BASE + SF57_PSRAM_SIZE - 512 * 1024)
    {
      ret = -ENOMEM;
      goto out;
    }
  const uint32_t *app = (const uint32_t *)readonly_window();
  if (!app)
    {
      ret = -ERANGE;
      goto out;
    }
  const uint32_t *raw = (const uint32_t *)SF57_BENCH_BASE;
  sf57_print_memory_map((uintptr_t)ram, (uintptr_t)app, (uintptr_t)raw);
  printf("DCACHE size=%lu line=%lu RAM=%08" PRIxPTR
         " FLASH=%08" PRIxPTR " RAW=%08" PRIxPTR "\n",
         (unsigned long)capacity, (unsigned long)line, (uintptr_t)ram,
         (uintptr_t)app, (uintptr_t)raw);

  for (unsigned int r = 1; r <= rounds; r++)
    {
      uint32_t seed = 0x42e73a11u ^ r;
      for (size_t i = 0; i < RAM_WINDOW / 4; i++)
        {
          seed = seed * 1664525u + 1013904223u;
          ram[i] = seed;
        }
      up_clean_dcache((uintptr_t)ram, (uintptr_t)ram + RAM_WINDOW);
      ret = read_sample("psram", "cold", ram, RAM_WINDOW, true, r);
      if (ret == OK) ret = read_sample("psram", "hot", ram, LINE_WINDOW, false, r);
      if (ret == OK) ret = write_sample(ram, r, false);
      if (ret == OK) ret = write_sample(ram, r, true);
      if (ret == OK) ret = read_sample("nor_xip", "cold", app, NOR_WINDOW, true, r);
      if (ret == OK) ret = read_sample("nor_xip", "hot", app, LINE_WINDOW, false, r);
      if (ret == OK) ret = read_sample("nor_data", "cold", raw, NOR_WINDOW, true, r);
      if (ret < 0) break;
    }
out:
  free(ram);
  sf57_perf_unlock();
  if (ret == OK) puts("busread PASS");
  else printf("busread error %d\n", ret);
  return ret == OK ? 0 : 1;
}
