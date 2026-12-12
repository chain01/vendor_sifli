/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x HCPU timers. Register layout and trigger table from UM5701
 * section 9. GPT/ATIM CC mode bits and SMS differ from STM32 timers.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/spinlock.h>
#include <nuttx/timers/timer.h>
#ifdef CONFIG_SF57_PWM
#  include <nuttx/timers/pwm.h>
#endif
#ifdef CONFIG_SF57_CAPTURE
#  include <nuttx/timers/capture.h>
#endif
#ifdef CONFIG_SF57_QENCODER
#  include <nuttx/sensors/qencoder.h>
#endif
#include <arch/chip/perf.h>
#include <arch/chip/sf57_timer.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include "sf57_iochip.h"

#define CR1      0x00
#define CR2      0x04
#define SMCR     0x08
#define DIER     0x0c
#define SR       0x10
#define EGR      0x14
#define CCMR1    0x18
#define CCER     0x20
#define CNT      0x24
#define PSC      0x28
#define ARR      0x2c
#define CCR1     0x34
#define CCR2     0x38
#define BDTR     0x44
#define CEN      (1u << 0)
#define URS      (1u << 2)
#define UIF      (1u << 0)
#define CC1IF    (1u << 1)
#define CC2IF    (1u << 2)
#define OVERCAP  (3u << 9)
#define PWM_BASE 0x500b3000u
#define TIMER_N  6

enum tim_mode_e { IDLE, PERIODIC, OUTPUT, CAPTURE_IN, ENCODER, CASCADE };

struct tim_s
{
  struct timer_lowerhalf_s timer;
#ifdef CONFIG_SF57_PWM
  struct pwm_lowerhalf_s pwm;
#endif
#ifdef CONFIG_SF57_CAPTURE
  struct cap_lowerhalf_s cap;
  uint32_t period;
  uint32_t captured;
  uint32_t high;
  uint32_t edges;
  uint32_t flags;
  clock_t burst_start;
  unsigned burst;
  bool overload;
  bool synced;
#endif
#ifdef CONFIG_SF57_QENCODER
  struct qe_lowerhalf_s qe;
#endif
  uintptr_t base;
  uint32_t gate;
  uint32_t timeout;
  uint32_t interrupts;
  tccb_t cb;
  void *arg;
  uint32_t saved[2];
  int8_t pins[2];
  uint8_t irq;
  uint8_t function;
  uint8_t mode;
  uint8_t routed;
  bool fixed;
  bool advanced;
  bool narrow;
  bool enabled;
  bool gate_owned;
};

#define DEV(ptr,member) ((struct tim_s *)((char *)(ptr) - offsetof(struct tim_s, member)))
#define TIM(addr,bit,n,fn,clk,adv,small) \
  { .base = addr, .gate = (1u << (bit)), .irq = 16 + (n), .function = fn, \
    .fixed = clk, .advanced = adv, .narrow = small, .pins = {-1, -1} }
#define PWMD(n) TIM(PWM_BASE + 8 + (n) * 28, 19, 105, 90 + (n), true, false, false)

static struct tim_s g_tim[] =
{
  TIM(0x50090000, 15,  70, 54, false, false, true),
  TIM(0x500b0000, 16,  71, 59, true,  false, true),
  TIM(0x50004000,  9,  94, 70, false, true, false),
  TIM(0x50005000, 10, 101, 80, false, true, false),
  TIM(0x50092000, 17,  72,  0, false, false, false),
  TIM(0x500b1000, 18,  73,  0, true,  false, false),
#ifdef CONFIG_SF57_PWM
  PWMD(0), PWMD(1), PWMD(2), PWMD(3)
#endif
};

#define NUNITS (sizeof(g_tim) / sizeof(g_tim[0]))
#define DEDICATED(t) ((t) >= &g_tim[TIMER_N])
#define REG(t,r) getreg32((t)->base + (r))
#define SET(t,r,v) putreg32((v), (t)->base + (r))

