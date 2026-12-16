/* SPDX-License-Identifier: Apache-2.0 */
/* Single-core SF32LB57 HCPU idle via the NuttX PM governor. */

#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <nuttx/power/pm.h>
#include <nuttx/clock.h>
#include <nuttx/semaphore.h>
#include <nuttx/signal.h>
#include <nuttx/wqueue.h>
#include "sf32_pinmux.h"
#include "include/sf32_gpio.h"
#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include "arm_internal.h"
#include "nvic.h"
#include "sf32lb57x/sf32lb57_pm.h"
#include "sf32lb57x/sf32lb57_usart.h"
#include "include/sf32_pm.h"
#ifdef CONFIG_SF32_UART_DMARX
#  include "include/sf32_serial.h"
#  include "include/sf32_dmarx.h"
#endif

#ifdef CONFIG_SF32_UART_DMARX
static volatile uint32_t g_paused;
static volatile uint32_t g_resumed;
static volatile uint32_t g_dma_busy;
#endif

static bool pause_rx(void)
{
#ifdef CONFIG_SF32_UART_DMARX
  if (sf32_usart1_pm_pause() < 0)
    {
      g_dma_busy++;
      return false;
    }

  g_paused++;
#endif
  return true;
}

static void resume_rx(void)
{
#ifdef CONFIG_SF32_UART_DMARX
  sf32_usart1_pm_resume();
  g_resumed++;
#endif
}

static volatile uint32_t g_block;
static volatile uint32_t g_last_isr;
static volatile uint32_t g_last_wer;
static volatile uint32_t g_wfi;
static volatile uint32_t g_dpd;
static volatile uint32_t g_veto;
static volatile uint32_t g_light;
static volatile uint32_t g_deep;
static volatile uint32_t g_wakes;
static volatile uint32_t g_status;
static volatile uint32_t g_slept;
#ifdef CONFIG_SF32_EPD_BT
extern bool sf32_bt_online(void);
static volatile uint32_t g_btwakes;
#define HP_WAKE_BT ((1u << 22) | (1u << 23)) /* LP2HP request + interrupt */
#else
#define HP_WAKE_BT 0u
#endif
static volatile uint32_t g_mode;
static bool g_ready;
static bool g_auto;
static uint32_t g_window_start;
static sem_t g_nap = SEM_INITIALIZER(0);
static volatile uint32_t g_rx;
static volatile uint32_t g_aborted;

/* Optional early wake on a falling edge of the console RX wire.
 * PA18 is not a PMU wake pin. Route it temporarily to GPIO1 only during
 * a user-requested nap. Restore its mux and edge settings on every exit.
 * An input byte used to wake the system is not a console byte.
 */

#define RX_BIT             (1u << 18)
#define RX_PAD             (SF32_PINMUX1_BASE + SF32_PAD_OFFSET(18))
#define GPIO_IER           (SF32_GPIO1_BASE + 0x1c)
#define GPIO_IESR          (SF32_GPIO1_BASE + 0x20)
#define GPIO_IECR          (SF32_GPIO1_BASE + 0x24)
#define GPIO_ITR           (SF32_GPIO1_BASE + 0x28)
#define GPIO_ITSR          (SF32_GPIO1_BASE + 0x2c)
#define GPIO_ITCR          (SF32_GPIO1_BASE + 0x30)
#define GPIO_IPHR          (SF32_GPIO1_BASE + 0x34)
#define GPIO_IPHSR         (SF32_GPIO1_BASE + 0x38)
#define GPIO_IPHCR         (SF32_GPIO1_BASE + 0x3c)
#define GPIO_IPLR          (SF32_GPIO1_BASE + 0x40)
#define GPIO_IPLSR         (SF32_GPIO1_BASE + 0x44)
#define GPIO_IPLCR         (SF32_GPIO1_BASE + 0x48)
#define GPIO_ISR           (SF32_GPIO1_BASE + 0x4c)
#define HP_WAKE_GPIO       (1u << 18)

struct rx_save_s
{
  uint32_t pad;
  uint32_t edge;
  uint32_t high;
  uint32_t low;
  uint32_t uart;
};

static struct rx_save_s g_restore;
static bool g_release;
static volatile uint32_t g_keys;
static volatile uint32_t g_untimed;
static bool g_key_armed;
static bool g_event_done;
static bool g_auto_key;
static struct work_s g_event_work;
static unsigned int g_break_retries;

/* EPD V1.1 key ladder. SF32LB57 routes the AON pins via PMUC, unlike
 * the separate HPAON PINx_MODE fields on earlier parts. PA34 is PMU
 * source 1, GPIO1 bank 1 bit 2. Leave the resistor ladder unbiased.
 */

#define KEY_PAD  (SF32_PINMUX1_BASE + SF32_PAD_OFFSET(34))
#define KEY_BANK (SF32_GPIO1_BASE + SF32_GPIO_BANK_STRIDE)
#define KEY_BIT  (1u << 2)

static uint32_t g_key_pad;
static uint32_t g_key_mode;

static bool key_high(void)
{
#ifdef CONFIG_SF32_GPIO
  return sf32_gpio_read(34) != 0;
#else
  return (getreg32(KEY_BANK + SF32_GPIO_DIR) & KEY_BIT) != 0;
#endif
}

