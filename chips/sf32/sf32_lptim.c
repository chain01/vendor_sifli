/* SPDX-License-Identifier: Apache-2.0 */
/* HCPU tickless time. GTIM runs independently of HCLK, including while
 * sleeping. LPTIM1 is a disposable one-shot, never the time reference.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <arch/board/board.h>
#include <assert.h>
#include <time.h>
#include "arm_internal.h"
#include "nvic.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_pm.h"

#if !defined(CONFIG_SCHED_TICKLESS_ALARM) || \
    !defined(CONFIG_SCHED_TICKLESS_TICK_ARGUMENT) || defined(CONFIG_SMP)
#  error "SF32 LPTIM1 requires uniprocessor tickless alarms with tick arguments"
#endif

#define LP_IRQ SF32_IRQ(SF32_IRQN_LPTIM1)

#ifndef BOARD_BOOT_HCLK_FREQUENCY
#  define BOARD_BOOT_HCLK_FREQUENCY BOARD_HCLK_FREQUENCY
#endif

static uint32_t g_hz;
static uint32_t g_last;
static uint64_t g_cycles;
static volatile uint32_t g_irqs;
static bool g_armed;
#ifdef CONFIG_SF32_PM
static bool g_early;
#endif
static clock_t g_deadline;

/* All accesses to the 64-bit extension run with interrupts masked.
 * Even with no user timeouts a maintenance alarm runs well before GTIM
 * wraps. Unsigned subtraction covers a rollover between observations.
 */

static uint64_t sample_cycles(void)
{
  uint32_t now = getreg32(HP_GTIM);
  g_cycles += (uint32_t)(now - g_last);
  g_last = now;
  return g_cycles;
}

static clock_t current_tick(void)
{
  return (clock_t)(sample_cycles() * CLK_TCK / g_hz);
}

/* Measure 512 low-speed periods against the inherited HCLK at boot.
 * A single SysTick wrap during this measurement means an unsupported
 * clock or stalled counter. SysTick never interrupts or runs in idle.
 */

static uint32_t calibrate(void)
{
  uint32_t first;
  uint32_t start;
  uint32_t delta;
  uint32_t hz;

  putreg32(0xffffff, NVIC_SYSTICK_RELOAD);
  putreg32(0, NVIC_SYSTICK_CURRENT);
  putreg32(NVIC_SYSTICK_CTRL_ENABLE | NVIC_SYSTICK_CTRL_CLKSOURCE,
           NVIC_SYSTICK_CTRL);
  first = getreg32(HP_GTIM);
  while (getreg32(HP_GTIM) == first)
    {
      if ((getreg32(NVIC_SYSTICK_CTRL) & NVIC_SYSTICK_CTRL_COUNTFLAG) != 0)
        {
          PANIC();
        }
    }

  first = getreg32(HP_GTIM);
  start = getreg32(NVIC_SYSTICK_CURRENT);
  while ((uint32_t)(getreg32(HP_GTIM) - first) < 512)
    {
      if ((getreg32(NVIC_SYSTICK_CTRL) & NVIC_SYSTICK_CTRL_COUNTFLAG) != 0)
        {
          PANIC();
        }
    }

  delta = start - getreg32(NVIC_SYSTICK_CURRENT);
  putreg32(0, NVIC_SYSTICK_CTRL);
  if (delta == 0 || delta > 0xffffff)
    {
      PANIC();
    }

  hz = (BOARD_BOOT_HCLK_FREQUENCY * 512ull + delta / 2) / delta;
  if (hz < 6000 || hz > 40000)
    {
      PANIC();
    }

  /* Do not tune a crystal from a 512-cycle sample taken during the
   * clock mux transition. Validate the source, readiness and rate;
   * only the RC fallback uses a measured slope.
   */

  if ((getreg32(PMUC_CR) & 2) && (getreg32(PMUC_LXT_CR) & (1u << 31)))
    {
      if (hz < 32000 || hz > 33500)
        {
          PANIC();
        }

      return 32768;
    }

  return hz;
}

static void disarm(void)
{
  putreg32(0, LP_IER);
  putreg32(0, LP_CR);
  putreg32(LP_CLEAR, LP_ICR);
  putreg32(HP_WAKE_CLEAR | HP_WAKE_TIMER, HP_WCR);
  putreg32(1u << (SF32_IRQN_LPTIM1 % 32),
           NVIC_IRQ_CLRPEND(SF32_IRQN_LPTIM1));
}