static uint32_t source_hz(struct tim_s *t)
{
  return t->fixed ? SF57_XTAL_HZ :
         sf57_hclk_hz() >> ((getreg32(SF57_RCC_CFGR) >> 8) & 7u);
}

bool sf57_timer_pclk_busy(void)
{
  irqstate_t flags = enter_critical_section();
  bool busy = false;
  for (unsigned i = 0; i < TIMER_N; i++)
    if (!g_tim[i].fixed && g_tim[i].enabled) busy = true;
  leave_critical_section(flags);
  return busy;
}

int sf57_timer_setpins(unsigned unit, int ch1, int ch2)
{
  if (unit >= NUNITS || !g_tim[unit].function ||
      ch1 < -1 || ch1 >= SF57_GPIO_COUNT || ch2 < -1 ||
      ch2 >= SF57_GPIO_COUNT ||
      (ch2 >= 0 && (unit >= 4 || ch1 < 0 || ch1 == ch2))) return -EINVAL;

  irqstate_t flags = enter_critical_section();
  struct tim_s *t = &g_tim[unit];
  int ret = -EBUSY;
  if (t->mode == IDLE)
    {
      for (unsigned i = 0; i < NUNITS; i++)
        for (unsigned j = 0; j < 2; j++)
          {
            int p = g_tim[i].pins[j];
            if (i != unit && p >= 0 && (p == ch1 || p == ch2)) goto out;
          }

      t->pins[0] = ch1;
      t->pins[1] = ch2;
      ret = OK;
    }
out:
  leave_critical_section(flags);
  return ret;
}

/* All ownership and hardware changes are serialized with the timer ISR.
 * Only touch board-assigned pins while active, preserving the original mux.
 */

static int enable_unit(struct tim_s *t, unsigned pins)
{
  if (pins)
    {
      putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
      putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
      for (unsigned i = 0; i < pins; i++)
        {
          unsigned p = t->pins[i];
          if (p >= SF57_GPIO_COUNT) return -ENODEV;
          uint32_t val = getreg32(SF57_PIN_PA(p));
          uintptr_t b = sf57_bank(p);
          if ((val & 0xffu) != 0 ||
              ((getreg32(b + 0x10) | getreg32(b + 0x1c)) & sf57_bit(p)))
            return -EBUSY;
          t->saved[i] = val;
        }
    }

  /* Do not take over an already running channel. On PWM1 the clock
   * gate is shared with the other channels and the breathing LED.
   */

  uintptr_t enr = t->advanced ? SF57_RCC_ENR2 : SF57_RCC_ENR1;
  t->gate_owned = !(getreg32(enr) & t->gate);
  if (!t->gate_owned && (REG(t, CR1) & CEN)) return -EBUSY;
  if (DEDICATED(t))
    {
      for (unsigned i = TIMER_N; i < NUNITS; i++)
        if (g_tim[i].enabled) t->gate_owned = g_tim[i].gate_owned;
    }

  putreg32(t->gate, t->advanced ? SF57_RCC_ESR2 : SF57_RCC_ESR1);
  if (!DEDICATED(t))
    {
      uintptr_t reset = SF57_RCC + (t->advanced ? 4 : 0);
      modifyreg32(reset, 0, t->gate);
      modifyreg32(reset, t->gate, 0);
    }

  for (unsigned i = 0; i < pins; i++)
    {
      sf57_pad(t->pins[i], t->function + i, 0);
    }

  t->routed = pins;
  t->enabled = true;
  t->interrupts = 0;
  return OK;
}

