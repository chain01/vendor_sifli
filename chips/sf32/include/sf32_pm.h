/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF32_PM_H
#define __SF32_PM_H

#include <nuttx/config.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef CONFIG_SF32_EPD_CALENDAR
struct rtc_time;
bool sf32_calendar_valid(const struct rtc_time *t);
int sf32_calendar_register(void);
#endif
int sf32_pm_prepare(void);
int sf32_pm_window(unsigned int mode);
int sf32_pm_auto(bool enable);
int sf32_pm_auto_key(void);
int sf32_pm_nap(unsigned int ms);
int sf32_pm_park(unsigned int timeout_ms);
#ifdef CONFIG_SF32_EPD_HIBERNATE
#define SF32_HIBERNATE_MAX 262144u
int sf32_pm_hibernate(unsigned int seconds);
int sf32_pm_hibernate_key(unsigned int seconds);
#endif
#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
bool sf32_pm_psram_ready(void);
#endif
void sf32_pm_report(void);

#endif
