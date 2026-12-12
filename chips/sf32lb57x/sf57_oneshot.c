/* SPDX-License-Identifier: Apache-2.0 */

/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_oneshot.c
 *
 * LPTIM1 hardware oneshot timer lower-half for the SF32LB57x HCPU.
 *
 * LPTIM1 runs from the internal low-power oscillator (CFGR.CKSEL = 0,
 * CFGR.INTCKSEL = 0), which is what makes it a low-power timer: it keeps
 * counting while the rest of the HCPU domain is idle.  24-bit auto-reload
 * gives ~96 us resolution at 10 kHz, versus the 10 ms system tick, and up to
 * 1677 s of delay with the prescaler at /1 (about 59 h with /128).
 *
 * The LP oscillator is an on-chip RC with an unknown absolute frequency, so it
 * is calibrated once during board initialization against the 1 MHz SysTick,
 * which is derived from the 48 MHz crystal.  The system tick counter provides
 * whole periods and the SysTick down-counter interpolates the sub-period part,
 * so the measurement error is below 0.25 %.
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <assert.h>

#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/clock.h>
#include <nuttx/timers/oneshot.h>

#include "arm_internal.h"
#include "nvic.h"

#if defined(CONFIG_ONESHOT) && !defined(CONFIG_ONESHOT_COUNT)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#include "sf57_lptim.h"

/* Calibration: measure the LP oscillator over 5 system ticks and interpolate
 * with the 1 MHz SysTick down counter.  The SysTick reload value is 9999 on
 * this board, i.e. 10000 counts per 10 ms period.
 */