static void disable_unit(struct tim_s *t)
{
  if (!t->enabled) return;
  if (!DEDICATED(t))
    {
      SET(t, DIER, 0);
      up_disable_irq(t->irq);
      if (t->function) SET(t, CCER, 0);
      if (t->advanced) SET(t, BDTR, 0);
      SET(t, SR, 0);
    }

  SET(t, CR1, 0);
  for (unsigned i = 0; i < t->routed; i++)
    putreg32(t->saved[i], SF57_PIN_PA(t->pins[i]));
  t->routed = 0;
  t->enabled = false;
  if (DEDICATED(t))
    {
      for (unsigned i = TIMER_N; i < NUNITS; i++)
        if (g_tim[i].enabled) return;
    }

  if (t->gate_owned)
    putreg32(t->gate, SF57_RCC + (t->advanced ? 0x1c : 0x18));
}

static uint32_t max_us(struct tim_s *t)
{
  if (!t->narrow) return UINT32_MAX;
  uint64_t us = (UINT64_C(65536) * 65536 * 1000000) / source_hz(t);
  return us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}

static int program_interval(struct tim_s *t, uint32_t us)
{
  if (us < 50 || us > max_us(t)) return -ERANGE;
  uint32_t mhz = source_hz(t) / 1000000;
  uint64_t ticks = (uint64_t)us * mhz;
  uint32_t scale = t->narrow ? (ticks + 65535) / 65536 : mhz;
  uint32_t period = (ticks + scale - 1) / scale;

  SET(t, CR1, URS);
  SET(t, PSC, scale - 1);
  SET(t, ARR, period - 1);
  SET(t, EGR, 1);
  SET(t, SR, 0);
  t->timeout = us;
  return OK;
}

static int tim_start(struct timer_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, timer);
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (t->mode == IDLE)
    {
      ret = enable_unit(t, 0);
      if (ret == OK) ret = program_interval(t, t->timeout);
      if (ret < 0) disable_unit(t);
      else
        {
          t->mode = PERIODIC;
          if (t->cb)
            {
              up_enable_irq(t->irq);
              SET(t, DIER, UIF);
            }

          SET(t, CR1, URS | CEN);
        }
    }

  leave_critical_section(flags);
  return ret;
}

static int tim_stop(struct timer_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, timer);
  irqstate_t flags = enter_critical_section();
  int ret = -ENODEV;
  if (t->mode == PERIODIC)
    {
      disable_unit(t);
      t->mode = IDLE;
      ret = OK;
    }

  leave_critical_section(flags);
  return ret;
}

static int tim_status(struct timer_lowerhalf_s *lower, struct timer_status_s *s)
{
  struct tim_s *t = DEV(lower, timer);
  irqstate_t flags = enter_critical_section();
  s->timeout = t->timeout;
  s->timeleft = 0;
  s->flags = t->cb ? TCFLAGS_HANDLER : 0;
  if (t->mode == PERIODIC)
    {
      uint32_t left = REG(t, ARR) - REG(t, CNT) + 1;
      uint64_t ticks = (uint64_t)left * (REG(t, PSC) + 1);
      uint32_t mhz = source_hz(t) / 1000000;
      s->timeleft = (ticks + mhz - 1) / mhz;
      s->flags |= TCFLAGS_ACTIVE;
    }

  leave_critical_section(flags);
  return OK;
}

static int tim_timeout(struct timer_lowerhalf_s *lower, uint32_t us)
{
  struct tim_s *t = DEV(lower, timer);
  irqstate_t flags = enter_critical_section();
  int ret = t->mode != IDLE ? -EBUSY :
            (us < 50 || us > max_us(t)) ? -ERANGE : OK;
  if (ret == OK) t->timeout = us;
  leave_critical_section(flags);
  return ret;
}

static int tim_max(struct timer_lowerhalf_s *lower, uint32_t *us)
{
  if (!us) return -EINVAL;
  *us = max_us(DEV(lower, timer));
  return OK;
}