static void key_disarm(void)
{
  if (g_key_armed)
    {
      modifyreg32(PMUC_WER, PMUC_PA34, 0);
      putreg32(PMUC_PA34, PMUC_WCR);
      modifyreg32(PMUC_WKUP_MODE, PMUC_PA34_MODE, g_key_mode);
      putreg32(g_key_pad, KEY_PAD);
      g_key_armed = false;
    }
}

static int key_arm(bool shutdown)
{
  if (g_key_armed || (getreg32(PMUC_WER) & PMUC_PA34) ||
      (getreg32(KEY_BANK + SF32_GPIO_DOER) & KEY_BIT))
    {
      return -EBUSY;
    }

  g_key_pad = getreg32(KEY_PAD);
  g_key_mode = getreg32(PMUC_WKUP_MODE) & PMUC_PA34_MODE;
  modifyreg32(KEY_PAD, SF32_PINMUX_FSEL_MASK | SF32_PINMUX_POE |
              SF32_PINMUX_PE | SF32_PINMUX_PS, SF32_PINMUX_IE);
  putreg32(PMUC_PA34, PMUC_WCR);
  modifyreg32(PMUC_WKUP_MODE, PMUC_PA34_MODE,
              shutdown ? 0 : PMUC_PA34_RISING);
  modifyreg32(PMUC_WER, 0, PMUC_PA34);
  g_key_armed = true;
  __asm__ volatile ("dsb sy" ::: "memory");
  if (!(getreg32(PMUC_WER) & PMUC_PA34) || key_high() ||
      (getreg32(PMUC_WSR) & PMUC_PA34))
    {
      key_disarm();
      return -EBUSY;
    }

  return OK;
}

static void rx_arm(struct rx_save_s *save)
{
  save->pad = getreg32(RX_PAD);
  save->edge = getreg32(GPIO_ITR);
  save->high = getreg32(GPIO_IPHR);
  save->low = getreg32(GPIO_IPLR);
  save->uart = getreg32(SF32LB57_USART1_CR1);
  putreg32(save->uart & ~SF32LB57_USART_CR1_RE, SF32LB57_USART1_CR1);
  putreg32(save->pad & ~SF32_PINMUX_FSEL_MASK, RX_PAD);
  putreg32(RX_BIT, GPIO_ITSR);
  putreg32(RX_BIT, GPIO_IPHCR);
  putreg32(RX_BIT, GPIO_IPLSR);
  putreg32(RX_BIT, GPIO_ISR);
  putreg32(RX_BIT, GPIO_IESR);
}

static bool rx_restore(const struct rx_save_s *save)
{
  bool fired = (getreg32(GPIO_ISR) & RX_BIT) != 0;

  putreg32(RX_BIT, GPIO_IECR);
  putreg32(RX_BIT, GPIO_ISR);
  putreg32(RX_BIT, (save->edge & RX_BIT) ? GPIO_ITSR : GPIO_ITCR);
  putreg32(RX_BIT, (save->high & RX_BIT) ? GPIO_IPHSR : GPIO_IPHCR);
  putreg32(RX_BIT, (save->low & RX_BIT) ? GPIO_IPLSR : GPIO_IPLCR);
  if (fired || (g_status & HP_WAKE_GPIO))
    {
      g_restore = *save;
      g_release = true;
    }
  else
    {
      putreg32(save->pad, RX_PAD);
      putreg32(save->uart, SF32LB57_USART1_CR1);
    }

  return fired;
}

/* An explicit auto-key policy keeps NSH available after the first
 * external event. A timed interrupt alone leaves the policy armed.
 * The HP worker must never wait synchronously for BREAK to be released.
 */

static void event_restore(void *arg)
{
  irqstate_t flags = up_irq_save();

  if (g_release)
    {
      if (!(getreg32(SF32_GPIO1_BASE + SF32_GPIO_DIR) & RX_BIT) &&
          g_break_retries++ < 200 &&
          work_queue(HPWORK, &g_event_work, event_restore, NULL,
                     MSEC2TICK(2)) == OK)
        {
          up_irq_restore(flags);
          return;
        }

      putreg32(g_restore.pad, RX_PAD);
      putreg32(g_restore.uart, SF32LB57_USART1_CR1);
      g_release = false;
    }

  g_event_done = false;
  up_irq_restore(flags);
}

/* The last console TX byte can outlive the task writing it. Re-evaluate
 * idle once it drains, even if no other task has a scheduled deadline.
 */

static void event_recheck(void *arg)
{
}

/* The only NOR user is XIP. Send a command without an address or data
 * phase through MPI2's manual port. Never run a flash-resident function,
 * fetch a vector, or return to XIP between 0xb9 and 0xab.
 */

#define MPI2_BASE          0x50042000u
#define MPI2_SR            (MPI2_BASE + 0x10)
#define MPI2_SCR           (MPI2_BASE + 0x14)
#define MPI2_CMDR1         (MPI2_BASE + 0x18)
#define MPI2_AR1           (MPI2_BASE + 0x1c)
#define MPI2_CCR1          (MPI2_BASE + 0x28)
#define MPI2_BUSY          (1u << 31)

