/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_us(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000;
}

int main(int argc, char *argv[])
{
  int result = 0;
  if (argc > 2) goto usage;
  if (sf57_perf_lock() < 0) return 1;
  bool rollover_test = argc == 2 && !strcmp(argv[1], "rollover");
  if (argc == 2 && (rollover_test || !strcmp(argv[1], "check")))
    {
      volatile uint32_t *dwt = (uint32_t *)0xe0001004;
      uint32_t window = rollover_test ? 3100000u : 100000u;
      uint64_t t0 = monotonic_us();
      uint32_t c0 = *dwt;
      uint64_t previous = t0;
      uint64_t now;
      do
        {
          now = monotonic_us();
          if (now < previous)
            {
              puts("cpuclk: monotonic clock moved backwards");
              sf57_perf_unlock();
              return 1;
            }
          previous = now;
        }
      while (now - t0 < window);
      uint32_t cycles = *dwt - c0;
      unsigned int khz = (uint64_t)cycles * 1000u / (now - t0);
      printf("CHECK khz=%u expected=%u us=%lu cycles=%lu\n",
             khz, (unsigned int)(sf57_hclk_hz() / 1000u),
             (unsigned long)(now - t0),
             (unsigned long)cycles);
      unsigned int target = sf57_hclk_hz() / 1000u;
      if (khz < target * 98 / 100 || khz > target * 102 / 100) result = 1;
    }
  else if (argc == 2)
    {
      char *end;
      unsigned long mhz = strtoul(argv[1], &end, 10);
      int ret = !*argv[1] || *end || mhz > 240 ? -EINVAL : sf57_request_mhz(mhz);
      if (ret < 0)
        {
          printf("cpuclk: error %d\n", ret);
          result = 1;
        }
    }
  printf("CLOCK HCLK=%lu PSRAM=%lu NOR=%lu Hz\n",
         (unsigned long)sf57_hclk_hz(), (unsigned long)sf57_mpi_hz(1),
         (unsigned long)sf57_mpi_hz(2));
  sf57_perf_unlock();
  return result;
usage:
  puts("usage: cpuclk [48|96|144|192|240|check|rollover]");
  return 1;
}