static void tim_callback(struct timer_lowerhalf_s *lower, tccb_t cb, void *arg)
{
  struct tim_s *t = DEV(lower, timer);
  irqstate_t flags = enter_critical_section();
  t->cb = cb;
  t->arg = arg;
  if (t->mode == PERIODIC)
    {
      SET(t, SR, 0);
      SET(t, DIER, cb ? UIF : 0);
      if (cb) up_enable_irq(t->irq);
      else up_disable_irq(t->irq);
    }

  leave_critical_section(flags);
}

static const struct timer_ops_s g_timer_ops =
{
  .start = tim_start, .stop = tim_stop, .getstatus = tim_status,
  .settimeout = tim_timeout, .setcallback = tim_callback,
  .maxtimeout = tim_max
};

#ifdef CONFIG_SF57_PWM
static int pwm_setup_unit(struct pwm_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, pwm);
  irqstate_t flags = enter_critical_section();
  int ret = t->mode == IDLE ? OK : -EBUSY;
  if (ret == OK) t->mode = OUTPUT;
  leave_critical_section(flags);
  return ret;
}

static int pwm_shutdown_unit(struct pwm_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, pwm);
  irqstate_t flags = enter_critical_section();
  if (t->mode == OUTPUT)
    {
      disable_unit(t);
      t->mode = IDLE;
    }

  leave_critical_section(flags);
  return OK;
}

static int pwm_stop_unit(struct pwm_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, pwm);
  irqstate_t flags = enter_critical_section();
  if (t->mode == OUTPUT) disable_unit(t);
  leave_critical_section(flags);
  return OK;
}

static int pwm_start_unit(struct pwm_lowerhalf_s *lower,
                          const struct pwm_info_s *info)
{
  struct tim_s *t = DEV(lower, pwm);
  if (!info->frequency || info->duty > 65536 ||
      info->cpol > PWM_CPOL_HIGH) return -EINVAL;
  if (info->dcpol != PWM_DCPOL_NDEF) return -ENOTSUP;
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (t->mode != OUTPUT) goto out;

  uint32_t hz = source_hz(t);
  uint32_t f = info->frequency;
  ret = -ERANGE;
  if (f > hz / 2) goto out;
  uint32_t pre = t->narrow ? (((hz - 1) / f) >> 16) + 1 : 1;
  uint32_t counts = (hz + (f * pre) / 2) / (f * pre);
  uint32_t ccr = ((uint64_t)counts * info->duty + 32768) >> 16;
  unsigned mode = info->duty == 0 ? 4 : info->duty == 65536 ? 5 : 6;
  if (mode == 6 && (!ccr || ccr == counts)) goto out;

  ret = OK;
  if (!t->enabled)
    {
      ret = enable_unit(t, t->pins[0] >= 0);
      if (ret < 0) goto out;
    }

  bool invert = info->cpol == PWM_CPOL_LOW;
  SET(t, CR1, 0);
  if (DEDICATED(t))
    {
      /* PWM1 uses independent CR, CNT, PSC, ARR, RCR and CCR registers.
       * Its SR/EGR are shared. Never reset neighbouring channels.
       */

      unsigned n = t - &g_tim[TIMER_N];
      SET(t, 0x08, pre - 1);
      SET(t, 0x0c, counts - 1);
      SET(t, 0x10, 0);
      SET(t, 0x14, ccr);
      putreg32(1u << n, PWM_BASE + 4);
      putreg32(~(0x10101u << n), PWM_BASE);
      SET(t, CR1, CEN | (1u << 4) | ((unsigned)invert << 5) | (mode << 8));
    }
  else
    {
      SET(t, CCER, 0);
      SET(t, PSC, pre - 1);
      SET(t, ARR, counts - 1);
      SET(t, CCMR1, mode << 20);
      SET(t, CCR1, ccr);
      SET(t, CR2, 4u << 4); /* MMS = OC1REF, also available on ITR */
      SET(t, EGR, 1);
      SET(t, SR, 0);
      SET(t, CCER, invert ? 3 : 1);
      if (t->advanced) SET(t, BDTR, 1u << 15);
      SET(t, CR1, CEN);
    }

out:
  leave_critical_section(flags);
  return ret;
}