static __attribute__((section(".ramfunc"), noinline))
void nor_command(uint32_t command)
{
  uint32_t tries = 50000;
  uint32_t t;

  putreg32(1, MPI2_SCR);
  putreg32(0, MPI2_AR1);
  putreg32(command, MPI2_CMDR1);
  while ((getreg32(MPI2_SR) & 1) == 0)
    {
      if (--tries == 0)
        {
          /* Returning to XIP with unknown flash state is unsafe. */
          putreg32(0x05fa0004, 0xe000ed0c);
          for (;;)
            {
              __asm__ volatile ("dsb sy" ::: "memory");
            }
        }
    }

  putreg32(1, MPI2_SCR);
  t = getreg32(HP_GTIM);
  tries = 50000;
  while ((uint32_t)(getreg32(HP_GTIM) - t) < 4 && --tries)
    {
      /* At least 3 full LP cycles (>90 us at 32768 Hz). */
    }
}

/* Called with PRIMASK set. Code, constants and stack stay in internal
 * SRAM until MPI2 is back on the original clock. LPTIM1 is already armed
 * by the scheduler. Do not discard or restart its alarm at sleep entry.
 */

static __attribute__((section(".ramfunc"), noinline))
uint32_t aon_sleep(uint32_t mode, uint32_t wake)
{
  uint32_t csr = getreg32(HP_CSR);
  uint32_t acr = getreg32(HP_ACR);
  uint32_t wer = getreg32(HP_WER);
  uint32_t dw = getreg32(HP_DWCFGR);
  uint32_t ccr = getreg32(MPI2_CCR1);
  uint32_t ar = getreg32(MPI2_AR1);
  uint32_t status;
  uint32_t tries = 100000;

  /* The last XIP line fill can still be in flight when we branch
   * here. Drain in SRAM: a one-shot busy check in flash is sensitive
   * to code alignment and can miss an entire sleep opportunity.
   */

  while (getreg32(MPI2_SR) & MPI2_BUSY)
    {
      if (--tries == 0)
        {
          g_block = 5;
          return 0;
        }
    }

  tries = 100000;
  putreg32(acr | 1u, HP_ACR);
  while ((getreg32(HP_ACR) & (1u << 30)) == 0)
    {
      if (--tries == 0)
        {
          putreg32(acr, HP_ACR);
          return 0;
        }
    }

  putreg32(HP_WAKE_CLEAR | wake, HP_WCR);
  putreg32(wer | wake, HP_WER);
  putreg32(1u, NVIC_IRQ_CLRPEND(0));
  putreg32(1u, NVIC_IRQ_ENABLE(0));
  if ((getreg32(LP_ISR) & (LP_OF | LP_OF_WAKE)) == 0)
    {
      bool dpd = mode == 2;
      if (dpd)
        {
          putreg32((ccr & ~0x3fffffu) | 1u, MPI2_CCR1);
          nor_command(0xb9);
        }

      putreg32(csr & ~0x3003u, HP_CSR); /* SYS, PERI, TICK to HRC48 */
      putreg32(dw & ~(3u << 16), HP_DWCFGR);
      __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
      putreg32((acr | 1u) & ~2u, HP_ACR);
      if (mode == 2)
        {
          putreg32(getreg32(HP_ANACR) | 1u, HP_ANACR);
        }

      putreg32(getreg32(HP_ISSR) & ~HP_ACTIVE, HP_ISSR);
      putreg32(mode, HP_PMR);
      __asm__ volatile ("dsb sy\n wfi\n .rept 10\n nop\n .endr\n isb sy"
                        ::: "memory");

      if (mode == 2)
        {
          putreg32(getreg32(HP_ANACR) & ~1u, HP_ANACR);
        }

      putreg32(0, HP_PMR);
      putreg32(acr | 3u, HP_ACR);
      tries = 500000;
      while ((getreg32(HP_ACR) & (1u << 31)) == 0)
        {
          if (--tries == 0)
            {
              /* No XIP return or UART operation on a failed crystal. */
              putreg32(0x05fa0004, 0xe000ed0c);
              for (;;)
                {
                  __asm__ volatile ("dsb sy" ::: "memory");
                }
            }
        }

      putreg32(csr, HP_CSR);
      putreg32(dw, HP_DWCFGR);
      __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
      putreg32(acr, HP_ACR);
      if (dpd)
        {
          nor_command(0xab);
          putreg32(ccr, MPI2_CCR1);
          putreg32(ar, MPI2_AR1);
          g_dpd++;
        }

      putreg32(getreg32(HP_ISSR) | HP_ACTIVE, HP_ISSR);
    }

  status = getreg32(HP_WSR);
  if (g_key_armed)
    {
      status |= getreg32(PMUC_WSR) & PMUC_PA34;
    }
  putreg32(1u, NVIC_IRQ_CLEAR(0));
  putreg32(wer, HP_WER);
  putreg32(HP_WAKE_CLEAR | wake, HP_WCR);
  putreg32(1u, NVIC_IRQ_CLRPEND(0));
  __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
  return status;
}

/* Allow time to restart HXT48 and XIP. This only advances the hardware
 * wake event. The scheduler deadline remains absolute and is checked
 * against GTIM before dispatch. A short remainder uses normal WFI.
 */

