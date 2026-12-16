/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 HCPU RTC calendar. Only sf32_rtcwake owns WUT / PMUC.
 * Reading the calendar must never acknowledge a retained wake cause.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/timers/rtc.h>
#include <nuttx/timers/arch_rtc.h>
#include <errno.h>
#include <string.h>
#include "arm_internal.h"
#include "sf32lb57x/sf32lb57_pm.h"
#include "include/sf32_pm.h"

#define CAL_TR             (RTC_BASE + 0x00u)
#define CAL_DR             (RTC_BASE + 0x04u)
#define CAL_HCPU_TR        0x5000b014u
#define CAL_HCPU_DR        0x5000b018u
#define CAL_RSF            (1u << 30)
#define CAL_ERR            (1u << 31)
#define CAL_CENTURY        (1u << 24)
#define CAL_BYPASS         (1u << 5)
#define CAL_FMT12          (1u << 6)

static int from_bcd(uint32_t v)
{
  return (v & 15u) > 9 || (v >> 4) > 9 ? -1 :
         (int)((v >> 4) * 10u + (v & 15u));
}

static uint32_t to_bcd(unsigned int v)
{
  return (v / 10u) * 16u + v % 10u;
}

/* Restrict dates to complete years representable by this build's signed
 * 32-bit time_t. Do not normalize invalid dates before validating them.
 */

bool sf32_calendar_valid(const struct rtc_time *t)
{
  static const uint8_t days[12] =
    {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

  if (!t || t->tm_year < 101 || t->tm_year > 137 ||
      t->tm_mon < 0 || t->tm_mon > 11 ||
      t->tm_hour < 0 || t->tm_hour > 23 ||
      t->tm_min < 0 || t->tm_min > 59 ||
      t->tm_sec < 0 || t->tm_sec > 59)
    {
      return false;
    }

  return t->tm_mday >= 1 && t->tm_mday <= days[t->tm_mon] +
         (t->tm_mon == 1 && (t->tm_year % 4) == 0);
}

static int calendar_wday(const struct rtc_time *t)
{
  static const uint16_t before[12] =
    {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};

  /* 2001-01-01 was Monday. Return Sunday = 0. */

  return ((t->tm_year - 101) * 365 + (t->tm_year - 101) / 4 +
          before[t->tm_mon] + t->tm_mday +
          (t->tm_mon > 1 && (t->tm_year % 4) == 0)) % 7;
}

static bool calendar_source(void)
{
  return (getreg32(PMUC_CR) & PMUC_SEL_LXT) &&
         (getreg32(PMUC_LXT_CR) & (1u << 31)) &&
         getreg32(RTC_PSCLR) == RTC_DIV_32768 &&
         !(getreg32(RTC_CR) & (CAL_BYPASS | CAL_FMT12));
}

static int calendar_read(struct rtc_lowerhalf_s *lower, struct rtc_time *t)
{
  irqstate_t flags;
  uint32_t date;
  uint32_t time;
  uint32_t verify;
  unsigned int budget = 100000;
  int ret = -ENODATA;

  if (!t)
    {
      return -EINVAL;
    }

  flags = up_irq_save();
  if (!calendar_source() ||
      (getreg32(RTC_ISR) & (RTC_INITS | RTC_INIT)) != RTC_INITS)
    {
      goto out;
    }

  /* The HCPU mirror uses DR[30] for sync and DR[31] for invalid data.
   * Reject a transition over midnight or a torn TR read.
   */

  do
    {
      if (!--budget)
        {
          ret = -ETIMEDOUT;
          goto out;
        }

      date = getreg32(CAL_HCPU_DR);
      time = getreg32(CAL_HCPU_TR);
      verify = getreg32(CAL_HCPU_DR);
    }
  while ((date & (CAL_RSF | CAL_ERR)) != CAL_RSF || date != verify ||
         ((time ^ getreg32(CAL_HCPU_TR)) >> 11) != 0);

  if (date & CAL_CENTURY)
    {
      goto out;
    }

  memset(t, 0, sizeof(*t));
  t->tm_year = from_bcd((date >> 16) & 255u) + 100;
  t->tm_mon  = from_bcd((date >> 8) & 31u) - 1;
  t->tm_mday = from_bcd(date & 63u);
  t->tm_hour = from_bcd((time >> 25) & 63u);
  t->tm_min  = from_bcd((time >> 18) & 127u);
  t->tm_sec  = from_bcd((time >> 11) & 127u);
  if (sf32_calendar_valid(t))
    {
      t->tm_wday = calendar_wday(t);
      ret = OK;
    }

out:
  up_irq_restore(flags);
  return ret;
}

static int calendar_write(struct rtc_lowerhalf_s *lower,
                          const struct rtc_time *t)
{
  irqstate_t flags;
  uint32_t tr;
  uint32_t dr;
  uint32_t wd;
  unsigned int budget = 200000;
  int ret = -EBUSY;

  if (!sf32_calendar_valid(t))
    {
      return -EINVAL;
    }

  wd = calendar_wday(t);
  dr = (to_bcd(t->tm_year - 100) << 16) | ((wd ? wd : 7u) << 13) |
       (to_bcd(t->tm_mon + 1) << 8) | to_bcd(t->tm_mday);
  tr = (to_bcd(t->tm_hour) << 25) | (to_bcd(t->tm_min) << 18) |
       (to_bcd(t->tm_sec) << 11);

  /* Serialized with sf32_rtc_arm on this single HCPU. No writes while
   * another clock user is active. Never touch the backup registers.
   */

  flags = up_irq_save();
  if (!calendar_source())
    {
      ret = -ENODEV;
      goto out;
    }

  if ((getreg32(RTC_CR) & (RTC_WUTE | RTC_WUTIE | RTC_ALRME | RTC_ALRMIE)) ||
      (getreg32(RTC_ISR) & (RTC_INIT | RTC_ALRMF | RTC_WUTF)) ||
      (getreg32(PMUC_WER) & PMUC_RTC) || (getreg32(PMUC_CR) & PMUC_HIBER))
    {
      goto out;
    }

  ret = -ETIMEDOUT;
  modifyreg32(RTC_ISR, 0, RTC_INIT);
  while (!(getreg32(RTC_ISR) & RTC_INITF))
    {
      if (!--budget)
        {
          modifyreg32(RTC_ISR, RTC_INIT, 0);
          goto out;
        }
    }

  putreg32(tr, CAL_TR);
  putreg32(dr, CAL_DR);
  modifyreg32(RTC_ISR, RTC_INIT, 0);
  putreg32(RTC_DIV_32768, RTC_PSCLR);
  modifyreg32(RTC_ISR, RTC_RSF, 0);
  while (!(getreg32(RTC_ISR) & RTC_RSF))
    {
      if (!--budget)
        {
          goto out;
        }
    }

  ret = OK;
out:
  up_irq_restore(flags);
  return ret;
}

static bool calendar_set(struct rtc_lowerhalf_s *lower)
{
  struct rtc_time t;
  return calendar_read(lower, &t) == OK;
}

static const struct rtc_ops_s g_ops =
{
  .rdtime = calendar_read,
  .settime = calendar_write,
  .havesettime = calendar_set
};

static struct rtc_lowerhalf_s g_calendar = {.ops = &g_ops};

int up_rtc_initialize(void)
{
  /* The scheduler seeds CLOCK_REALTIME before board_app_initialize.
   * A cold boot with no valid calendar does not create a made-up date.
   */

  up_rtc_set_lowerhalf(&g_calendar, false);
  return OK;
}

int sf32_calendar_register(void)
{
  return rtc_initialize(0, &g_calendar);
}