static int pwm_ioctl_unit(struct pwm_lowerhalf_s *lower, int cmd,
                          unsigned long arg)
{
  return -ENOTTY;
}

static const struct pwm_ops_s g_pwm_ops =
{
  .setup = pwm_setup_unit, .shutdown = pwm_shutdown_unit,
  .start = pwm_start_unit, .stop = pwm_stop_unit, .ioctl = pwm_ioctl_unit
};
#endif

#ifdef CONFIG_SF57_CAPTURE
static int cap_start_unit(struct cap_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, cap);
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (t->mode != IDLE) goto out;
  ret = -ENODEV;
  if (t->pins[0] < 0) goto out;
  ret = enable_unit(t, 1);
  if (ret < 0) goto out;
  t->mode = CAPTURE_IN;
  t->burst_start = clock_systime_ticks();
  t->burst = 0;
  t->overload = false;
  t->synced = false;
  t->flags = t->edges = t->period = t->captured = t->high = 0;

  /* Rising edge captures the period and resets CNT. Falling captures
   * the high time. Use TI1, not the level-sensitive internal TRC input.
   */

  SET(t, CR1, URS);
  SET(t, PSC, source_hz(t) / 1000000 - 1);
  SET(t, ARR, t->narrow ? UINT16_MAX : UINT32_MAX);
  SET(t, CCMR1, 0x201);
  SET(t, SMCR, (4u << 16) | (5u << 4));
  SET(t, EGR, 1);
  SET(t, CCER, 0x31);
  SET(t, SR, 0);
  SET(t, DIER, CC1IF | UIF);
  up_enable_irq(t->irq);
  SET(t, CR1, URS | CEN);
out:
  leave_critical_section(flags);
  return ret;
}

static int cap_stop_unit(struct cap_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, cap);
  irqstate_t flags = enter_critical_section();
  if (t->mode == CAPTURE_IN)
    {
      disable_unit(t);
      t->mode = IDLE;
    }

  leave_critical_section(flags);
  return OK;
}

static int cap_sample(struct tim_s *t, uint8_t *duty, uint32_t *hz)
{
  irqstate_t flags = enter_critical_section();
  uint32_t period = t->period;
  uint32_t high = t->high;
  int ret = OK;
  if (!t->enabled || t->mode != CAPTURE_IN) ret = -ENODEV;
  else if (t->overload) ret = -EOVERFLOW;
  else if (!period || (REG(t, SR) & (UIF | OVERCAP)) ||
           REG(t, CNT) > (uint64_t)period * 3) ret = -EAGAIN;
  leave_critical_section(flags);
  if (ret < 0) return ret;

  if (duty) *duty = ((uint64_t)high * 100 + period / 2) / period;
  if (hz) *hz = (1000000 + period / 2) / period;
  return OK;
}

static int cap_duty(struct cap_lowerhalf_s *lower, uint8_t *duty)
{
  return cap_sample(DEV(lower, cap), duty, NULL);
}

static int cap_freq(struct cap_lowerhalf_s *lower, uint32_t *hz)
{
  return cap_sample(DEV(lower, cap), NULL, hz);
}

static int cap_edges(struct cap_lowerhalf_s *lower, uint32_t *edges)
{
  irqstate_t flags = enter_critical_section();
  *edges = DEV(lower, cap)->edges;
  leave_critical_section(flags);
  return OK;
}

static const struct cap_ops_s g_cap_ops =
{
  .start = cap_start_unit, .stop = cap_stop_unit, .getduty = cap_duty,
  .getfreq = cap_freq, .getedges = cap_edges
};
#endif