static void program(void)
{
  uint32_t limit = LP_MAX;
  unsigned int timeout = 100000;

  disarm();
  putreg32(LP_RESET, LP_CR);
  while ((getreg32(LP_CR) & LP_RESET) != 0)
    {
      if (--timeout == 0)
        {
          PANIC();
        }
    }

  if (g_armed)
    {
      uint64_t scaled = sample_cycles() * CLK_TCK;
      sclock_t dt = (sclock_t)(g_deadline - (clock_t)(scaled / g_hz));

      /* Keep the sub-tick phase on every cancel/start. Round up so
       * quantization can never signal the scheduler before its deadline.
       */

      if (dt <= 0)
        {
          limit = 2;
        }
      else if (dt <= (LP_MAX * (uint64_t)CLK_TCK) / g_hz)
        {
          uint64_t left = (uint64_t)dt * g_hz - scaled % g_hz;
          limit = (left + CLK_TCK - 1) / CLK_TCK;
          if (limit < 2)
            {
              limit = 2;
            }
        }
    }

#ifdef CONFIG_SF32_PM
  /* Only this exact hardware shot can spend the recovery budget.
   * An alarm set before PM was enabled, or the final remainder after
   * an early IRQ, must never be used for a clock-stopping idle.
   */

  uint32_t margin = g_armed ? sf32_pm_margin(limit, g_hz) : 0;
  g_early = margin != 0;
  limit -= margin;
#endif

  putreg32(LP_OF | LP_OF_WAKE, LP_IER);
  putreg32(LP_ENABLE, LP_CR);
  putreg32(limit, LP_ARR);
  putreg32(LP_ENABLE | LP_SINGLE, LP_CR);
}

static int alarm_interrupt(int irq, void *context, void *arg)
{
  clock_t now;
  irqstate_t flags = up_irq_save();

  if ((getreg32(LP_ISR) & (LP_OF | LP_OF_WAKE)) != 0)
    {
      g_irqs++;
      now = current_tick();
      if (g_armed && (sclock_t)(now - g_deadline) >= 0)
        {
          g_armed = false;
          program();
          nxsched_alarm_tick_expiration(now);
        }
      else
        {
          program();
        }
    }

  up_irq_restore(flags);
  return OK;
}

void up_timer_initialize(void)
{
  modifyreg32(HP_CR, 0, HP_GTIM_ENABLE);
#ifdef BOARD_SF32_LXT
  board_lowclock_initialize();
#endif
  g_hz = calibrate();
  g_last = getreg32(HP_GTIM);
  putreg32(0, LP_CR);
  putreg32(0, LP_CFGR);  /* Internal LP clock, no prescaler */
  if (irq_attach(LP_IRQ, alarm_interrupt, NULL) < 0)
    {
      PANIC();
    }

  program();
  up_enable_irq(LP_IRQ);
}

int up_timer_gettime(struct timespec *ts)
{
  irqstate_t flags = up_irq_save();
  uint64_t cycles = sample_cycles();
  up_irq_restore(flags);
  ts->tv_sec = cycles / g_hz;
  ts->tv_nsec = ((cycles % g_hz) * 1000000000ull) / g_hz;
  return OK;
}

int up_timer_gettick(clock_t *ticks)
{
  irqstate_t flags = up_irq_save();
  *ticks = current_tick();
  up_irq_restore(flags);
  return OK;
}

int up_alarm_tick_start(clock_t ticks)
{
  irqstate_t flags = up_irq_save();
  g_deadline = ticks;
  g_armed = true;
  program();
  up_irq_restore(flags);
  return OK;
}

int up_alarm_tick_cancel(clock_t *ticks)
{
  irqstate_t flags = up_irq_save();
  if (g_armed)
    {
      g_armed = false;
      program();
    }

  if (ticks != NULL)
    {
      *ticks = current_tick();
    }

  up_irq_restore(flags);
  return OK;
}

uint32_t sf32_timer_hz(void)
{
  return g_hz;
}

uint32_t sf32_timer_irqs(void)
{
  return g_irqs;
}

/* Called with interrupts masked by the idle path. A maintenance-only
 * rollover alarm must not suspend the interactive console.
 */

#ifdef CONFIG_SF32_PM
bool sf32_alarm_ready(bool events)
{
  /* No scheduler deadline: the long GTIM maintenance alarm remains
   * enabled. Only a client with a separate wake source can opt in.
   */

  return g_armed ? g_early : events;
}
#endif
