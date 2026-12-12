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
#ifdef CONFIG_RTC_ALARM
#  include <nuttx/irq.h>
#  include <nuttx/spinlock.h>
#endif
#include <nuttx/timers/arch_rtc.h>
#include <nuttx/timers/rtc.h>

#include <arch/chip/perf.h>

#include "arm_internal.h"
#include "sf57_lptim.h"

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
#define RTC_PSCLR     (RTC_BASE_ADDR + 0x10)
#define RTC_BKP0R     (RTC_BASE_ADDR + 0x30)
#define ISR_INITS     (1u << 8)
#define ISR_INITF     (1u << 9)
#define ISR_INIT      (1u << 10)
#define CENTURY_20XX  (1u << 24)
#define DWT_CYCCNT    getreg32(0xe0001004u)
#define DWT_DEMCR      (*(volatile uint32_t *)0xe000edfc)
#define DWT_CTRL       (*(volatile uint32_t *)0xe0001000u)
#define DWT_LAR        (*(volatile uint32_t *)0xe0001fb0u)
#define SET_MARKER    0x52544331u
#define RTC_MARKER_ADDR RTC_BKP0R
#define BOOT_WAIT     MSEC2TICK(500)

#ifdef CONFIG_RTC_ALARM
#  if CONFIG_RTC_NALARMS != 1
#    error "SF32LB57x has one calendar alarm"
#  endif
#  define RTC_CR          (RTC_BASE_ADDR + 0x08)
#  define RTC_ALRMTR      (RTC_BASE_ADDR + 0x18)
#  define RTC_ALRMDR      (RTC_BASE_ADDR + 0x1c)
#  define CR_ALRME        (1u << 8)
#  define CR_ALRMIE       (1u << 11)
#  define ISR_ALRMWF      (1u << 0)
#  define ISR_ALRMF       (1u << 1)
#  define ALRMDR_MSKSS    (10u << 20)
#  define ALRMDR_MSKWD    (1u << 29)
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_rtc_s
{
  struct rtc_lowerhalf_s lower;
  mutex_t lock;
#ifdef CONFIG_RTC_ALARM
  rtc_alarm_callback_t callback;
  void *arg;
  int alarm_year;
#endif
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

/* The selected RC clock is shared with LPTIM1. Measure it before the
 * oneshot device is registered, when SysTick interrupts may still be off.
 * DIVA is fixed point (14 fractional bits), DIVB is 256.
 */
static int rtc_prescaler(uint32_t *result)
{
  uint32_t hz = sf57_hclk_hz();
  uint32_t start;
  uint32_t first = 0;
  uint32_t t0 = 0;
  int ret = -ETIMEDOUT;

  sf57_lptim_disable();
  putreg32(0, SF57_LPTIM_CFGR);
  if (hz == 0 || sf57_lptim_countreset() < 0) return -EIO;
  putreg32(LPTIM_CR_ENABLE, SF57_LPTIM_CR);
  putreg32(LPTIM_ARR_MAX, SF57_LPTIM_ARR);
  putreg32(LPTIM_CR_ENABLE | LPTIM_CR_CNTSTRT, SF57_LPTIM_CR);
  start = DWT_CYCCNT;

  for (unsigned int spin = 0; spin < 2000000u; spin++)
    {
      uint32_t count = sf57_lptim_count();
      uint32_t now = DWT_CYCCNT;
      if ((uint32_t)(now - start) > hz / 5) break;
      if (first == 0)
        {
          first = count;
          t0 = now;
        }
      else if (count - first >= 512)
        {
          uint32_t elapsed = now - t0;
          if (elapsed == 0) break;
          uint64_t scaled = (uint64_t)(count - first) * hz * 64u;
          uint32_t diva = (scaled + elapsed / 2) / elapsed;
          if (diva < (4000u * 64) || diva > (60000u * 64)) break;
          *result = (diva << 10) | 256u;
          ret = OK;
          break;
        }
    }

  sf57_lptim_disable();
  return ret;
}

static bool valid_calendar(const struct rtc_time *time)
{
  return time->tm_sec >= 0 && time->tm_sec <= 59 &&
         time->tm_min >= 0 && time->tm_min <= 59 &&
         time->tm_hour >= 0 && time->tm_hour <= 23 &&
         time->tm_mon >= 0 && time->tm_mon <= 11 &&
         time->tm_year >= 0 && time->tm_year <= 199 &&
         time->tm_mday >= 1 &&
         time->tm_mday <= days_in_month(time->tm_year + 1900,
                                         time->tm_mon + 1);
}

static uint32_t encode_time(const struct rtc_time *time)
{
  return (to_bcd(time->tm_sec) << 11) | (to_bcd(time->tm_min) << 18) |
         (to_bcd(time->tm_hour) << 25);
}

static uint32_t encode_day(const struct rtc_time *time)
{
  return to_bcd(time->tm_mday) | (to_bcd(time->tm_mon + 1) << 8);
}

static int write_calendar(const struct rtc_time *time)
{
  uint32_t time_reg;
  uint32_t date_reg;
  unsigned int year = (unsigned int)time->tm_year + 1900u;
  unsigned int short_year = year % 100u;
  unsigned int weekday;
  if (!valid_calendar(time))
    {
      return -EINVAL;
    }

  weekday = time->tm_wday >= 0 && time->tm_wday <= 6 ?
            (time->tm_wday == 0 ? 7u : (unsigned int)time->tm_wday) : 1u;
  time_reg = encode_time(time);
  date_reg = encode_day(time) | ((weekday & 7u) << 13) |
             (to_bcd(short_year) << 16);
  if (year >= 2000) date_reg |= CENTURY_20XX;

  putreg32(getreg32(RTC_ISR) | ISR_INIT, RTC_ISR);
  if (!wait_rtc_mask(RTC_ISR, ISR_INITF, ISR_INITF, 100))
    {
      putreg32(getreg32(RTC_ISR) & ~ISR_INIT, RTC_ISR);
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
#ifdef CONFIG_RTC_ALARM
  /* Moving the clock across an armed annual comparison can lose it. */

  if (getreg32(RTC_CR) & CR_ALRME)
    {
      nxmutex_unlock(&priv->lock);
      return -EBUSY;
    }
#endif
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

#ifdef CONFIG_RTC_ALARM
/* UM5701 section 9.7. ALRMF clears on zero. Leave the other W0C flags
 * alone, including any wakeup event arriving during this write.
 */

static void alarm_ack(void)
{
  putreg32(~(ISR_ALRMF | ISR_INIT) | (getreg32(RTC_ISR) & ISR_INIT),
           RTC_ISR);
}

/* Called with the RTC interrupt excluded. ALRMWF is only needed before
 * the next write to the comparator, so the IRQ never has to poll.
 */

static void alarm_disarm(struct sf57_rtc_s *priv)
{
  modifyreg32(RTC_CR, CR_ALRME | CR_ALRMIE, 0);
  alarm_ack();
  priv->callback = NULL;
  priv->arg = NULL;
}

static int sf57_rtc_interrupt(int irq, void *context, void *arg)
{
  struct sf57_rtc_s *priv = arg;

  if (getreg32(RTC_ISR) & ISR_ALRMF)
    {
      rtc_alarm_callback_t cb = priv->callback;
      void *cbarg = priv->arg;

      alarm_disarm(priv);
      if (cb != NULL)
        {
          cb(cbarg, 0);
        }
    }

  return OK;
}

/* The comparator has no year. Only accept a target if the first match
 * is in the requested year. This includes 29 February across leap years.
 */

static int check_alarm(const struct rtc_time *now,
                       const struct rtc_time *target)
{
  uint64_t current = ((uint64_t)encode_day(now) << 32) | encode_time(now);
  uint64_t match = ((uint64_t)encode_day(target) << 32) | encode_time(target);

  if (target->tm_year < now->tm_year ||
      (target->tm_year == now->tm_year && match <= current))
    {
      return -ETIME;
    }

  for (int year = now->tm_year; year < target->tm_year; year++)
    {
      if ((year != now->tm_year || match >= current) &&
          target->tm_mday <= days_in_month(year + 1900, target->tm_mon + 1))
        {
          return -ERANGE;
        }
    }

  return OK;
}

/* Round up by one second as the calendar has whole-second resolution.
 * Use calendar arithmetic so dates beyond 2038 work with 32-bit time_t.
 * Even a leap-day comparison repeats within four years in 1900..2099.
 */

static int relative_alarm(struct rtc_time *target, time_t delay)
{
  uint32_t seconds;
  uint32_t days;

  if (delay > 4 * 366 * 86400)
    {
      return -ERANGE;
    }

  seconds = delay + 1 + target->tm_hour * 3600 +
            target->tm_min * 60 + target->tm_sec;
  target->tm_sec = seconds % 60;
  target->tm_min = seconds / 60 % 60;
  target->tm_hour = seconds / 3600 % 24;
  days = target->tm_mday + seconds / 86400;

  for (;;)
    {
      unsigned int length = days_in_month(target->tm_year + 1900,
                                           target->tm_mon + 1);
      if (days <= length)
        {
          target->tm_mday = days;
          return OK;
        }

      days -= length;
      if (++target->tm_mon == 12)
        {
          target->tm_mon = 0;
          if (++target->tm_year > 199)
            {
              return -ERANGE;
            }
        }
    }
}

static int arm_alarm(struct sf57_rtc_s *priv, rtc_alarm_callback_t cb,
                     void *arg, const struct rtc_time *absolute,
                     time_t delay)
{
  struct rtc_time now;
  struct rtc_time target;
  irqstate_t flags;
  int ret;

  ret = nxmutex_lock(&priv->lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = read_calendar(&now);
  if (ret < 0)
    {
      goto out;
    }

  if (absolute != NULL)
    {
      target = *absolute;
    }
  else
    {
      target = now;
      ret = relative_alarm(&target, delay);
      if (ret < 0)
        {
          goto out;
        }
    }

  ret = check_alarm(&now, &target);
  if (ret < 0)
    {
      goto out;
    }

  flags = enter_critical_section();
  alarm_disarm(priv);
  leave_critical_section(flags);

  if (!wait_rtc_mask(RTC_ISR, ISR_ALRMWF, ISR_ALRMWF, 100))
    {
      ret = -ETIMEDOUT;
      goto out;
    }

  /* SiFli drv_rtc.c masks all ten subsecond bits. Compare both day
   * and month, independent of the user-supplied weekday.
   */

  putreg32(encode_time(&target), RTC_ALRMTR);
  putreg32(encode_day(&target) | ALRMDR_MSKSS | ALRMDR_MSKWD, RTC_ALRMDR);

  flags = enter_critical_section();
  alarm_ack();
  priv->arg = arg;
  priv->callback = cb;
  priv->alarm_year = target.tm_year;
  modifyreg32(RTC_CR, 0, CR_ALRMIE | CR_ALRME);
  leave_critical_section(flags);

  /* A near deadline can pass while waiting for write access. Avoid
   * leaving a missed comparison armed for another year.
   */

  ret = read_calendar(&now);
  if (ret == OK)
    {
      ret = check_alarm(&now, &target);
    }

  if (ret < 0)
    {
      flags = enter_critical_section();
      if (priv->callback == NULL || (getreg32(RTC_ISR) & ISR_ALRMF))
        {
          ret = OK; /* Already delivered or pending in the NVIC. */
        }
      else
        {
          alarm_disarm(priv);
        }

      leave_critical_section(flags);
    }

out:
  nxmutex_unlock(&priv->lock);
  return ret;
}

static int sf57_rtc_setalarm(struct rtc_lowerhalf_s *lower,
                             const struct lower_setalarm_s *info)
{
  if (!info || info->id != 0 || !info->cb || !valid_calendar(&info->time))
    {
      return -EINVAL;
    }

  return arm_alarm((struct sf57_rtc_s *)lower, info->cb, info->priv,
                   &info->time, 0);
}

static int sf57_rtc_setrelative(struct rtc_lowerhalf_s *lower,
                                const struct lower_setrelative_s *info)
{
  if (!info || info->id != 0 || !info->cb || info->reltime <= 0)
    {
      return -EINVAL;
    }

  return arm_alarm((struct sf57_rtc_s *)lower, info->cb, info->priv,
                   NULL, info->reltime);
}

static int sf57_rtc_cancelalarm(struct rtc_lowerhalf_s *lower, int id)
{
  struct sf57_rtc_s *priv = (struct sf57_rtc_s *)lower;
  irqstate_t flags;
  int ret;

  if (id != 0)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&priv->lock);
  if (ret == OK)
    {
      flags = enter_critical_section();
      alarm_disarm(priv);
      leave_critical_section(flags);
      nxmutex_unlock(&priv->lock);
    }

  return ret;
}

static int sf57_rtc_rdalarm(struct rtc_lowerhalf_s *lower,
                            struct lower_rdalarm_s *info)
{
  struct sf57_rtc_s *priv = (struct sf57_rtc_s *)lower;
  struct rtc_time *time;
  uint32_t tr;
  uint32_t dr;
  int ret;

  if (!info || info->id != 0 || !info->time)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&priv->lock);
  if (ret < 0)
    {
      return ret;
    }

  /* The upper half reports 'active'. Keep the last programmed date
   * readable after expiration or cancellation.
   */

  tr = getreg32(RTC_ALRMTR);
  dr = getreg32(RTC_ALRMDR);
  time = info->time;
  memset(time, 0, sizeof(*time));
  time->tm_sec = from_bcd(tr, 11, 0x7fu << 11);
  time->tm_min = from_bcd(tr, 18, 0x7fu << 18);
  time->tm_hour = from_bcd(tr, 25, 0x3fu << 25);
  time->tm_mday = from_bcd(dr, 0, 0x3fu);
  time->tm_mon = from_bcd(dr, 8, 0x1fu << 8) - 1;
  time->tm_year = priv->alarm_year;
  nxmutex_unlock(&priv->lock);
  return OK;
}
#endif

static const struct rtc_ops_s g_rtc_ops =
{
  .rdtime = sf57_rtc_rdtime,
  .settime = sf57_rtc_settime,
  .havesettime = sf57_rtc_havesettime,
#ifdef CONFIG_RTC_ALARM
  .setalarm = sf57_rtc_setalarm,
  .setrelative = sf57_rtc_setrelative,
  .cancelalarm = sf57_rtc_cancelalarm,
  .rdalarm = sf57_rtc_rdalarm,
#endif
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
  bool initialized = (getreg32(RTC_ISR) & ISR_INITS) != 0;
  uint32_t prescale;
  ret = rtc_prescaler(&prescale);
  if (ret < 0) return ret;

  if (getreg32(RTC_PSCLR) != prescale)
    {
      /* Change only the divider, preserving retained date and time. */
      putreg32(getreg32(RTC_ISR) | ISR_INIT, RTC_ISR);
      if (!wait_rtc_mask(RTC_ISR, ISR_INITF, ISR_INITF, 100))
        {
          putreg32(getreg32(RTC_ISR) & ~ISR_INIT, RTC_ISR);
          return -ETIMEDOUT;
        }

      putreg32(prescale, RTC_PSCLR);
      putreg32(getreg32(RTC_ISR) & ~ISR_INIT, RTC_ISR);
      modifyreg32(HPSYS_CFG_RTC_DR, HPSYS_CFG_RTC_DR_RSF, 0);
    }

  if (!initialized)
    {
      struct rtc_time initial;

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
  int ret;

  if (registered) return OK;
  if (g_rtc.lower.ops == NULL) return -ENODEV;
#ifdef CONFIG_RTC_ALARM
  /* The calendar survives a warm reboot, callback ownership does not. */

  up_disable_irq(SF57_RTC_IRQ);
  alarm_disarm(&g_rtc);
  ret = irq_attach(SF57_RTC_IRQ, sf57_rtc_interrupt, &g_rtc);
  if (ret < 0)
    {
      return ret;
    }

  up_enable_irq(SF57_RTC_IRQ);
#endif
  ret = rtc_initialize(0, &g_rtc.lower);
#ifdef CONFIG_RTC_ALARM
  if (ret < 0)
    {
      up_disable_irq(SF57_RTC_IRQ);
      irq_detach(SF57_RTC_IRQ);
    }
#endif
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