#ifdef CONFIG_SF57_QENCODER
static int qe_start_unit(struct qe_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, qe);
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (t->mode != IDLE) goto out;
  ret = enable_unit(t, t->pins[0] < 0 ? 0 : 2);
  if (ret < 0) goto out;
  t->mode = ENCODER;
  SET(t, PSC, 0);
  SET(t, ARR, t->narrow ? UINT16_MAX : UINT32_MAX);
  SET(t, CCMR1, 0x3131); /* TI1/TI2, eight consecutive samples */
  SET(t, SMCR, 3u << 16); /* Count on both quadrature inputs */
  SET(t, CCER, 0x11);
  SET(t, EGR, 1);
  SET(t, SR, 0);
  SET(t, CR1, CEN);
out:
  leave_critical_section(flags);
  return ret;
}

static int qe_stop_unit(struct qe_lowerhalf_s *lower)
{
  struct tim_s *t = DEV(lower, qe);
  irqstate_t flags = enter_critical_section();
  if (t->mode == ENCODER)
    {
      disable_unit(t);
      t->mode = IDLE;
    }

  leave_critical_section(flags);
  return OK;
}

static int qe_position_unit(struct qe_lowerhalf_s *lower, int32_t *position)
{
  struct tim_s *t = DEV(lower, qe);
  *position = (int32_t)REG(t, CNT);
  return OK;
}

static int qe_max_unit(struct qe_lowerhalf_s *lower, uint32_t limit)
{
  struct tim_s *t = DEV(lower, qe);
  if (!limit || (t->narrow && limit > UINT16_MAX)) return -ERANGE;
  irqstate_t flags = enter_critical_section();
  SET(t, CR1, 0);
  SET(t, ARR, limit);
  SET(t, EGR, 1);
  SET(t, CNT, 0);
  SET(t, CR1, CEN);
  leave_critical_section(flags);
  return OK;
}

static int qe_reset_unit(struct qe_lowerhalf_s *lower)
{
  SET(DEV(lower, qe), CNT, 0);
  return OK;
}

static int qe_io(struct qe_lowerhalf_s *lower, int cmd, unsigned long arg)
{
  return -ENOTTY;
}

static const struct qe_ops_s g_qe_ops =
{
  .setup = qe_start_unit, .shutdown = qe_stop_unit,
  .position = qe_position_unit, .setposmax = qe_max_unit,
  .reset = qe_reset_unit, .ioctl = qe_io
};
#endif

static int timer_interrupt(int irq, void *context, void *arg)
{
  struct tim_s *t = arg;
  if (!t->enabled) return OK;
  uint32_t sr = REG(t, SR);
#ifdef CONFIG_SF57_CAPTURE
  if (t->mode == CAPTURE_IN)
    {
      uint32_t period = REG(t, CCR1);
      uint32_t high = REG(t, CCR2);
      SET(t, SR, 0);
      t->interrupts++;
      t->flags |= sr;

      /* Bound the IRQ load even for an unexpectedly noisy input. A
       * saturated capture remains failed until closed and reopened.
       */

      clock_t now = clock_systime_ticks();
      if (now - t->burst_start >= MSEC2TICK(10))
        {
          t->burst_start = now;
          t->burst = 0;
        }

      if (++t->burst > 256)
        {
          SET(t, DIER, 0);
          up_disable_irq(t->irq);
          t->overload = true;
          t->period = 0;
          return OK;
        }

      if (sr & (OVERCAP | UIF))
        {
          t->synced = false;
          t->period = 0;
        }

      if (sr & CC1IF)
        {
          /* In reset mode the latch is one tick below the elapsed
           * interval. Keep raw CCRs for diagnostics without consuming
           * a new CCxIF by reading CCR in the status ioctl.
           */

          t->edges++;
          t->captured = period;
          t->period = t->synced && (sr & CC2IF) && high < period ?
                      period + 1 : 0;
          t->high = high + 1;
          t->synced = true;
        }

      return OK;
    }
#endif
  SET(t, SR, 0);
  if (t->mode == PERIODIC && (sr & UIF) && t->cb)
    {
      uint32_t next = 0;
      t->interrupts++;
      bool again = t->cb(&next, t->arg);
      if (t->mode != PERIODIC) return OK;
      if (!again || (next && next != t->timeout && program_interval(t, next) < 0))
        {
          disable_unit(t);
          t->mode = IDLE;
        }
      else if (next) SET(t, CR1, URS | CEN);
    }

  return OK;
}


