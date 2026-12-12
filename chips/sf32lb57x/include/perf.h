/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_PERF_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_PERF_H

#include <nuttx/config.h>
#include <stdint.h>
#include <stdbool.h>

struct mtd_dev_s;

uint32_t sf57_hclk_hz(void);
uint32_t sf57_mpi_hz(unsigned int port);
void sf57_tick_clock(void);
#ifdef CONFIG_SF57_NOR
int sf57_nor_is_blank(bool *blank);
#if defined(CONFIG_SF57_BOARD_IO) && defined(CONFIG_SF57_CPUFREQ)
struct sf57_nor_stats_s
{
  uint32_t erases;
  uint32_t erase_us;
  uint32_t programs;
  uint32_t program_us;
};
int sf57_nor_stats(struct sf57_nor_stats_s *stats);
#endif
#endif
#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
int sf57_rtc_initialize(void);
#endif
#if CONFIG_MM_REGIONS > 1
bool sf57_psram_fast(void);
#ifdef CONFIG_SF57_PSRAM_WRITEBACK
void sf57_psram_enable_writeback(void);
#endif
#endif
#ifdef CONFIG_SF57_CPUFREQ
void sf57_clock_boot(void);
bool sf57_fast_bus(void);
int sf57_nor_bus_clock(void);
int sf57_cpufreq_register(void);
int sf57_request_mhz(unsigned int mhz);
int sf57_perf_lock(void);
void sf57_perf_unlock(void);
#endif
#ifdef CONFIG_SF57_MEMSPEED
struct mtd_dev_s *sf57_benchmark_mtd(void);
void sf57_print_memory_map(uintptr_t ram, uintptr_t xip, uintptr_t raw);
#endif
#endif