static uint32_t minimum_idle(uint32_t hz)
{
  return hz / (g_mode ? 100u : 20u);
}

uint32_t sf32_pm_margin(uint32_t cycles, uint32_t hz)
{
  uint32_t restore = (10u * hz + 999) / 1000;
  if ((g_mode || g_auto) && cycles > minimum_idle(hz) + restore)
    {
      /* With HXT_CR3.DLY=63 the measured path on this SFBL/RC source
       * needs about 8 ms. Leave another 2 ms for oscillator variation.
       */

      return restore;
    }

  return 0;
}

static void sf32_idle(enum pm_state_e state)
{
  uint32_t mask;
  uint32_t pri;
  uint32_t mode;
  uint32_t arr;
  uint32_t count;
  bool receive = false;
  bool notify = false;
  bool automatic = g_auto_key;
  bool event = g_mode == 4 || automatic;
  bool pending = false;
  struct rx_save_s rx;

  if (state == PM_NORMAL)
    {
      g_veto++;
      return;
    }

  /* pm_idle entered with BASEPRI raised. PRIMASK defers delivery while
   * still letting a pending interrupt exit WFI. The PM core will restore
   * devices before the IRQ is actually serviced.
   */

  __asm__ volatile ("mrs %0, primask\n cpsid i" : "=r"(mask) :: "memory");
  pri = getbasepri();
  setbasepri(0);

  mode = g_mode >= 3 ? 2 : g_mode;
  if (!mode && g_auto && !g_release)
    {
      mode = 2;
    }

  arr = getreg32(LP_ARR);
  count = getreg32(LP_CNT);

  bool enter = false;
  if (mode && !g_event_done && sf32_alarm_ready(event) &&
      arr > count && arr - count > minimum_idle(sf32_timer_hz()))
    {
      uint32_t isr = getreg32(SF32LB57_USART1_ISR);
      uint32_t wer = getreg32(HP_WER);
      g_last_isr = isr;
      g_last_wer = wer;
      g_block =
#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
                !sf32_pm_psram_ready() ? 9 :
#endif
                state < (mode == 2 ? PM_SLEEP : PM_STANDBY) ? 1 :
                !(isr & SF32LB57_USART_ISR_TC) ? 2 :
                (getreg32(HP_ISSR) & 3u) ? 3 :
                (wer & ~(HP_WAKE_TIMER | HP_WAKE_GPIO)) ? 4 :
                !(getreg32(LP_CR) & LP_ENABLE) ? 6 :
                (getreg32(NVIC_IRQ_ENABLE(0)) & 1u) ? 7 :
                !pause_rx() ? 8 : 0;
      enter = g_block == 0;
    }

  if (enter)
    {
      uint32_t start = getreg32(HP_GTIM);
      receive = (event || g_mode == 3) && !(getreg32(GPIO_IER) & RX_BIT);
      if (event && !sf32_alarm_ready(false))
        {
          g_untimed++;
        }

      if (receive)
        {
          rx_arm(&rx);
        }

      if (event && (key_high() || (getreg32(PMUC_WSR) & PMUC_PA34)))
        {
          pending = true;
          g_status = PMUC_PA34;
        }
      else
        {
          uint32_t wake = HP_WAKE_TIMER | (receive ? HP_WAKE_GPIO : 0);
#ifdef CONFIG_SF32_EPD_BT
          if (sf32_bt_online())
            {
              wake |= HP_WAKE_BT;
            }
#endif
          g_status = aon_sleep(mode, wake);
#ifdef CONFIG_SF32_EPD_BT
          if (g_status & HP_WAKE_BT)
            {
              g_btwakes++;
            }
#endif
        }
      resume_rx();
      if (receive)
        {
          notify = rx_restore(&rx) || (g_status & HP_WAKE_GPIO);
        }
      g_slept += (uint32_t)(getreg32(HP_GTIM) - start);
      if (g_status & HP_WAKE_TIMER)
        {
          g_wakes++;
        }

      if (notify)
        {
          g_rx++;
        }

      if (event && (g_status & PMUC_PA34))
        {
          g_keys++;
          key_disarm();
          notify = true;
        }

      if (event && notify)
        {
          g_event_done = true;
        }

      if (!(g_status & (HP_WAKE_TIMER | HP_WAKE_GPIO | HP_WAKE_BT)) &&
          !notify)
        {
          g_aborted++;
        }
      else if (pending)
        {
          /* A key was latched before WFI. Do not count a phantom sleep. */
        }
      else if (mode == 2)
        {
          g_deep++;
        }
      else
        {
          g_light++;
        }
    }
  else
    {
      uint32_t scr = getreg32(NVIC_SYSCON);
      putreg32(scr | NVIC_SYSCON_SLEEPDEEP, NVIC_SYSCON);
      __asm__ volatile ("dsb sy\n wfi\n isb sy" ::: "memory");
      putreg32(scr, NVIC_SYSCON);
      g_wfi++;
    }

  setbasepri(pri);
  __asm__ volatile ("msr primask, %0" :: "r"(mask) : "memory");
  if (notify && automatic)
    {
      key_disarm();
      g_auto_key = false;
      g_auto = false;
      pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
      g_break_retries = 0;
      if (!g_release ||
          work_queue(HPWORK, &g_event_work, event_restore, NULL,
                     MSEC2TICK(2)) < 0)
        {
          event_restore(NULL);
        }
    }
  else if (notify)
    {
      nxsem_post(&g_nap);
    }
}