#ifdef CONFIG_SF57_TIMER_DIAG
/* ITR0 connects each GPTIM to the other GPTIM's TRGO. With OC1REF
 * as TRGO, routing TRC into CC1/CC2 captures continuously while high
 * on SF57. Instead use external clock mode 1 to count rising edges,
 * then gated mode to accumulate time high. No IRQ in either mode.
 */

int sf57_timer_cascade(unsigned unit, unsigned mode)
{
  if (unit >= 2 || mode > 2) return -EINVAL;
  struct tim_s *t = &g_tim[unit];
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (mode == 1 && t->mode == IDLE && t->pins[0] < 0)
    {
      ret = enable_unit(t, 0);
      if (ret < 0) goto out;
      t->mode = CASCADE;
    }
  else if (mode == 1 || t->mode != CASCADE) goto out;

  if (mode == 0)
    {
      disable_unit(t);
      t->mode = IDLE;
    }
  else
    {
      SET(t, CR1, URS);
      SET(t, SMCR, 0);
      SET(t, DIER, 0);
      SET(t, PSC, mode == 1 ? 0 : source_hz(t) / 1000000 - 1);
      SET(t, ARR, UINT16_MAX);
      SET(t, EGR, 1);
      SET(t, CNT, 0);
      SET(t, SR, 0);
      SET(t, SMCR, (mode == 1 ? 7u : 5u) << 16);
      SET(t, CR1, URS | CEN);
    }

  ret = OK;
out:
  leave_critical_section(flags);
  return ret;
}

/* Wiring test: source only weak pulls until the complete truth table
 * has been checked. Never configure a GPIO as a push-pull driver here.
 */

int sf57_timer_testpads(struct sf57_timer_pads_s *pads, unsigned count)
{
  if (!pads || (count != 2 && count != 4)) return -EINVAL;
  int ret = -EBUSY;
  irqstate_t flags = enter_critical_section();
  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  for (unsigned i = 0; i < count; i++)
    {
      unsigned p = pads->pins[i];
      if (p >= SF57_GPIO_COUNT) goto out;
      uintptr_t bank = sf57_bank(p);
      uint32_t v = getreg32(SF57_PIN_PA(p));
      if ((v & 0xffu) ||
          ((getreg32(bank + 0x10) | getreg32(bank + 0x1c)) & sf57_bit(p)))
        goto out;
      pads->saved[i] = v;
    }

  for (unsigned i = 0; i < count; i++)
    {
      /* Weakest output drive on the jumper source, restored on exit. */
      if (!(i & 1)) modifyreg32(SF57_PIN_PA(pads->pins[i]), 3u << 13, 0);
      sf57_pad(pads->pins[i], 0, 0);
    }
  pads->count = count;
  ret = OK;
out:
  leave_critical_section(flags);
  return ret;
}

int sf57_timer_bias(struct sf57_timer_pads_s *pads, unsigned state)
{
  for (unsigned i = 0; i < pads->count; i += 2)
    {
      bool high = (state >> (i / 2)) & 1;
      sf57_pad(pads->pins[i], 0, high ? SF57_PULLUP : SF57_PULLDOWN);
    }

  up_udelay(100);
  for (unsigned i = 0; i < pads->count; i++)
    {
      unsigned p = pads->pins[i];
      unsigned expected = (state >> (i / 2)) & 1;
      if (sf57_pinmux_read(p) != (int)expected) return -ENOLINK;
    }

  return OK;
}

