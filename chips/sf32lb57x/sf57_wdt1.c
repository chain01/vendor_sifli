/* SPDX-License-Identifier: Apache-2.0 */

/* SF32LB57x HPSYS watchdog. UM5701 sections 2.2.2 and 9.6: WDT1
 * signals the CPUs and stops in HPSYS deep sleep. Only the separate
 * always-on IWDT has a direct system reset path. Leave the shared
 * clk_wdt source, PMUC wake/reset policy and IWDT entirely alone.
 */

#include <nuttx/config.h>

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <nuttx/arch.h>
#include <nuttx/timers/watchdog.h>

#include "arm_internal.h"

#if defined(CONFIG_SF57_WDT1) && defined(CONFIG_WATCHDOG)

#ifndef CONFIG_SF57_WDT
#  define SF57_WDT_CLOCK_IMPLEMENTATION
#endif
#include "sf57_wdt_clock.h"

#define WDT1_CVR0        0x50094000u
#define WDT1_CVR1        0x50094004u
#define WDT1_CR          0x50094008u
#define WDT1_CCR         0x5009400cu
#define WDT1_SR          0x50094014u
#define WDT1_WP          0x50094018u
#define WDT1_FG          0x5009401cu

#define WDT1_COUNT_MAX   0x00ffffffu
#define WDT1_RESPONSE    (1u << 4)
#define WDT1_PREINT      (0xffu << 5)
#define WDT1_START       0x76u
#define WDT1_STOP        0x34u
#define WDT1_ACTIVE      (1u << 2)
#define WDT1_COUNT_SHIFT 3
#define WDT1_PROTECTED   (1u << 31)
#define WDT1_UNLOCK      0x51ff8621u
#define WDT1_LOCK        0x58ab99fcu
#define WDT1_SYNC_CLR    (1u << 2)
#define WDT1_SYNC        (1u << 3)
#define WDT1_BUSY        (1u << 4)

struct sf57_wdt1_s
{
  struct watchdog_lowerhalf_s lower;
  uint32_t hz;
  uint32_t timeout;
  bool owned;
};

static bool wdt1_active(void)
{
  return (getreg32(WDT1_SR) & WDT1_ACTIVE) != 0;
}

/* On the 57x WDT1, FG.SYNC can stay zero for an accepted command.
 * Check ACTIVE for state transitions. For a live reload also verify
 * that the counter jumped to the new period, even without SYNC.
 */

static int wdt1_command(uint32_t cmd)
{
  uint32_t before = getreg32(WDT1_SR);
  uint32_t old = (before >> WDT1_COUNT_SHIFT) & WDT1_COUNT_MAX;
  uint32_t target = getreg32(WDT1_CVR0) & WDT1_COUNT_MAX;

  putreg32(WDT1_SYNC_CLR, WDT1_FG);
  putreg32(cmd, WDT1_CCR);
  for (int i = 0; i < 400; i++)
    {
      uint32_t sr = getreg32(WDT1_SR);
      uint32_t count = (sr >> WDT1_COUNT_SHIFT) & WDT1_COUNT_MAX;
      uint32_t fg = getreg32(WDT1_FG);

      if ((fg & WDT1_BUSY) == 0 &&
          ((sr & WDT1_ACTIVE) != 0) == (cmd == WDT1_START))
        {
          if (cmd == WDT1_STOP || (fg & WDT1_SYNC) != 0 ||
              (count <= target && (count > old || old > target ||
                                   target - count <= 2)))
            {
              return OK;
            }
        }

      up_udelay(5);
    }

  return -ETIMEDOUT;
}

/* The NuttX watchdog upper half serializes calls. Preserve any write
 * protection in effect on entry. A zero reload means no configuration
 * change (keepalive or stop).
 */