void up_idle(void)
{
  pm_idle(sf32_idle);
}

#ifdef CONFIG_SF32_EPD_HIBERNATE
/* No LCPU client. sf32_pm_prepare already parked LPSYS with CPUWAIT.
 * Wait for XIP traffic to drain in SRAM, issue NOR deep power-down, and
 * retain the parked controls and SB levels. ROM releases NOR on reboot.
 * LDO18 has been discharging since startup. Release only its discharge
 * bit, leaving the regulator off. Nothing after B9 can return to XIP.
 */

static __attribute__((section(".ramfunc"), noinline))
int rtc_powerdown(void)
{
  uint32_t tries = 100000;

  while (getreg32(MPI2_SR) & MPI2_BUSY)
    {
      if (!--tries)
        {
          return -EBUSY;
        }
    }

  putreg32((getreg32(MPI2_CCR1) & ~0x3fffffu) | 1u, MPI2_CCR1);
  nor_command(0xb9);
  putreg32(EPD_HOLD1, PMUC_PRSR1);
  putreg32(EPD_HOLD2 | PMUC_HOLD_SB, PMUC_PRSR2);
  putreg32(getreg32(PMUC_PERI_LDO) & ~PMUC_LDO18_PD, PMUC_PERI_LDO);
  __asm__ volatile ("dsb sy" ::: "memory");
  putreg32(getreg32(PMUC_CR) | PMUC_HIBER, PMUC_CR);
  for (;;)
    {
      __asm__ volatile ("dsb sy" ::: "memory");
    }
}

static bool rails_parked(void)
{
  const uintptr_t lo = SF32_GPIO1_BASE;
  const uintptr_t hi = lo + SF32_GPIO_BANK_STRIDE;

  return (getreg32(lo + SF32_GPIO_DOER) & EPD_HOLD1) == EPD_HOLD1 &&
         (getreg32(hi + SF32_GPIO_DOER) & EPD_HOLD2) == EPD_HOLD2 &&
         !(getreg32(lo + SF32_GPIO_DOR) & EPD_HOLD1) &&
         !(getreg32(hi + SF32_GPIO_DOR) & EPD_HOLD2);
}

static int hibernate(unsigned int seconds, bool key)
{
  irqstate_t flags;
  uint32_t mask;
  int ret;

  if (!seconds || seconds > SF32_HIBERNATE_MAX)
    {
      return -EINVAL;
    }

  flags = up_irq_save();
  if (!g_ready || g_auto || g_mode || g_release ||
#ifdef CONFIG_SF32_EPD_BT
      sf32_bt_online() ||
#endif
      pm_staycount(PM_IDLE_DOMAIN, PM_NORMAL) ||
      pm_staycount(PM_IDLE_DOMAIN, PM_IDLE) != 1 ||
      pm_staycount(PM_IDLE_DOMAIN, PM_STANDBY) ||
      pm_staycount(PM_IDLE_DOMAIN, PM_SLEEP) ||
      (getreg32(HP_ISSR) & 3u) || (getreg32(PMUC_PERI_LDO) & PMUC_LDO18_EN) ||
      !(getreg32(SF32LB57_USART1_ISR) & SF32LB57_USART_ISR_TC))
    {
      up_irq_restore(flags);
      return -EBUSY;
    }

  /* Temporarily remove just the interactive console's lock. The greedy
   * governor sees all named locks. Drivers can veto PM_SLEEP even with
   * no locks held. As for pm_idle, restore their state on every return.
   * This headless profile has no mounted storage or active display.
   */

  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  if (pm_checkstate(PM_IDLE_DOMAIN) != PM_SLEEP)
    {
      ret = -EBUSY;
      goto relock;
    }

  ret = pm_changestate(PM_IDLE_DOMAIN, PM_SLEEP);
  if (ret != OK)
    {
      ret = -EBUSY;
      goto restore;
    }

  /* Retain only the validated power-off levels. A future display or
   * storage client must finish its own shutdown before reaching here.
   */

  if (!rails_parked())
    {
      ret = -EBUSY;
      goto restore;
    }

  if (key)
    {
      ret = key_arm(true);
      if (ret < 0)
        {
          goto restore;
        }
    }

  ret = sf32_rtc_arm(seconds);
  if (ret == OK)
    {
      __asm__ volatile ("mrs %0, primask\n cpsid i\n dsb sy\n isb sy"
                        : "=r"(mask) :: "memory");
      if ((key && (key_high() || (getreg32(PMUC_WSR) & PMUC_PA34))) ||
          !pause_rx())
        {
          ret = -EBUSY;
        }
      else
        {
          ret = rtc_powerdown();
          resume_rx();
        }

      __asm__ volatile ("msr primask, %0" :: "r"(mask) : "memory");
      sf32_rtc_disarm();
    }

  key_disarm();
restore:
  pm_changestate(PM_IDLE_DOMAIN, PM_RESTORE);
relock:
  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  up_irq_restore(flags);
  return ret;
}

