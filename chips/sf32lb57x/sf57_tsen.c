/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x HCPU die thermometer. Register layout from SF32LB57x CMSIS,
 * power sequence and conversion formula from UM5701 section 8.2.
 * Some parts never signal completion, including with the vendor HAL.
 * A failed conversion must not publish stale data to uORB.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/signal.h>
#include <nuttx/sensors/sensor.h>
#include <nuttx/wqueue.h>
#include <arch/chip/perf.h>
#include <errno.h>
#include <string.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#define TSEN_CTRL         0x50089000u
#define TSEN_HW           0x50089004u
#define TSEN_THD          0x50089008u
#define TSEN_IRQ_MASKS    0x00070070u
#define TSEN_DATA         0x5008900cu
#define TSEN_IRQ          0x50089010u
#define TSEN_PU           (1u << 0)
#define TSEN_RSTB         (1u << 1)
#define TSEN_RUN          (1u << 2)
#define TSEN_SIGNATURE    (1u << 8)
#define TSEN_SERIAL       (1u << 9)
#define TSEN_EN           (1u << 11)
#define TSEN_DIV          (63u << 12)
#define TSEN_CLEAR        7u
#define TSEN_DONE         (1u << 8)
#define TSEN_RCC          (1u << 23)
#define RCC_RSTR2         (SF57_RCC + 0x04u)
#define RCC_ECR2          (SF57_RCC + 0x1cu)
#define HPSYS_ANAU_CR     0x5000b044u
#define ANAU_BG           (1u << 0)

/* Upper-half lock serializes reads and activation. A blocking reader gets
 * a request to fetch once per second. Nonblocking reads convert on demand.
 * No sampling occurs while the device is idle.
 */

static struct work_s g_notify;
static bool g_active;

static void tsen_notify(FAR void *arg)
{
  FAR struct sensor_lowerhalf_s *lower = arg;

  lower->sensor_lock(lower->priv);
  if (g_active && work_available(&g_notify))
    {
      lower->notify_event(lower->priv);
      work_queue(LPWORK, &g_notify, tsen_notify, lower, SEC2TICK(1));
    }

  lower->sensor_unlock(lower->priv);
}

static int tsen_activate(FAR struct sensor_lowerhalf_s *lower,
                         FAR struct file *filep, bool enable)
{
  int ret = OK;

  if (enable)
    {
      ret = work_queue(LPWORK, &g_notify, tsen_notify, lower, 0);
      g_active = ret >= 0;
    }
  else
    {
      g_active = false;
      work_cancel(LPWORK, &g_notify);
    }

  return ret;
}

static int tsen_fetch(FAR struct sensor_lowerhalf_s *lower,
                      FAR struct file *filep, FAR char *buf, size_t len)
{
  struct sensor_temp sample;
  uint32_t pclk;
  uint32_t div;
  uint32_t ctrl;
  uint32_t raw;
  int ret = -ETIMEDOUT;

  if (len < sizeof(sample))
    {
      return -EINVAL;
    }

  /* PCLK1 tracks HCLK. Select 1 or 2 MHz without overflowing DIV. */

  pclk = sf57_hclk_hz() >> ((getreg32(SF57_RCC_CFGR) >> 8) & 7u);
  div = pclk / (pclk <= 63000000u ? 1000000u : 2000000u);
  if (div == 0 || div > 63)
    {
      return -ERANGE;
    }

  putreg32(TSEN_RCC, SF57_RCC_ESR2);
  modifyreg32(HPSYS_ANAU_CR, 0, ANAU_BG);
  modifyreg32(TSEN_HW, 3u, 0);  /* Software trigger, retain pulse widths */
  ctrl = getreg32(TSEN_CTRL) & ~(TSEN_DIV | TSEN_RUN | TSEN_EN |
                                TSEN_PU | TSEN_SIGNATURE | TSEN_SERIAL);
  ctrl |= (div << 12) | TSEN_RSTB;
  putreg32(ctrl | TSEN_EN, TSEN_CTRL);
  modifyreg32(TSEN_CTRL, 0, TSEN_PU);
  up_udelay(250);
  modifyreg32(TSEN_CTRL, TSEN_RSTB, 0);
  up_udelay(250);
  modifyreg32(TSEN_CTRL, 0, TSEN_RSTB);
  up_udelay(125);

  /* A power-up transient can set DONE before RUN. Acknowledge it
   * after reset, preserving interrupt masks. Only accept a new DONE.
   */

  modifyreg32(TSEN_IRQ, 0, TSEN_CLEAR);
  if (getreg32(TSEN_IRQ) & TSEN_DONE)
    {
      ret = -EIO;
      goto out;
    }

  modifyreg32(TSEN_CTRL, 0, TSEN_RUN);
  for (unsigned int i = 0; i < 12; i++)
    {
      ret = nxsig_usleep(1000);
      if (ret < 0)
        {
          break;
        }

      ret = -ETIMEDOUT;
      if (getreg32(TSEN_IRQ) & TSEN_DONE)
        {
          raw = getreg32(TSEN_DATA) & 0xfffu;
          memset(&sample, 0, sizeof(sample));
          sample.temperature = ((float)raw + 3000.0f) *
                               (749.2916f / 10100.0f) - 277.5391f;
          if (sample.temperature < -40.0f || sample.temperature > 125.0f)
            {
              ret = -ERANGE;
              break;
            }

          sample.timestamp = sensor_get_timestamp();
          memcpy(buf, &sample, sizeof(sample));
          ret = sizeof(sample);
          break;
        }
    }

out:
  /* BUSY may remain asserted after a timeout. Reset only TSEN. Leave
   * GPADC, shared bandgap, VBAT and clock tree untouched.
   */

  putreg32(ctrl, TSEN_CTRL);
  modifyreg32(TSEN_IRQ, 0, TSEN_CLEAR);
  if (ret < 0)
    {
      uint32_t masks = getreg32(TSEN_IRQ) & TSEN_IRQ_MASKS;
      uint32_t widths = getreg32(TSEN_HW) & ~3u;
      uint32_t limits = getreg32(TSEN_THD);

      modifyreg32(RCC_RSTR2, 0, TSEN_RCC);
      modifyreg32(RCC_RSTR2, TSEN_RCC, 0);
      putreg32(ctrl, TSEN_CTRL);
      putreg32(widths, TSEN_HW);
      putreg32(limits, TSEN_THD);
      putreg32(masks | TSEN_CLEAR, TSEN_IRQ);
    }

  putreg32(TSEN_RCC, RCC_ECR2);
  return ret;
}

static const struct sensor_ops_s g_tsen_ops =
{
  .activate = tsen_activate,
  .fetch = tsen_fetch
};

static struct sensor_lowerhalf_s g_tsen =
{
  .type = SENSOR_TYPE_TEMPERAUTRE,
  .ops = &g_tsen_ops
};

int sf57_tsen_initialize(void)
{
  return sensor_register(&g_tsen, 0);
}
