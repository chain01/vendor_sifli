/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_wdt.c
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

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <nuttx/arch.h>
#include <nuttx/timers/watchdog.h>

#include "arm_internal.h"

#if defined(CONFIG_SF57_WDT) && defined(CONFIG_WATCHDOG)

#define SF57_WDT_CLOCK_IMPLEMENTATION
#include "sf57_wdt_clock.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* IWDT, not WDT1: on the 57x only the independent watchdog can reset
 * the whole chip and have PMUC latch a reboot cause.
 */
#define SF57_WDT_BASE       0x500cc000u /* SF57_IWDT */
#define SF57_WDT_CVR0       (SF57_WDT_BASE + 0x00)
#define SF57_WDT_CVR1       (SF57_WDT_BASE + 0x04)
#define SF57_WDT_CR         (SF57_WDT_BASE + 0x08)
#define SF57_WDT_WP         (SF57_WDT_BASE + 0x18)
#define SF57_WDT_CCR        (SF57_WDT_BASE + 0x0c)
#define SF57_WDT_SR         (SF57_WDT_BASE + 0x14)
#define SF57_WDT_CMD_START  0x00000076u
#define SF57_WDT_CMD_STOP   0x00000034u
#define SF57_WDT_ACTIVE     (1u << 2)
#define SF57_WDT_RESPONSE   (1u << 4)
#define SF57_WDT_COUNT_SHIFT 3
#define SF57_WDT_COUNT_MASK 0x00ffffffu
#define SF57_WDT_WP_RELEASE 0x51ff8621u
#define SF57_WDT_WAIT       50000000u
#define SF57_PMUC_WER       0x500ca004u
#define SF57_PMUC_WER_IWDT  (1u << 17)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_wdt_lowerhalf_s
{
  struct watchdog_lowerhalf_s lower;
  uint32_t hz;
  uint32_t timeout;
  uint32_t reload;
  uint32_t reload2;
  bool started;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct sf57_wdt_lowerhalf_s g_sf57_wdt;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int sf57_wdt_wait_active(bool active)
{
  for (uint32_t n = 0; n < SF57_WDT_WAIT; n++)
    {
      bool state = (getreg32(SF57_WDT_SR) & SF57_WDT_ACTIVE) != 0;
      if (state == active) return OK;
    }

  return -ETIMEDOUT;
}

static void sf57_wdt_program(void)
{
  putreg32(SF57_WDT_WP_RELEASE, SF57_WDT_WP);
  modifyreg32(SF57_WDT_CR, SF57_WDT_RESPONSE, 0);
  putreg32(g_sf57_wdt.reload, SF57_WDT_CVR0);
  putreg32(g_sf57_wdt.reload2, SF57_WDT_CVR1);
}

static int sf57_wdt_restart(FAR struct sf57_wdt_lowerhalf_s *priv)
{
  if (priv->hz == 0)
    {
      int hz = sf57_wdt_frequency();
      if (hz < 0) return hz;
      priv->hz = (uint32_t)hz;
      priv->reload = priv->hz; /* Default period is one second. */
    }

  sf57_wdt_program();
  putreg32(SF57_WDT_CMD_START, SF57_WDT_CCR);
  int ret = sf57_wdt_wait_active(true);
  if (ret == OK) priv->started = true;
  return ret;
}

static int sf57_wdt_start(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct sf57_wdt_lowerhalf_s *priv =
    (FAR struct sf57_wdt_lowerhalf_s *)lower;

  return sf57_wdt_restart(priv);
}

static int sf57_wdt_stop(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct sf57_wdt_lowerhalf_s *priv =
    (FAR struct sf57_wdt_lowerhalf_s *)lower;

  putreg32(SF57_WDT_CMD_STOP, SF57_WDT_CCR);
  int ret = sf57_wdt_wait_active(false);
  if (ret == OK) priv->started = false;
  return ret;
}

static int sf57_wdt_keepalive(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct sf57_wdt_lowerhalf_s *priv =
    (FAR struct sf57_wdt_lowerhalf_s *)lower;

  /* STOP and a delayed ping can arrive through different descriptors.
   * KEEPALIVE must never arm a stopped system-reset watchdog.
   */

  if (!priv->started || !(getreg32(SF57_WDT_SR) & SF57_WDT_ACTIVE))
    {
      priv->started = false;
      return -EIO;
    }

  return sf57_wdt_restart(priv);
}

static int sf57_wdt_getstatus(FAR struct watchdog_lowerhalf_s *lower,
                              FAR struct watchdog_status_s *status)
{
  FAR struct sf57_wdt_lowerhalf_s *priv =
    (FAR struct sf57_wdt_lowerhalf_s *)lower;
  uint32_t sr;
  uint32_t remaining;
  bool active;

  if (!status) return -EINVAL;
  sr = getreg32(SF57_WDT_SR);
  active = (sr & SF57_WDT_ACTIVE) != 0;
  priv->started = active;
  remaining = (sr >> SF57_WDT_COUNT_SHIFT) & SF57_WDT_COUNT_MASK;
  status->flags = active ? WDFLAGS_ACTIVE | WDFLAGS_RESET : 0;
  status->timeout = priv->timeout;
  status->timeleft = active && priv->hz ?
    (uint32_t)(((uint64_t)remaining * 1000u) / priv->hz) : 0;
  return OK;
}

static int sf57_wdt_settimeout(FAR struct watchdog_lowerhalf_s *lower,
                               uint32_t timeout)
{
  FAR struct sf57_wdt_lowerhalf_s *priv =
    (FAR struct sf57_wdt_lowerhalf_s *)lower;
  uint64_t reload;

  if (timeout == 0) return -EINVAL;
  if (priv->hz == 0)
    {
      int hz = sf57_wdt_frequency();
      if (hz < 0) return hz;
      priv->hz = (uint32_t)hz;
      priv->reload = priv->hz;
    }

  reload = ((uint64_t)timeout * priv->hz + 999u) / 1000u;
  if (reload == 0 || reload > SF57_WDT_COUNT_MASK) return -EINVAL;

  priv->timeout = timeout;
  priv->reload = (uint32_t)reload;

  /* The vendor IWDT example leaves counter 2 at zero; programming it with a
   * second full period multiplies the real timeout and made the XTS watchdog
   * case miss its deadline.  Keep counter 2 at zero (counter 2 stays at
   * zero) so one programmed period is one watchdog period.
   */

  priv->reload2 = 0;
  return priv->started ? sf57_wdt_restart(priv) : OK;
}

static const struct watchdog_ops_s g_sf57_wdt_ops =
{
  .start = sf57_wdt_start,
  .stop = sf57_wdt_stop,
  .keepalive = sf57_wdt_keepalive,
  .getstatus = sf57_wdt_getstatus,
  .settimeout = sf57_wdt_settimeout,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int sf57_wdt_initialize(void)
{
  FAR void *handle;

  g_sf57_wdt.lower.ops = &g_sf57_wdt_ops;
  g_sf57_wdt.timeout = 1000;
  g_sf57_wdt.hz = 0;
  g_sf57_wdt.reload = 0;
  g_sf57_wdt.reload2 = 0;
  g_sf57_wdt.started = false;
  putreg32(SF57_WDT_CMD_STOP, SF57_WDT_CCR);
  putreg32(SF57_WDT_WP_RELEASE, SF57_WDT_WP);

  /* Equivalent to the vendor HAL_PMU_SetWdt(IWDT_BASE): let an IWDT timeout
   * reset the whole chip and let PMUC record it in WSR so that
   * board_reset_cause() can report a watchdog reset.
   */

  putreg32(getreg32(SF57_PMUC_WER) | SF57_PMUC_WER_IWDT, SF57_PMUC_WER);
  modifyreg32(SF57_WDT_CR, SF57_WDT_RESPONSE, 0);

#ifdef CONFIG_WATCHDOG_DEVPATH
  handle = watchdog_register(CONFIG_WATCHDOG_DEVPATH,
                             &g_sf57_wdt.lower);
#else
  handle = watchdog_register("/dev/watchdog0", &g_sf57_wdt.lower);
#endif
  return handle ? OK : -ENOMEM;
}

#endif /* CONFIG_SF57_WDT && CONFIG_WATCHDOG */