int sf32_pm_hibernate(unsigned int seconds)
{
  return hibernate(seconds, false);
}

int sf32_pm_hibernate_key(unsigned int seconds)
{
  return hibernate(seconds, true);
}
#endif

#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
bool sf32_pm_psram_ready(void)
{
  uint32_t ldo = PMUC_LDO18_EN | PMUC_LDO18_RDY;
  return (getreg32(PMUC_PERI_LDO) & ldo) == ldo &&
         (getreg32(HP_ENR2) & HP_MPI1_GATE) &&
         (getreg32(MPI1_CR) & MPI1_EN) &&
         !(getreg32(MPI1_SR) & MPI1_BUSY);
}
#endif

void sf32_pm_report(void)
{
#ifdef CONFIG_SF32_EPD_HIBERNATE
  sf32_rtc_report();
#endif
  printf("RCC csr=%08lx cfgr=%08lx dw=%08lx en=%08lx/%08lx\n",
         getreg32(HP_CSR), getreg32(HP_CFGR), getreg32(HP_DWCFGR),
         getreg32(HP_ENR1), getreg32(HP_ENR2));
  printf("PWR vret=%lu buck=%lu low=%lu ldo18=%u rdy18=%u mpi1=%u "
         "sclpull=%u sdapull=%u\n",
         (getreg32(PMUC_VRET) & PMUC_VRET_MASK) >> 2,
         getreg32(PMUC_BUCK2) & PMUC_BUCK_AUTO,
         (getreg32(PMUC_BUCK2) & PMUC_BUCK_L_MASK) >> 23,
         !!(getreg32(PMUC_PERI_LDO) & PMUC_LDO18_EN),
         !!(getreg32(PMUC_PERI_LDO) & PMUC_LDO18_RDY),
         !!(getreg32(HP_ENR2) & HP_MPI1_GATE),
         !!(sf32_pinmux_pad_read(20) & SF32_PINMUX_PE),
         !!(sf32_pinmux_pad_read(21) & SF32_PINMUX_PE));
  printf("PM hz=%lu gt=%lu irq=%lu wfi=%lu veto=%lu arr=%lu cnt=%lu "
         "lxt=%08lx acr=%08lx issr=%08lx\n",
         sf32_timer_hz(), getreg32(HP_GTIM), sf32_timer_irqs(), g_wfi,
         g_veto, getreg32(LP_ARR), getreg32(LP_CNT), getreg32(PMUC_LXT_CR),
         getreg32(HP_ACR), getreg32(HP_ISSR));
#ifdef CONFIG_SF32_UART_DMARX
  struct sf32_usart_stats_s stats;
  struct sf32_dmarx_stats_s dma;

  sf32_usart1_stats(&stats);
  sf32_dmarx_stats(&dma);
  printf("DMA bytes=%lu ore=%lu fe=%lu drop=%lu over=%lu fullring=%lu "
         "dmaerr=%lu half=%lu full=%lu paused=%lu resumed=%lu busy=%lu\n",
         stats.dmarx_bytes, stats.ore, stats.fe, stats.dmarx_dropped,
         stats.dmarx_overwrite, stats.dmarx_ringfull, dma.errors, dma.half,
         dma.full, g_paused, g_resumed, g_dma_busy);
#endif
  printf("GATE block=%lu uart=%08lx hwake=%08lx\n",
         g_block, g_last_isr, g_last_wer);
  printf("KEY count=%lu untimed=%lu armed=%d pad=%08lx mode=%08lx\n",
         g_keys, g_untimed, g_key_armed, getreg32(KEY_PAD),
         getreg32(PMUC_WKUP_MODE));
#ifdef CONFIG_SF32_EPD_BT
  printf("BTPM online=%d btwakes=%lu\n", sf32_bt_online(), g_btwakes);
#endif
  printf("AON ready=%d light=%lu deep=%lu wakes=%lu wsr=%08lx "
         "slept=%lu pmr=%lu cr=%lx dpd=%lu rx=%lu abort=%lu auto=%d\n",
         g_ready, g_light, g_deep, g_wakes, g_status, g_slept,
         getreg32(HP_PMR), getreg32(LP_CR), g_dpd, g_rx, g_aborted, g_auto);
}

void arm_pminitialize(void)
{
  pm_initialize();
}

/* The console owns exactly one PM_IDLE lock unless the user opts into
 * automatic timed sleep. Other driver locks and prepare() vetoes still win.
 */

int sf32_pm_auto(bool enable)
{
  irqstate_t flags = up_irq_save();

  if (!g_ready || g_mode || g_event_done || g_release)
    {
      up_irq_restore(flags);
      return -EBUSY;
    }

  if (g_auto_key)
    {
      key_disarm();
      g_auto_key = false;
    }

  if (enable != g_auto)
    {
      if (enable)
        {
          pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
        }
      else
        {
          pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
        }

      g_auto = enable;
    }

  up_irq_restore(flags);
  return OK;
}

