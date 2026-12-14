/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 EPD, relative RTC wake from a destructive Hibernate cycle.
 * Only the cooperating calendar driver may share RTC. Do not use BKP,
 * change the calendar, or conflate an LPTIM1 wake with an RTC reboot.
 */

#include <nuttx/config.h>
#include <errno.h>
#include <stdio.h>
#include "arm_internal.h"
#include "sf32lb57x/sf32lb57_pm.h"

static struct
{
  uint32_t cr;
  uint32_t wsr;
  uint32_t wer;
  uint32_t rtc;
  uint32_t isr;
  uint32_t count;
} g_boot;

static int rtc_wait(uint32_t mask, uint32_t value)
{
  /* Bound even the case where the crystal or GTIM has stopped. */

  uint32_t budget = 200000;
  while ((getreg32(RTC_ISR) & mask) != value)
    {
      if (--budget == 0)
        {
          return -ETIMEDOUT;
        }
    }

  return OK;
}

void sf32_rtc_disarm(void)
{
  modifyreg32(PMUC_WER, PMUC_RTC, 0);
  modifyreg32(RTC_CR, RTC_WUTE | RTC_WUTIE, 0);
  rtc_wait(RTC_WUTWF, RTC_WUTWF);
  modifyreg32(RTC_ISR, RTC_WUTF, 0);
}

void sf32_rtc_boot(void)
{
  /* Called after epd_quiet has put each enable back in its safe state.
   * PMUC and RTC survive. Snapshot before acknowledging a one-shot wake.
   */

  g_boot.cr = getreg32(PMUC_CR);
  g_boot.wsr = getreg32(PMUC_WSR);
  g_boot.wer = getreg32(PMUC_WER);
  g_boot.rtc = getreg32(RTC_CR);
  g_boot.isr = getreg32(RTC_ISR);
  g_boot.count = getreg32(RTC_WUTR);
  if (g_boot.cr & PMUC_HIBER)
    {
      modifyreg32(PMUC_CR, PMUC_HIBER, 0);
      if ((g_boot.wer & (PMUC_PA34 | PMUC_RTC)) == (PMUC_PA34 | PMUC_RTC) &&
          (g_boot.rtc & RTC_WUTE))
        {
          /* Our combined one-shot. Never leave a held key re-arming
           * Hibernate after a key or timer boot.
           */
          modifyreg32(PMUC_WER, PMUC_PA34, 0);
          putreg32(PMUC_PA34, PMUC_WCR);
        }
      putreg32(EPD_HOLD1, PMUC_PRCR1);
      putreg32(EPD_HOLD2 | PMUC_HOLD_SB, PMUC_PRCR2);
    }

  if ((g_boot.wer & PMUC_RTC) && (g_boot.rtc & RTC_WUTE))
    {
      sf32_rtc_disarm();
    }
}

void sf32_rtc_report(void)
{
  bool wake = (g_boot.cr & PMUC_HIBER) && (g_boot.wsr & PMUC_RTC) &&
              (g_boot.wer & PMUC_RTC) && (g_boot.isr & RTC_WUTF) &&
              (g_boot.rtc & RTC_WUTE);

  bool key = (g_boot.cr & PMUC_HIBER) &&
             (g_boot.wsr & g_boot.wer & PMUC_PA34);
  const char *why = key ? (wake ? "both" : "key") : (wake ? "rtc" : "other");
  printf("HIB wake=%s boot=%08lx src=%08lx wer=%08lx rtc=%08lx "
         "flags=%08lx wut=%lu\n", why, g_boot.cr,
         g_boot.wsr, g_boot.wer, g_boot.rtc, g_boot.isr, g_boot.count);
  printf("RTC cr=%08lx isr=%08lx ps=%08lx pmu=%08lx we=%08lx ws=%08lx\n",
         getreg32(RTC_CR), getreg32(RTC_ISR), getreg32(RTC_PSCLR),
         getreg32(PMUC_CR), getreg32(PMUC_WER), getreg32(PMUC_WSR));
}

int sf32_rtc_arm(unsigned int seconds)
{
  uint32_t cr = getreg32(RTC_CR);
  uint32_t status = getreg32(RTC_ISR);
  uint32_t wer = getreg32(PMUC_WER);
  uint32_t count;
  uint32_t select;
  int ret;

  if (!(getreg32(PMUC_CR) & PMUC_SEL_LXT) ||
      !(getreg32(PMUC_LXT_CR) & (1u << 31)) ||
      getreg32(RTC_PSCLR) != RTC_DIV_32768 || sf32_timer_hz() != 32768)
    {
      return -ENODEV;
    }

  if ((cr & (RTC_ALRME | RTC_ALRMIE | RTC_WUTE | RTC_WUTIE)) ||
      (status & (RTC_INIT | RTC_ALRMF | RTC_WUTF)) ||
      (getreg32(PMUC_CR) & PMUC_HIBER) || (wer & PMUC_RTC))
    {
      return -EBUSY;
    }

  /* The reset prescaler alone does not start the calendar. Enter and
   * leave INIT on the first request only. Wait for shadow sync before
   * arming, even when a previous boot has started the clock.
   */

  if (!(status & RTC_INITS))
    {
      modifyreg32(RTC_ISR, 0, RTC_INIT);
      ret = rtc_wait(RTC_INITF, RTC_INITF);
      modifyreg32(RTC_ISR, RTC_INIT, 0);
      if (ret < 0)
        {
          return ret;
        }

      putreg32(RTC_DIV_32768, RTC_PSCLR);
    }

  ret = rtc_wait(RTC_RSF | RTC_WUTWF, RTC_RSF | RTC_WUTWF);
  if (ret < 0)
    {
      return ret;
    }

  /* 18-bit WUT. Use 256 Hz for up to 1024 s, then the 1 Hz output
   * of divider B. Both clocks use a reload value of ticks minus one.
   * Allow one additional clock period for the initial edge.
   */

  select = seconds <= 1024 ? RTC_SUBSEC : 0;
  count = (select ? seconds * 256u : seconds) - 1u;
  cr = (cr & ~RTC_SUBSEC) | select;
  putreg32(cr, RTC_CR);
  putreg32(count, RTC_WUTR);
  putreg32(wer | PMUC_RTC, PMUC_WER);
  putreg32(cr | RTC_WUTE | RTC_WUTIE, RTC_CR);
  ret = rtc_wait(RTC_WUTWF, 0);
  if (ret < 0 || getreg32(RTC_WUTR) != count ||
      (getreg32(RTC_CR) & (RTC_WUTE | RTC_WUTIE | RTC_SUBSEC)) !=
      (RTC_WUTE | RTC_WUTIE | select) ||
      !(getreg32(PMUC_WER) & PMUC_RTC) || (getreg32(PMUC_WSR) & PMUC_RTC))
    {
      sf32_rtc_disarm();
      return ret < 0 ? ret : -EIO;
    }

  return OK;
}