void sf57_timer_restore(struct sf57_timer_pads_s *pads)
{
  for (unsigned i = 0; i < pads->count; i++)
    putreg32(pads->saved[i], SF57_PIN_PA(pads->pins[i]));
  pads->count = 0;
}

static bool test_callback(uint32_t *next, void *arg)
{
  return true;
}

/* The NuttX timer upper half retains a task notification on last close.
 * Use a temporary, task-independent callback and never replace a client.
 */

int sf57_timer_testirq(unsigned unit, bool enable)
{
  if (unit >= TIMER_N) return -EINVAL;
  struct tim_s *t = &g_tim[unit];
  irqstate_t flags = enter_critical_section();
  int ret = -EBUSY;
  if (t->mode == IDLE && t->cb == (enable ? NULL : test_callback))
    {
      t->cb = enable ? test_callback : NULL;
      t->arg = NULL;
      ret = OK;
    }

  leave_critical_section(flags);
  return ret;
}

int sf57_timer_status(unsigned unit, struct sf57_timer_status_s *s)
{
  if (!s || unit >= NUNITS) return -EINVAL;
  struct tim_s *t = &g_tim[unit];
  irqstate_t flags = enter_critical_section();
  *s = (struct sf57_timer_status_s)
    {
      .hz = source_hz(t), .mode = t->mode, .interrupts = t->interrupts,
      .ch1 = t->pins[0], .ch2 = t->pins[1]
    };
  if (t->enabled)
    {
      if (DEDICATED(t))
        {
          s->count = REG(t, 4);
          s->period = REG(t, 0x0c) + 1;
          s->compare = REG(t, 0x14);
          s->status = getreg32(PWM_BASE) >> (unit - TIMER_N);
        }
      else
        {
          s->count = REG(t, CNT);
          s->period = REG(t, ARR) + 1;
          s->status = REG(t, SR);
          if (t->mode == OUTPUT) s->compare = REG(t, CCR1);
          if (t->mode == CAPTURE_IN)
            {
              s->captured = t->captured;
              s->compare = t->high ? t->high - 1 : 0;
              s->flags = t->flags;
            }
        }
    }

  leave_critical_section(flags);
  return OK;
}
#endif

int sf57_timer_initialize(void)
{
  static const char names[] = "012345";
  int ret;
  for (unsigned i = 0; i < NUNITS; i++)
    {
      struct tim_s *t = &g_tim[i];
      if (i < TIMER_N)
        {
          char path[] = "/dev/timer0";
          path[sizeof(path) - 2] = names[i];
          t->timer.ops = &g_timer_ops;
          t->timeout = 1000000;
          ret = irq_attach(t->irq, timer_interrupt, t);
          if (ret < 0) return ret;
          if (!timer_register(path, &t->timer)) return -ENOMEM;
        }

#ifdef CONFIG_SF57_PWM
      if (t->function)
        {
          char path[] = "/dev/pwm0";
          path[sizeof(path) - 2] = '0' + (i < 4 ? i : i - 2);
          t->pwm.ops = &g_pwm_ops;
          ret = pwm_register(path, &t->pwm);
          if (ret < 0) return ret;
        }
#endif
#ifdef CONFIG_SF57_CAPTURE
      if (i < 4)
        {
          char path[] = "/dev/cap0";
          path[sizeof(path) - 2] = names[i];
          t->cap.ops = &g_cap_ops;
          ret = cap_register(path, &t->cap);
          if (ret < 0) return ret;
        }
#endif
#ifdef CONFIG_SF57_QENCODER
      if (i < 4)
        {
          char path[] = "/dev/qe0";
          path[sizeof(path) - 2] = names[i];
          t->qe.ops = &g_qe_ops;
          ret = qe_register(path, &t->qe);
          if (ret < 0) return ret;
        }
#endif
    }

  return OK;
}