int sf32_pm_auto_key(void)
{
  irqstate_t flags = up_irq_save();
  int ret = -EBUSY;

  if (g_ready && !g_mode && !g_release && !g_event_done && !g_auto_key &&
      !(getreg32(GPIO_IER) & RX_BIT) &&
      !(getreg32(NVIC_IRQ_ENABLE(0)) & 1u) &&
      !(getreg32(HP_WER) & ~(HP_WAKE_TIMER | HP_WAKE_GPIO)))
    {
      ret = key_arm(false);
      if (ret == OK)
        {
          ret = work_queue(HPWORK, &g_event_work, event_recheck, NULL,
                           MSEC2TICK(40));
          if (ret == OK)
            {
              if (!g_auto)
                {
                  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
                }

              g_auto = true;
              g_auto_key = true;
            }
          else
            {
              key_disarm();
            }
        }
    }

  up_irq_restore(flags);
  return ret;
}

int sf32_pm_window(unsigned int mode)
{
  irqstate_t flags;
  int ret = OK;

  if (!g_ready || mode > 4)
    {
      return -EINVAL;
    }

  flags = up_irq_save();
  if (mode && (g_mode || g_release || g_auto_key || g_event_done))
    {
      up_irq_restore(flags);
      return -EBUSY;
    }

  if (mode == 4)
    {
      if ((getreg32(GPIO_IER) & RX_BIT) ||
          (getreg32(NVIC_IRQ_ENABLE(0)) & 1u) ||
          (getreg32(HP_WER) & ~(HP_WAKE_TIMER | HP_WAKE_GPIO)))
        {
          up_irq_restore(flags);
          return -EBUSY;
        }

      ret = key_arm(false);
      if (ret < 0)
        {
          up_irq_restore(flags);
          return ret;
        }
    }

  if (mode)
    {
      if (!g_auto)
        {
          pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
        }

      if (mode == 1)
        {
          pm_stay(PM_IDLE_DOMAIN, PM_STANDBY);
        }

      if (mode == 4 && pm_checkstate(PM_IDLE_DOMAIN) != PM_SLEEP)
        {
          if (!g_auto)
            {
              pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
            }

          key_disarm();
          up_irq_restore(flags);
          return -EBUSY;
        }

      g_window_start = g_deep + g_light;
    }
  else if (g_mode)
    {
      key_disarm();
      g_event_done = false;
      if (g_mode == 1)
        {
          pm_relax(PM_IDLE_DOMAIN, PM_STANDBY);
        }

      if (!g_auto)
        {
          pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
        }

      if (g_window_start == g_deep + g_light &&
          !(g_mode == 4 && (g_status & PMUC_PA34)))
        {
          ret = -EAGAIN;
        }
    }

  g_mode = mode;
  up_irq_restore(flags);
  return ret;
}

static int event_wait(unsigned int ms, unsigned int mode)
{
  int ret;
  int status;

  ret = sf32_pm_window(mode);
  if (ret < 0)
    {
      return ret;
    }

  ret = ms ? nxsem_tickwait(&g_nap, MSEC2TICK(ms)) : nxsem_wait(&g_nap);
  status = sf32_pm_window(0);
  nxsem_trywait(&g_nap);

  /* Let BREAK finish in task context, without blocking interrupts.
   * Reconnecting the UART while RX is still low would inject a byte.
   */

  if (g_release)
    {
      unsigned int n = 0;
      while (!(getreg32(SF32_GPIO1_BASE + SF32_GPIO_DIR) & RX_BIT) &&
             n++ < 200)
        {
          nxsig_usleep(2000);
        }

      nxsig_usleep(2000);
      putreg32(g_restore.pad, RX_PAD);
      putreg32(g_restore.uart, SF32LB57_USART1_CR1);
      g_release = false;
    }

  return ret == -ETIMEDOUT || ret == OK ? status : ret;
}

int sf32_pm_nap(unsigned int ms)
{
  return ms ? event_wait(ms, 3) : -EINVAL;
}

int sf32_pm_park(unsigned int timeout_ms)
{
  return event_wait(timeout_ms, 4);
}

/* No LCPU application or external heap is active during this switch.
 * The EPD bootloader leaves both DLLs enabled. Move SYS first,
 * then both memory clocks to 48 MHz before disabling their old sources.
 * The switch executes entirely from SRAM. The low-speed timer is already
 * running. The console keeps an independent HXT48 root at 1 Mbaud.
 */

static __attribute__((section(".ramfunc"), noinline))
void epd_clocks(void)
{
  uint32_t csr = getreg32(HP_CSR);
  csr = (csr & ~3u) | 1u;
  putreg32(csr, HP_CSR);
  __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
  csr = (csr & ~0xf0u) | (3u << 12);
  putreg32(csr, HP_CSR);
  __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
  putreg32(getreg32(HP_DLL1) & ~1u, HP_DLL1);
  putreg32(getreg32(HP_DLL2) & ~1u, HP_DLL2);

  /* Deep WFI: HXT48 divided by 48, PCLK1 /1, PCLK2 /2. */
  putreg32((1u << 16) | (1u << 15) | (1u << 12) | 48u, HP_DWCFGR);
  putreg32(getreg32(HP_ACR) & ~1u, HP_ACR);
  __asm__ volatile ("dsb sy\n isb sy" ::: "memory");
}