#define SF57_CAL_TICKS        5u
#define SF57_CAL_DEFAULT_HZ   10000u      /* LRC10 fallback */
#define SF57_CAL_MIN_HZ       1000u
#define SF57_CAL_MAX_HZ       200000u

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_oneshot_s
{
  struct oneshot_lowerhalf_s lower;    /* Must be first */
  volatile bool              running;
  uint32_t                   reload;   /* ARR value of the active delay */
  uint32_t                   last_arr; /* armed period or frozen elapsed count */
  uint32_t                   hz;       /* calibrated LP clock frequency */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct sf57_oneshot_s g_sf57_oneshot;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Calibrate the LPTIM LP clock against the 1 MHz SysTick counter.  Called once
 * from initialize(), with interrupts enabled, so the system tick advances.
 */

static uint32_t sf57_lptim_calibrate(void)
{
  irqstate_t flags;
  clock_t    t0;
  clock_t    t1;
  uint32_t   reload;
  uint32_t   cur0;
  uint32_t   cur1;
  uint32_t   lptim0;
  uint32_t   lptim1;
  uint64_t   systick_counts;
  uint64_t   lptim_counts;
  uint32_t   hz;

  flags = up_irq_save();

  sf57_lptim_disable();
  putreg32(0, SF57_LPTIM_CFGR);          /* internal LP clock, prescaler /1 */

  if (sf57_lptim_countreset() < 0)
    {
      up_irq_restore(flags);
      return SF57_CAL_DEFAULT_HZ;
    }

  putreg32(LPTIM_CR_ENABLE, SF57_LPTIM_CR);
  putreg32(LPTIM_ARR_MAX, SF57_LPTIM_ARR);
  putreg32(LPTIM_CR_ENABLE | LPTIM_CR_CNTSTRT, SF57_LPTIM_CR);

  reload = getreg32(NVIC_SYSTICK_RELOAD) & LPTIM_ARR_MAX;

  t0     = clock_systime_ticks();
  cur0   = getreg32(NVIC_SYSTICK_CURRENT) & LPTIM_ARR_MAX;
  lptim0 = sf57_lptim_count();

  /* The measurement window must run with interrupts enabled, otherwise the
   * system tick can never advance.
   */

  up_irq_restore(flags);

  while ((clock_systime_ticks() - t0) < SF57_CAL_TICKS)
    {
    }

  flags = up_irq_save();

  cur1   = getreg32(NVIC_SYSTICK_CURRENT) & LPTIM_ARR_MAX;
  t1     = clock_systime_ticks();
  lptim1 = sf57_lptim_count();

  sf57_lptim_disable();

  up_irq_restore(flags);

  /* Whole system-tick periods plus the sub-period part measured with the
   * 1 MHz SysTick down counter (it reloads every system tick, so only the
   * difference of the two samples is used).
   */

  systick_counts = ((uint64_t)(t1 - t0) * (uint64_t)(reload + 1)) +
                   (int64_t)cur0 - (int64_t)cur1;
  lptim_counts   = ((uint64_t)lptim1 - (uint64_t)lptim0) & LPTIM_ARR_MAX;

  if (lptim_counts == 0 || systick_counts == 0)
    {
      return SF57_CAL_DEFAULT_HZ;
    }

  hz = (uint32_t)((lptim_counts * 1000000ull) / systick_counts);

  if (hz < SF57_CAL_MIN_HZ || hz > SF57_CAL_MAX_HZ)
    {
      return SF57_CAL_DEFAULT_HZ;
    }

  return hz;
}

static void sf57_lptim_stop(void)
{
  sf57_lptim_disable();
  g_sf57_oneshot.running = false;
}

/* LPTIM1 interrupt handler: the auto-reload/overflow event fires once the
 * programmed delay has elapsed in single (one-shot) mode.
 */

static int sf57_lptim_isr(int irq, FAR void *context, FAR void *arg)
{
  FAR struct sf57_oneshot_s *priv = &g_sf57_oneshot;
  FAR oneshot_callback_t callback = NULL;
  FAR void *cbarg = NULL;
  uint32_t status;

  status = getreg32(SF57_LPTIM_ISR);

  if ((status & LPTIM_ISR_OF) != 0)
    {
      /* Stop first, then clear the flag, then publish the state change. */

      sf57_lptim_disable();
      priv->running = false;

      callback = priv->lower.callback;
      cbarg    = priv->lower.arg;

      if (callback != NULL)
        {
          callback(&priv->lower, cbarg);
        }
    }
  else
    {
      /* Spurious or foreign event: clear whatever is set. */

      putreg32(status, SF57_LPTIM_ICR);
    }

  return OK;
}

static int sf57_oneshot_maxdelay(FAR struct oneshot_lowerhalf_s *lower,
                                 FAR struct timespec *ts)
{
  uint32_t hz = g_sf57_oneshot.hz;

  if (ts == NULL)
    {
      return -EINVAL;
    }

  if (hz == 0)
    {
      hz = SF57_CAL_DEFAULT_HZ;
    }

  ts->tv_sec  = (time_t)(LPTIM_ARR_MAX / hz);
  ts->tv_nsec = (long)(((uint64_t)(LPTIM_ARR_MAX % hz) * 1000000000ull) / hz);
  return OK;
}

static int sf57_oneshot_start(FAR struct oneshot_lowerhalf_s *lower,
                              FAR const struct timespec *ts)
{
  FAR struct sf57_oneshot_s *priv = &g_sf57_oneshot;
  uint64_t counts;
  uint32_t hz;
  uint32_t max_sec;
  irqstate_t flags;
  int ret;

  if (ts == NULL || ts->tv_sec < 0 || ts->tv_nsec < 0 ||
      ts->tv_nsec >= 1000000000L)
    {
      return -EINVAL;
    }

  hz = priv->hz;
  if (hz == 0)
    {
      return -EAGAIN;                  /* calibration has not run yet */
    }

  /* Bound the seconds before multiplying so huge inputs cannot wrap. */

  max_sec = LPTIM_ARR_MAX / hz;
  if ((uint64_t)ts->tv_sec > max_sec)
    {
      return -EINVAL;
    }

  counts = (uint64_t)ts->tv_sec * hz +
           ((uint64_t)ts->tv_nsec * hz + 999999999ull) / 1000000000ull;

  if (counts == 0)
    {
      counts = 1;                     /* shortest async trigger */
    }
  else if (counts > LPTIM_ARR_MAX)
    {
      return -EINVAL;
    }

  flags = up_irq_save();

  /* Vendor order: disable, configure, reset counter, clear flags, enable the
   * interrupt, enable the peripheral, load ARR, then start single-shot.
   */

  sf57_lptim_disable();

  putreg32(0, SF57_LPTIM_CFGR);       /* internal LP clock, prescaler /1 */

  ret = sf57_lptim_countreset();
  if (ret < 0)
    {
      sf57_lptim_stop();
      up_irq_restore(flags);
      return ret;
    }

  putreg32(LPTIM_ICR_OFCLR, SF57_LPTIM_ICR);
  putreg32(LPTIM_IER_OFIE, SF57_LPTIM_IER);
  putreg32(LPTIM_CR_ENABLE, SF57_LPTIM_CR);
  putreg32((uint32_t)counts, SF57_LPTIM_ARR);
  putreg32(LPTIM_CR_ENABLE | LPTIM_CR_SNGSTRT, SF57_LPTIM_CR);

  priv->reload    = (uint32_t)counts;
  priv->last_arr  = (uint32_t)counts;
  priv->running   = true;

  up_irq_restore(flags);
  return OK;
}

static int sf57_oneshot_cancel(FAR struct oneshot_lowerhalf_s *lower,
                               FAR struct timespec *ts)
{
  FAR struct sf57_oneshot_s *priv = &g_sf57_oneshot;
  uint32_t remaining = 0;
  uint32_t hz;
  irqstate_t flags;

  flags = up_irq_save();
  hz = priv->hz ? priv->hz : SF57_CAL_DEFAULT_HZ;
  if (priv->running)
    {
      /* Sample before stopping: disable clears the latched overflow. */
      uint32_t elapsed = sf57_lptim_count();
      if ((getreg32(SF57_LPTIM_ISR) & LPTIM_ISR_OF) == 0 &&
          elapsed < priv->last_arr)
        {
          remaining = priv->last_arr - elapsed;
        }

      priv->last_arr -= remaining; /* Freeze elapsed time for current(). */
      sf57_lptim_stop();
    }

  up_irq_restore(flags);
  if (ts != NULL)
    {
      ts->tv_sec = remaining / hz;
      ts->tv_nsec = (long)((uint64_t)(remaining % hz) * 1000000000ull / hz);
    }

  return OK;
}

static int sf57_oneshot_current(FAR struct oneshot_lowerhalf_s *lower,
                                FAR struct timespec *ts)
{
  FAR struct sf57_oneshot_s *priv = &g_sf57_oneshot;
  uint32_t counts;
  uint32_t hz;
  irqstate_t flags;
  bool running;

  if (ts == NULL)
    {
      return -EINVAL;
    }

  flags = up_irq_save();

  running = priv->running;
  if (running)
    {
      /* LPTIM counts up from zero, so CNT is the elapsed count.  If the
       * comparison event is already latched, report the completed period.
       */

      if ((getreg32(SF57_LPTIM_ISR) & LPTIM_ISR_OF) != 0)
        {
          counts = priv->last_arr;
        }
      else
        {
          counts = sf57_lptim_count();
        }
    }
  else
    {
      /* Elapsed at cancel, or the complete interval after expiry. */
      counts = priv->last_arr;
    }

  hz = priv->hz ? priv->hz : SF57_CAL_DEFAULT_HZ;

  up_irq_restore(flags);

  ts->tv_sec  = (time_t)(counts / hz);
  ts->tv_nsec = (long)(((uint64_t)(counts % hz) * 1000000000ull) / hz);
  return OK;
}

static const struct oneshot_operations_s g_sf57_oneshot_ops =
{
  .max_delay = sf57_oneshot_maxdelay,
  .start     = sf57_oneshot_start,
  .cancel    = sf57_oneshot_cancel,
  .current   = sf57_oneshot_current,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: sf57_oneshot_initialize
 *
 * Description:
 *   Initialize the LPTIM1 hardware oneshot timer and calibrate its LP clock.
 *   Called from board_app_initialize() with interrupts enabled.
 *
 * Returned Value:
 *   A oneshot lower-half instance, or NULL if the interrupt could not be
 *   attached.
 *
 ****************************************************************************/

FAR struct oneshot_lowerhalf_s *sf57_oneshot_initialize(void)
{
  int ret;

  g_sf57_oneshot.hz        = 0;
  g_sf57_oneshot.running   = false;
  g_sf57_oneshot.reload    = 0;
  g_sf57_oneshot.last_arr  = 0;
  g_sf57_oneshot.lower.ops = &g_sf57_oneshot_ops;

  sf57_lptim_disable();

  ret = irq_attach(SF57_LPTIM_IRQ, sf57_lptim_isr, NULL);
  if (ret < 0)
    {
      return NULL;
    }

  up_enable_irq(SF57_LPTIM_IRQ);

  /* Calibrate once, with interrupts enabled, before the device is published.
   * start() then only uses the cached frequency.
   */

  g_sf57_oneshot.hz = sf57_lptim_calibrate();

  return &g_sf57_oneshot.lower;
}

#endif /* CONFIG_ONESHOT && !CONFIG_ONESHOT_COUNT */
