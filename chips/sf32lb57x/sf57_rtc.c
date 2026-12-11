/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_rtc.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <string.h>

#include <nuttx/clock.h>
#include <nuttx/mutex.h>
#include <nuttx/timers/arch_rtc.h>
#include <nuttx/timers/rtc.h>

#include <arch/chip/perf.h>

#include "arm_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RTC_BASE_ADDR 0x500cb000u
#define PMUC_CR       0x500ca000u
#define PMUC_LRC32_CR 0x500ca01cu
#define HPSYS_CFG_RTC_TR 0x5000b014u
#define HPSYS_CFG_RTC_DR 0x5000b018u
#define HPSYS_CFG_RTC_DR_RSF (1u << 30)
#define HPSYS_CFG_RTC_DR_ERR (1u << 31)
#define RTC_TR        (RTC_BASE_ADDR + 0x00)
#define RTC_DR        (RTC_BASE_ADDR + 0x04)
#define RTC_ISR       (RTC_BASE_ADDR + 0x0c)
#define RTC_BKP0R     (RTC_BASE_ADDR + 0x30)
#define ISR_INITS     (1u << 8)
#define ISR_INITF     (1u << 9)
#define ISR_INIT      (1u << 10)
#define CENTURY_20XX  (1u << 24)
#define DWT_CYCCNT     (*(volatile uint32_t *)0xe0001004u)
#define DWT_DEMCR      (*(volatile uint32_t *)0xe000edfc)
#define DWT_CTRL       (*(volatile uint32_t *)0xe0001000u)
#define DWT_LAR        (*(volatile uint32_t *)0xe0001fb0u)
#define SET_MARKER    0x52544331u
#define RTC_MARKER_ADDR RTC_BKP0R
#define BOOT_WAIT     MSEC2TICK(500)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_rtc_s
{
  struct rtc_lowerhalf_s lower;
  mutex_t lock;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* One RTC instance serves system timekeeping and /dev/rtc0. */

static struct sf57_rtc_s g_rtc;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool wait_rtc_mask(uintptr_t reg, uint32_t mask,
                          uint32_t expected, uint32_t milliseconds);

static uint8_t from_bcd(uint32_t word, unsigned shift, uint32_t mask)
{
  uint32_t value = (word & mask) >> shift;
  return (uint8_t)(((value >> 4) & 0xfu) * 10u + (value & 0xfu));
}

static uint32_t to_bcd(unsigned value)
{
  return ((value / 10u) << 4) | (value % 10u);
}

static bool leap_year(unsigned year)
{
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int days_in_month(unsigned year, unsigned month)
{
  static const uint8_t days[] =
    {
      31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };

  return month == 2 && leap_year(year) ? 29 : days[month - 1];
}

static int read_calendar(struct rtc_time *out)
{
  uint32_t time1;
  uint32_t time2;
  uint32_t date;
  bool stable = false;
  clock_t start = clock_systime_ticks();

  for (unsigned int spin = 0; !(getreg32(RTC_ISR) & ISR_INITS); spin++)
    {
      if (spin >= 2000000u ||
          clock_systime_ticks() - start >= BOOT_WAIT)
        {
          return -ENODATA;
        }
    }

  if (!wait_rtc_mask(HPSYS_CFG_RTC_DR, HPSYS_CFG_RTC_DR_RSF,
                     HPSYS_CFG_RTC_DR_RSF, 100))
    {
      return -ETIMEDOUT;
    }

  for (unsigned int retry = 0; retry < 8; retry++)
    {
      time1 = getreg32(HPSYS_CFG_RTC_TR);
      date = getreg32(HPSYS_CFG_RTC_DR);
      time2 = getreg32(HPSYS_CFG_RTC_TR);

      if (date & HPSYS_CFG_RTC_DR_ERR)
        {
          return -EIO;
        }

      if (!(date & HPSYS_CFG_RTC_DR_RSF))
        {
          continue;
        }

      uint32_t seconds1 = time1 & ((0xfu << 11) | (0x7u << 15));
      uint32_t seconds2 = time2 & ((0xfu << 11) | (0x7u << 15));
      if (seconds1 == seconds2)
        {
          stable = true;
          break;
        }
    }

  if (!stable)
    {
      return -EAGAIN;
    }

  memset(out, 0, sizeof(*out));
  out->tm_sec = from_bcd(time2, 11, 0x7fu << 11);
  out->tm_min = from_bcd(time2, 18, 0x7fu << 18);
  out->tm_hour = from_bcd(time2, 25, 0x3fu << 25);
  out->tm_mday = from_bcd(date, 0, 0x3fu);
  out->tm_mon = from_bcd(date, 8, 0x1fu << 8) - 1;
  unsigned int year = from_bcd(date, 16, 0xffu << 16);
  out->tm_year = year + ((date & CENTURY_20XX) ? 100 : 0);
  unsigned int weekday = (date >> 13) & 7u;
  out->tm_wday = weekday == 7 ? 0 : (int)weekday;

  if (out->tm_sec > 59 || out->tm_min > 59 || out->tm_hour > 23 ||
      out->tm_mon < 0 || out->tm_mon > 11 ||
      out->tm_mday < 1 ||
      out->tm_mday > days_in_month((unsigned int)out->tm_year + 1900,
                                    (unsigned int)out->tm_mon + 1) ||
      year > 99 || out->tm_year > 199)
    {
      return -EIO;
    }

  return OK;
}

static int rtc_clock_init(void)
{
  uint32_t value;
  uint32_t start;
  uint32_t limit;

  /* Select internal LRC32 because the board has no ready LXT clock. */

  DWT_DEMCR |= 1u << 24;
  DWT_LAR = 0xc5acce55u;
  DWT_CTRL |= 1u;
  modifyreg32(PMUC_CR, 1u << 1, 0);
  value = getreg32(PMUC_LRC32_CR) | 1u;
  putreg32(value, PMUC_LRC32_CR);

  start = DWT_CYCCNT;
  limit = sf57_hclk_hz();
  if (limit == 0) limit = 240000000u;
  for (uint32_t wait = 0; wait < 50000000u; wait++)
    {
      if (getreg32(PMUC_LRC32_CR) & (1u << 31))
        {
          modifyreg32(HPSYS_CFG_RTC_DR, HPSYS_CFG_RTC_DR_RSF, 0);
          return OK;
        }

      if ((uint32_t)(DWT_CYCCNT - start) >= limit)
        break;
    }

  return -ETIMEDOUT;
}

static bool wait_rtc_mask(uintptr_t reg, uint32_t mask, uint32_t expected,
                          uint32_t milliseconds)
{
  uint32_t start = DWT_CYCCNT;
  uint32_t frequency = sf57_hclk_hz();
  uint32_t limit = frequency ? (frequency / 1000u) * milliseconds :
                                240000u * milliseconds;
  for (uint32_t spin = 0; spin < 25000000u; spin++)
    {
      if ((getreg32(reg) & mask) == expected)
        {
          return true;
        }

      if ((uint32_t)(DWT_CYCCNT - start) >= limit)
        {
          return false;
        }
    }

  return false;
}

static int write_calendar(const struct rtc_time *time)
{
  uint32_t time_reg;
  uint32_t date_reg;
  unsigned int year = (unsigned int)time->tm_year + 1900u;
  unsigned int short_year = year % 100u;
  unsigned int weekday;
  if (time->tm_sec < 0 || time->tm_sec > 59 ||
      time->tm_min < 0 || time->tm_min > 59 ||
      time->tm_hour < 0 || time->tm_hour > 23 ||
      time->tm_mon < 0 || time->tm_mon > 11 ||
      time->tm_year < 0 || time->tm_year > 199 ||
      year < 1900 || year > 2099 ||
      time->tm_mday < 1 ||
      time->tm_mday > days_in_month(year, (unsigned int)time->tm_mon + 1))
    {
      return -EINVAL;
    }

  weekday = time->tm_wday >= 0 && time->tm_wday <= 6 ?
            (time->tm_wday == 0 ? 7u : (unsigned int)time->tm_wday) : 1u;
  time_reg = (to_bcd((unsigned int)time->tm_sec) << 11) |
             (to_bcd((unsigned int)time->tm_min) << 18) |
             (to_bcd((unsigned int)time->tm_hour) << 25);
  date_reg = (to_bcd((unsigned int)time->tm_mday)) |
             (to_bcd((unsigned int)time->tm_mon + 1u) << 8) |
             ((weekday & 7u) << 13) |
             (to_bcd(short_year) << 16);
  if (year >= 2000) date_reg |= CENTURY_20XX;

  putreg32(getreg32(RTC_ISR) | ISR_INIT, RTC_ISR);
  if (!wait_rtc_mask(RTC_ISR, ISR_INITF, ISR_INITF, 100))
    {
      return -ETIMEDOUT;
    }

  putreg32(time_reg, RTC_TR);
  putreg32(date_reg, RTC_DR);
  putreg32(getreg32(RTC_ISR) & ~ISR_INIT, RTC_ISR);
  if (!wait_rtc_mask(RTC_ISR, ISR_INITS, ISR_INITS, 100))
    {
      return -ETIMEDOUT;
    }

  modifyreg32(HPSYS_CFG_RTC_DR, HPSYS_CFG_RTC_DR_RSF, 0);

  putreg32(SET_MARKER, RTC_MARKER_ADDR);
  return OK;
}

static int sf57_rtc_rdtime(struct rtc_lowerhalf_s *lower,
                           struct rtc_time *time)
{
  struct sf57_rtc_s *priv = (struct sf57_rtc_s *)lower;
  int ret;
  if (!time) return -EINVAL;
  ret = nxmutex_lock(&priv->lock);
  if (ret < 0) return ret;
  ret = read_calendar(time);
  nxmutex_unlock(&priv->lock);
  return ret;
}

static int sf57_rtc_settime(struct rtc_lowerhalf_s *lower,
                            const struct rtc_time *time)
{
  struct sf57_rtc_s *priv = (struct sf57_rtc_s *)lower;
  int ret;
  if (!time) return -EINVAL;
  ret = nxmutex_lock(&priv->lock);
  if (ret < 0) return ret;
  ret = write_calendar(time);
  nxmutex_unlock(&priv->lock);
  return ret;
}

static bool sf57_rtc_havesettime(struct rtc_lowerhalf_s *lower)
{
  (void)lower;
  return getreg32(RTC_MARKER_ADDR) == SET_MARKER &&
         (getreg32(RTC_ISR) & ISR_INITS) != 0;
}

static const struct rtc_ops_s g_rtc_ops =
{
  .rdtime = sf57_rtc_rdtime,
  .settime = sf57_rtc_settime,
  .havesettime = sf57_rtc_havesettime
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: up_rtc_initialize
 ****************************************************************************/

int up_rtc_initialize(void)
{
  int ret;
  /* Initialize the RTC clock before the system copies time from the
   * hardware calendar.
   */

  ret = rtc_clock_init();
  if (ret < 0) return ret;

  nxmutex_init(&g_rtc.lock);
  if (!(getreg32(RTC_ISR) & ISR_INITS))
    {
      struct rtc_time initial;

      /* The hardware prescaler uses DIVB=256 and DIVA=128 for 1 Hz. */

      putreg32((128u << 24) | 256u, RTC_BASE_ADDR + 0x10);
      memset(&initial, 0, sizeof(initial));
      initial.tm_year = 100;
      initial.tm_mon = 0;
      initial.tm_mday = 1;
      initial.tm_wday = 6;
      ret = write_calendar(&initial);
      if (ret < 0) return ret;
      putreg32(0, RTC_MARKER_ADDR);
    }

  g_rtc.lower.ops = &g_rtc_ops;
  up_rtc_set_lowerhalf(&g_rtc.lower, false);
  return OK;
}

/****************************************************************************
 * Name: sf57_rtc_initialize
 ****************************************************************************/

int sf57_rtc_initialize(void)
{
  static bool registered;
  if (registered) return OK;
  g_rtc.lower.ops = &g_rtc_ops;
  int ret = rtc_initialize(0, &g_rtc.lower);
  if (ret == OK) registered = true;
  return ret;
}

/****************************************************************************
 * Name: up_rtc_getdatetime
 ****************************************************************************/

int up_rtc_getdatetime(struct tm *value)
{
  struct rtc_time result;
  if (!value) return -EINVAL;
  int ret = read_calendar(&result);
  if (ret < 0) return ret;
  memcpy(value, &result, sizeof(*value));
  return OK;
}

/****************************************************************************
 * Name: up_rtc_settime
 ****************************************************************************/

int up_rtc_settime(const struct timespec *value)
{
  struct tm calendar;
  struct rtc_time rtc;
  if (!value) return -EINVAL;
  if (!gmtime_r(&value->tv_sec, &calendar)) return -EINVAL;
  memcpy(&rtc, &calendar, sizeof(rtc));
  return sf57_rtc_settime(&g_rtc.lower, &rtc);
}