/* The 57X PMU setup mirrors HAL_PMU_Init in bf0_hal_pmu_sf32lb57x.c.
 * VBIT is a selector, not a voltage in volts. Enable the hardware H/M/L
 * transitions and use the SDK's low setting and restore delays. Preserve
 * VRET_TRIM, the high/medium settings, AON_LDO and all factory calibration.
 */

static int epd_pmu_configure(void)
{
  modifyreg32(PMUC_VRET, PMUC_VRET_MASK, PMUC_VRET_RUN);
  modifyreg32(PMUC_BUCK2, PMUC_BUCK_MASK, PMUC_BUCK_LOW);
  modifyreg32(PMUC_HP_LDO, PMUC_LDO_DELAY, 1u << 10);
  modifyreg32(PMUC_LP_LDO, PMUC_LDO_DELAY, 1u << 10);
  modifyreg32(PMUC_HXT3, PMUC_HXT_DELAY, PMUC_HXT_DELAY);
  if ((getreg32(PMUC_VRET) & PMUC_VRET_MASK) != PMUC_VRET_RUN ||
      (getreg32(PMUC_BUCK2) & PMUC_BUCK_MASK) != PMUC_BUCK_LOW)
    {
      return -EIO;
    }

  return OK;
}

#ifdef CONFIG_SF32_EPD_PSRAM_OFF
/* EPD GYD7N6 (QFN80) only. MPI1/SA PSRAM uses VDD18_VOUT. MPI2/SB
 * NOR and XIP are on the independent VDDIOSB 3.3 V board rail. This
 * SRAM-only configuration never accesses the PSRAM initialized by SFBL.
 * Power it down once at boot. No data retention or wake reinitialization.
 */

static int epd_psram_off(void)
{
  const uint32_t mask = SF32_PINMUX_FSEL_MASK | SF32_PINMUX_PE |
                        SF32_PINMUX_PS | SF32_PINMUX_IE | SF32_PINMUX_POE;
  const uintptr_t cs = SF32_PINMUX1_BASE + 5u * 4u;
  bool enabled = (getreg32(HP_ENR2) & HP_MPI1_GATE) != 0;

  if (enabled && (getreg32(MPI1_SR) & MPI1_BUSY) != 0)
    {
      return -EBUSY;
    }

  /* SA00..SA12 precede SB00. Pull CS (SA05) high before disconnecting
   * data and clocks. Remove all SA pulls before the rail goes away.
   */

  if (getreg32(PMUC_PERI_LDO) & PMUC_LDO18_EN)
    {
      modifyreg32(cs, mask, SF32_PINMUX_PE | SF32_PINMUX_PS);
    }

  if (enabled)
    {
      modifyreg32(MPI1_CR, MPI1_EN, 0);
    }

  for (unsigned int pin = 0; pin < 13; ++pin)
    {
      const uintptr_t pad = SF32_PINMUX1_BASE + pin * 4u;
      modifyreg32(pad, mask, 0);
      if (getreg32(pad) & mask)
        {
          return -EIO;
        }
    }

  putreg32(HP_MPI1_GATE, HP_ECR2);
  modifyreg32(PMUC_PERI_LDO, PMUC_LDO18_EN, PMUC_LDO18_PD);
  __asm__ volatile ("dsb sy" ::: "memory");

  return ((getreg32(PMUC_PERI_LDO) & PMUC_LDO18_EN) ||
          (getreg32(HP_ENR2) & HP_MPI1_GATE)) ? -EIO : OK;
}
#endif

int sf32_pm_prepare(void)
{
  irqstate_t flags;
  int ret;

  if ((getreg32(HP_ACR) & 0x80000002u) != 0x80000002u ||
      (getreg32(HP_ISSR) & 3u) != 0)
    {
      return -EIO;
    }

  flags = up_irq_save();
#ifdef CONFIG_SF32_EPD_HIBERNATE
  sf32_rtc_boot();
#endif
  epd_clocks();
  ret = epd_pmu_configure();
#ifdef CONFIG_SF32_EPD_PSRAM_OFF
  if (ret == OK)
    {
      ret = epd_psram_off();
    }
#endif

  if (ret < 0)
    {
      up_irq_restore(flags);
      return ret;
    }

  /* W1C clock gates for unused mailbox, USART2, EFUSE, AES, CRC, TRNG,
   * GP/basic timers, SECU, I2C1/2, MPI3, I2C3, USART3, GPADC and I2C4.
   */

  putreg32(0x1887f812u, HP_ECR1);
  putreg32(0x02401108u, HP_ECR2);

  if ((getreg32(HP_ISSR) & LP_ACTIVE) != 0)
    {
      modifyreg32(LP_WER, 0, 1u << 6); /* HP2LP request can wake LPSYS */
      putreg32((1u << 31) | (1u << 2) | 3u, LP_PMR); /* CPUWAIT + standby */
      /* LP_ACTIVE is software-maintained. Do not write LPSYS after the
       * standby request, or use its handshake bit as a sleep sensor. */
    }

  up_irq_restore(flags);
  if ((getreg32(HP_CSR) & 0x30f3u) != 0x3001u ||
      (getreg32(HP_DLL1) & 1) || (getreg32(HP_DLL2) & 1))
    {
      return -EIO;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  g_ready = true;
  return OK;
}