static int wdt1_issue(struct sf57_wdt1_s *priv, uint32_t cmd, uint32_t reload)
{
  uint32_t previous = 0;
  bool active = wdt1_active();
  bool locked;
  int ret;

  if ((active && !priv->owned) || (getreg32(WDT1_FG) & WDT1_BUSY) != 0)
    {
      return -EBUSY;
    }

  locked = (getreg32(WDT1_WP) & WDT1_PROTECTED) != 0;
  if (locked)
    {
      putreg32(WDT1_UNLOCK, WDT1_WP);
      if ((getreg32(WDT1_WP) & WDT1_PROTECTED) != 0)
        {
          return -EACCES;
        }
    }

  if (reload != 0)
    {
      previous = getreg32(WDT1_CVR0);
      modifyreg32(WDT1_CR, WDT1_RESPONSE | WDT1_PREINT, 0);
      putreg32(reload, WDT1_CVR0);
      putreg32(0, WDT1_CVR1);
    }

  ret = wdt1_command(cmd);
  if (ret < 0 && (getreg32(WDT1_FG) & WDT1_BUSY) == 0)
    {
      /* If an acknowledgement was lost, try to undo a new start or
       * restore the previous period after a live timeout change.
       */

      if (cmd == WDT1_START && !active)
        {
          wdt1_command(WDT1_STOP);
        }
      else if (reload != 0 && reload != previous)
        {
          putreg32(previous, WDT1_CVR0);
          wdt1_command(WDT1_START);
        }
    }

  priv->owned = wdt1_active();
  if (locked)
    {
      putreg32(WDT1_LOCK, WDT1_WP);
    }

  return ret;
}

static int wdt1_configure(struct sf57_wdt1_s *priv, uint32_t ms, bool arm)
{
  uint64_t reload;
  int ret;

  if (ms == 0)
    {
      return -EINVAL;
    }

  if (priv->hz == 0)
    {
      ret = sf57_wdt_frequency();
      if (ret < 0)
        {
          return ret;
        }
      priv->hz = (uint32_t)ret;
    }

  reload = ((uint64_t)ms * priv->hz + 999) / 1000;
  if (reload > WDT1_COUNT_MAX)
    {
      return -EINVAL;
    }

  if (arm)
    {
      ret = wdt1_issue(priv, WDT1_START, (uint32_t)reload);
      if (ret < 0)
        {
          return ret;
        }
    }

  priv->timeout = ms;
  return OK;
}

static int wdt1_start(struct watchdog_lowerhalf_s *lower)
{
  struct sf57_wdt1_s *priv = (struct sf57_wdt1_s *)lower;

  return wdt1_configure(priv, priv->timeout, true);
}

static int wdt1_stop(struct watchdog_lowerhalf_s *lower)
{
  struct sf57_wdt1_s *priv = (struct sf57_wdt1_s *)lower;

  return wdt1_active() ? wdt1_issue(priv, WDT1_STOP, 0) : OK;
}

static int wdt1_keepalive(struct watchdog_lowerhalf_s *lower)
{
  struct sf57_wdt1_s *priv = (struct sf57_wdt1_s *)lower;

  return wdt1_active() ? wdt1_issue(priv, WDT1_START, 0) : -EIO;
}

static int wdt1_settimeout(struct watchdog_lowerhalf_s *lower, uint32_t ms)
{
  return wdt1_configure((struct sf57_wdt1_s *)lower, ms, wdt1_active());
}

static int wdt1_getstatus(struct watchdog_lowerhalf_s *lower,
                          struct watchdog_status_s *status)
{
  struct sf57_wdt1_s *priv = (struct sf57_wdt1_s *)lower;
  uint32_t sr = getreg32(WDT1_SR);
  uint32_t ticks = (sr >> WDT1_COUNT_SHIFT) & WDT1_COUNT_MAX;

  if (status == NULL)
    {
      return -EINVAL;
    }

  status->flags = 0;
  status->timeout = priv->timeout;
  status->timeleft = 0;
  if ((sr & WDT1_ACTIVE) != 0)
    {
      if (!priv->owned)
        {
          return -EBUSY;
        }

      status->flags = WDFLAGS_ACTIVE;
      status->timeleft = (uint64_t)ticks * 1000 / priv->hz;
    }

  return OK;
}

static const struct watchdog_ops_s g_wdt1_ops =
{
  .start = wdt1_start,
  .stop = wdt1_stop,
  .keepalive = wdt1_keepalive,
  .getstatus = wdt1_getstatus,
  .settimeout = wdt1_settimeout,
};

static struct sf57_wdt1_s g_wdt1 =
{
  .lower.ops = &g_wdt1_ops,
  .timeout = 5000,
};

int sf57_wdt1_initialize(void)
{
  /* Never stop an existing ACPU watchdog or arm one at registration. */

  if (wdt1_active() || (getreg32(WDT1_FG) & WDT1_BUSY) != 0)
    {
      return -EBUSY;
    }

  return watchdog_register("/dev/watchdog1", &g_wdt1.lower) ? OK : -ENOMEM;
}

#endif /* CONFIG_SF57_WDT1 && CONFIG_WATCHDOG */
