/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_serial.c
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

/* Native SF32LB57 USART1 lower half.
 *
 * Scope (M1C): one port, USART1 = the board's debug console (PA18 RXD,
 * PA19 TXD, 1000000 8N1, no flow control).  This is a real NuttX serial
 * lower half: register-level, interrupt driven RX, polled/IRQ driven TX,
 * and a /dev/console + /dev/ttyS0 character device.
 *
 * What this driver owns:
 *   - CR1 framing bits (word length, parity, enable)
 *   - CR2 stop bits
 *   - BRR, computed from BOARD_CONSOLE_CLOCK (measured: 48 MHz) and the baud
 *     rate, using 16x oversampling
 *   - RXNE/TXE/error interrupts on USART1_IRQn (NuttX IRQ 75)
 *
 * What it does NOT own yet (see docs/boot-contract.md):
 *   - pin mux: PA18/PA19 are still whatever the bootloader programmed.  A
 *     native pinmux driver is a separate batch; the register values are
 *     verified working (the console prints), so this is an inherited
 *     assumption, not a silent stub.
 *   - the USART kernel clock: 48 MHz is measured from the live divider of
 *     the running firmware, not programmed here.
 *
 * No HAL type, handle or function is used or exposed.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <syslog.h>
#include <debug.h>

#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/serial/serial.h>

#include <arch/board/board.h>

#include "arm_internal.h"
#include "sf32_pinmux.h"
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_usart.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifdef CONFIG_DEV_CONSOLE
#  define HAVE_SERIAL_CONSOLE 1
#endif

#ifndef CONFIG_SF32_USART1_RXBUFSIZE
#  define SF32_USART1_RXBUFSIZE 256
#else
#  define SF32_USART1_RXBUFSIZE CONFIG_SF32_USART1_RXBUFSIZE
#endif

#ifndef CONFIG_SF32_USART1_TXBUFSIZE
#  define SF32_USART1_TXBUFSIZE 256
#else
#  define SF32_USART1_TXBUFSIZE CONFIG_SF32_USART1_TXBUFSIZE
#endif

#define SF32_USART1          (&g_usart1_priv)
#define CONSOLE_DEV          g_usart1_dev
#define TTYS0_DEV            g_usart1_dev

/* Error flags reported to the upper half in the receive status word */

#define SF32_USART_ERRFLAGS  (SF32LB57_USART_ISR_PE |  \
                              SF32LB57_USART_ISR_FE |  \
                              SF32LB57_USART_ISR_NE |  \
                              SF32LB57_USART_ISR_ORE)

#define SF32_USART_ICR_ERRS  (SF32LB57_USART_ICR_PECF | \
                              SF32LB57_USART_ICR_FECF | \
                              SF32LB57_USART_ICR_NCF  | \
                              SF32LB57_USART_ICR_ORECF)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf32_usart_s
{
  struct uart_dev_s dev;      /* NuttX serial device (must be first) */
  uint32_t          base;     /* Register block base address */
  uint32_t          irq;      /* NuttX IRQ number */
  uint32_t          clock;    /* USART kernel clock in Hz */
  uint32_t          baud;     /* Configured baud rate */
  uint32_t          ie;       /* Enabled interrupt bits (CR1/CR3 image) */
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int  sf32_setup(struct uart_dev_s *dev);
static void sf32_shutdown(struct uart_dev_s *dev);
static int  sf32_attach(struct uart_dev_s *dev);
static void sf32_detach(struct uart_dev_s *dev);
static int  sf32_ioctl(struct file *filep, int cmd, unsigned long arg);
static int  sf32_receive(struct uart_dev_s *dev, unsigned int *status);
static void sf32_rxint(struct uart_dev_s *dev, bool enable);
static bool sf32_rxavailable(struct uart_dev_s *dev);
static void sf32_send(struct uart_dev_s *dev, int ch);
static void sf32_txint(struct uart_dev_s *dev, bool enable);
static bool sf32_txready(struct uart_dev_s *dev);
static bool sf32_txempty(struct uart_dev_s *dev);
static int  sf32_interrupt(int irq, void *context, void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct uart_ops_s g_usart1_ops =
{
  .setup       = sf32_setup,
  .shutdown    = sf32_shutdown,
  .attach      = sf32_attach,
  .detach      = sf32_detach,
  .ioctl       = sf32_ioctl,
  .receive     = sf32_receive,
  .rxint       = sf32_rxint,
  .rxavailable = sf32_rxavailable,
  .send        = sf32_send,
  .txint       = sf32_txint,
  .txready     = sf32_txready,
  .txempty     = sf32_txempty,
};

static char g_usart1_rxbuffer[SF32_USART1_RXBUFSIZE];
static char g_usart1_txbuffer[SF32_USART1_TXBUFSIZE];

/* Diagnostic counters, readable from the debugger (or a future /proc entry).
 * They separate "the receiver could not keep up" (ORE) from "the signal was
 * not clean" (FE/NE/PE) - the distinction H-06 asks for when input is lost.
 */

volatile uint32_t g_sf32_usart1_rxbytes;
volatile uint32_t g_sf32_usart1_pe;
volatile uint32_t g_sf32_usart1_fe;
volatile uint32_t g_sf32_usart1_ne;
volatile uint32_t g_sf32_usart1_ore;

/* True once arm_earlyserialinit() programmed the port successfully. */

static bool g_usart1_early_ok;

static struct sf32_usart_s g_usart1_priv =
{
  .base  = SF32LB57_USART1_BASE,
  .irq   = SF32_IRQ_USART1,
  .clock = BOARD_CONSOLE_CLOCK,
  .baud  = BOARD_CONSOLE_BAUD,
};

static struct uart_dev_s g_usart1_dev =
{
  .ops          = &g_usart1_ops,
  .priv         = &g_usart1_priv,
  .isconsole    = true,
  .recv =
  {
    .size   = SF32_USART1_RXBUFSIZE,
    .buffer = g_usart1_rxbuffer,
  },
  .xmit =
  {
    .size   = SF32_USART1_TXBUFSIZE,
    .buffer = g_usart1_txbuffer,
  },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Register access helpers (kept local so the driver stays HAL-free) */

static inline uint32_t sf32_getreg(struct sf32_usart_s *priv, uint32_t offset)
{
  return getreg32(priv->base + offset);
}

static inline void sf32_putreg(struct sf32_usart_s *priv, uint32_t offset,
                               uint32_t value)
{
  putreg32(value, priv->base + offset);
}

/****************************************************************************
 * Name: sf32_baud_divisor
 *
 * Description:
 *   Compute BRR for 16x oversampling.  BRR == USARTDIV * 16 and, for
 *   OVER8 == 0, baud = fck / BRR, i.e. BRR = fck / baud.
 *
 *   Measured check: 48 MHz / 1000000 = 0x30, which is exactly what the
 *   running firmware uses on this board.
 *
 ****************************************************************************/

static uint32_t sf32_baud_divisor(uint32_t clock, uint32_t baud)
{
  if (baud == 0)
    {
      return 0;
    }

  return (clock + (baud / 2)) / baud;
}

/****************************************************************************
 * Name: sf32_setup
 *
 * Description:
 *   Configure line parameters.  Called on the first open and again whenever
 *   the port is reconfigured.
 *
 ****************************************************************************/

static int sf32_setup(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  uint32_t cr1;
  uint32_t cr2;
  uint32_t brr;

  brr = sf32_baud_divisor(priv->clock, priv->baud);
  if (brr == 0 || brr > 0xffff)
    {
      serr("ERROR: unsupported baud %lu at clock %lu\n",
           (unsigned long)priv->baud, (unsigned long)priv->clock);
      return -EINVAL;
    }

  /* Disable the peripheral while changing the frame format. */

  cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);
  sf32_putreg(priv, SF32LB57_USART_CR1_OFFSET,
              cr1 & ~SF32LB57_USART_CR1_UE);

  /* 8 data bits, no parity, one stop bit, no flow control.  The word length
   * field is two bits wide and 8 bits is encoded as M=10, so it must be set
   * explicitly - leaving it at zero would select 6-bit frames.
   */

  cr1 &= ~(SF32LB57_USART_CR1_M_MASK |
           SF32LB57_USART_CR1_PCE |
           SF32LB57_USART_CR1_PS  |
           SF32LB57_USART_CR1_OVER8);
  cr1 |= SF32LB57_USART_CR1_M_8B;
  cr1 &= ~(SF32LB57_USART_CR1_RXNEIE |
           SF32LB57_USART_CR1_TXEIE  |
           SF32LB57_USART_CR1_PEIE);

  cr2  = sf32_getreg(priv, SF32LB57_USART_CR2_OFFSET);
  cr2 &= ~SF32LB57_USART_CR2_STOP;

  sf32_putreg(priv, SF32LB57_USART_CR2_OFFSET, cr2);
  sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, 0);
  sf32_putreg(priv, SF32LB57_USART_BRR_OFFSET, brr);

  /* Enable transmitter, receiver and the peripheral. */

  sf32_putreg(priv, SF32LB57_USART_CR1_OFFSET,
              cr1 | SF32LB57_USART_CR1_UE |
                    SF32LB57_USART_CR1_TE |
                    SF32LB57_USART_CR1_RE);

  priv->ie = 0;

  sinfo("USART1: clock %lu Hz, baud %lu, BRR 0x%lx\n",
        (unsigned long)priv->clock, (unsigned long)priv->baud,
        (unsigned long)brr);

  return OK;
}

/****************************************************************************
 * Name: sf32_shutdown
 ****************************************************************************/

static void sf32_shutdown(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  uint32_t cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);

  sf32_putreg(priv, SF32LB57_USART_CR1_OFFSET,
              cr1 & ~(SF32LB57_USART_CR1_UE |
                      SF32LB57_USART_CR1_RXNEIE |
                      SF32LB57_USART_CR1_TXEIE |
                      SF32LB57_USART_CR1_PEIE));
  priv->ie = 0;
}

/****************************************************************************
 * Name: sf32_attach
 *
 * Description:
 *   Attach the USART1 interrupt.  Interrupt sources stay masked until
 *   sf32_rxint()/sf32_txint() enable them.
 *
 ****************************************************************************/

static int sf32_attach(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  int ret;

  ret = irq_attach(priv->irq, sf32_interrupt, dev);
  if (ret == OK)
    {
      up_enable_irq(priv->irq);
    }

  return ret;
}

/****************************************************************************
 * Name: sf32_detach
 ****************************************************************************/

static void sf32_detach(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  sf32_rxint(dev, false);
  sf32_txint(dev, false);
  up_disable_irq(priv->irq);
  irq_detach(priv->irq);
}

/****************************************************************************
 * Name: sf32_ioctl
 ****************************************************************************/

static int sf32_ioctl(struct file *filep, int cmd, unsigned long arg)
{
  /* Line reconfiguration through TCSETS is not implemented yet: the driver
   * configures the fixed board console parameters in sf32_setup().  Return
   * an explicit error instead of pretending the request was applied.
   */

  return -ENOTTY;
}

/****************************************************************************
 * Name: sf32_receive
 ****************************************************************************/

static int sf32_receive(struct uart_dev_s *dev, unsigned int *status)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  uint32_t isr = sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET);

  if (status != NULL)
    {
      *status = isr & SF32_USART_ERRFLAGS;
    }

  /* Reading RDR clears RXNE.  Error flags are cleared through ICR. */

  if ((isr & SF32_USART_ERRFLAGS) != 0)
    {
      sf32_putreg(priv, SF32LB57_USART_ICR_OFFSET, SF32_USART_ICR_ERRS);
    }

  g_sf32_usart1_rxbytes++;

  return (int)(sf32_getreg(priv, SF32LB57_USART_RDR_OFFSET) & 0xff);
}

/****************************************************************************
 * Name: sf32_rxint
 ****************************************************************************/

static void sf32_rxint(struct uart_dev_s *dev, bool enable)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  irqstate_t flags;
  uint32_t cr1;
  uint32_t cr3;

  flags = enter_critical_section();

  cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);
  cr3 = sf32_getreg(priv, SF32LB57_USART_CR3_OFFSET);

#ifndef CONFIG_SUPPRESS_SERIAL_INTS
  if (enable)
    {
      cr1 |= SF32LB57_USART_CR1_RXNEIE;
      cr3 |= SF32LB57_USART_CR3_EIE;
    }
  else
#endif
    {
      cr1 &= ~SF32LB57_USART_CR1_RXNEIE;
      cr3 &= ~SF32LB57_USART_CR3_EIE;
    }

  sf32_putreg(priv, SF32LB57_USART_CR1_OFFSET, cr1);
  sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, cr3);

  leave_critical_section(flags);
}

/****************************************************************************
 * Name: sf32_rxavailable
 ****************************************************************************/

static bool sf32_rxavailable(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  return (sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET) &
          SF32LB57_USART_ISR_RXNE) != 0;
}

/****************************************************************************
 * Name: sf32_send
 ****************************************************************************/

static void sf32_send(struct uart_dev_s *dev, int ch)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  sf32_putreg(priv, SF32LB57_USART_TDR_OFFSET, (uint32_t)(ch & 0xff));
}

/****************************************************************************
 * Name: sf32_txint
 ****************************************************************************/

static void sf32_txint(struct uart_dev_s *dev, bool enable)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;
  irqstate_t flags;
  uint32_t cr1;

  flags = enter_critical_section();

  cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);
  if (enable)
    {
      cr1 |= SF32LB57_USART_CR1_TXEIE;
    }
  else
    {
      cr1 &= ~SF32LB57_USART_CR1_TXEIE;
    }

  sf32_putreg(priv, SF32LB57_USART_CR1_OFFSET, cr1);

  leave_critical_section(flags);
}

/****************************************************************************
 * Name: sf32_txready
 ****************************************************************************/

static bool sf32_txready(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  return (sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET) &
          SF32LB57_USART_ISR_TXE) != 0;
}

/****************************************************************************
 * Name: sf32_txempty
 ****************************************************************************/

static bool sf32_txempty(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  return (sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET) &
          SF32LB57_USART_ISR_TC) != 0;
}

/****************************************************************************
 * Name: sf32_interrupt
 *
 * Description:
 *   USART1 interrupt handler.  Bounded loop: each pass must make progress.
 *
 ****************************************************************************/

static int sf32_interrupt(int irq, void *context, void *arg)
{
  struct uart_dev_s  *dev  = (struct uart_dev_s *)arg;
  struct sf32_usart_s *priv;
  int passes;

  DEBUGASSERT(dev != NULL && dev->priv != NULL);
  priv = (struct sf32_usart_s *)dev->priv;

  for (passes = 0; passes < 64; passes++)
    {
      uint32_t isr = sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET);
      uint32_t cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);
      bool     progress = false;

      if ((isr & SF32_USART_ERRFLAGS) != 0)
        {
          /* Overrun/framing/noise/parity: count, then clear so the next
           * character can be received.
           */

          if ((isr & SF32LB57_USART_ISR_ORE) != 0)
            {
              g_sf32_usart1_ore++;
            }

          if ((isr & SF32LB57_USART_ISR_FE) != 0)
            {
              g_sf32_usart1_fe++;
            }

          if ((isr & SF32LB57_USART_ISR_NE) != 0)
            {
              g_sf32_usart1_ne++;
            }

          if ((isr & SF32LB57_USART_ISR_PE) != 0)
            {
              g_sf32_usart1_pe++;
            }

          sf32_putreg(priv, SF32LB57_USART_ICR_OFFSET, SF32_USART_ICR_ERRS);
          progress = true;
        }

      if ((isr & SF32LB57_USART_ISR_RXNE) != 0)
        {
          uart_recvchars(dev);
          progress = true;
        }

      if ((isr & SF32LB57_USART_ISR_TXE) != 0 && (cr1 & SF32LB57_USART_CR1_TXEIE))
        {
          uart_xmitchars(dev);
          progress = true;
        }

      if (!progress)
        {
          break;
        }
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: arm_earlyserialinit
 *
 * Description:
 *   Configure the console port before the serial driver is registered, so
 *   that the console works from up_initialize() onwards.
 *
 ****************************************************************************/

/****************************************************************************
 * Name: sf32_console_init
 *
 * Description:
 *   The one and only console initialization chain:
 *
 *     1. device pointer identity  (nothing is dereferenced before this)
 *     2. driver state fields      (base/clock must be the compile-time ones)
 *     3. console pinmux           (PA18/PA19, read-back verified)
 *     4. USART line setup         (framing + BRR + enable)
 *
 *   Every caller - the early boot hook and the later registration path -
 *   runs this whole chain.  A retry must never start in the middle: the
 *   review caught a bare sf32_setup() retry that skipped checks 1-3 and could
 *   register a console whose state was known to be bad (R1 follow-up).
 *
 *   Idempotent: pinmux and setup both tolerate being called again.
 *
 * Returned Value:
 *   Zero (OK) only when the complete chain succeeded, otherwise a negative
 *   errno.  g_usart1_early_ok mirrors the result.
 *
 ****************************************************************************/

static int sf32_console_init(void)
{
  struct sf32_usart_s *priv;
  int ret;

  g_usart1_early_ok = false;

  /* Check the pointer *identity* first: a stale/non-NULL pointer must not be
   * dereferenced, otherwise the diagnostic itself faults.
   */

  if (CONSOLE_DEV.priv != SF32_USART1)
    {
      arm_lowputs("\r\nSF32:ERROR console bad device pointer\r\n");
      return -EINVAL;
    }

  priv = (struct sf32_usart_s *)CONSOLE_DEV.priv;
  if (priv->base != SF32LB57_USART1_BASE || priv->clock != BOARD_CONSOLE_CLOCK)
    {
      arm_lowputs("\r\nSF32:ERROR console state not initialised\r\n");
      return -EINVAL;
    }

  /* Take ownership of the two console pads before touching the peripheral:
   * the board must not depend on the bootloader having left them muxed.
   */

  ret = sf32_pinmux_console_init();
  if (ret < 0)
    {
      arm_lowputs("\r\nSF32:ERROR console pinmux failed\r\n");
      return ret;
    }

  ret = sf32_setup(&CONSOLE_DEV);
  if (ret < 0)
    {
      arm_lowputs("\r\nSF32:ERROR console USART1 setup failed\r\n");
      return ret;
    }

  g_usart1_early_ok = true;
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: arm_earlyserialinit
 ****************************************************************************/

#ifdef USE_EARLYSERIALINIT
void arm_earlyserialinit(void)
{
  /* Called from __start() after .bss/.data are initialised.  The result is
   * latched in g_usart1_early_ok; arm_serialinit() decides what to do with a
   * failure.
   */

  (void)sf32_console_init();
}
#endif

/****************************************************************************
 * Name: arm_serialinit
 *
 * Description:
 *   Register the console and the first serial port.
 *
 ****************************************************************************/

void arm_serialinit(void)
{
  /* A retry, if any, must run the *whole* chain again - pointer identity,
   * state fields, pinmux and USART setup.  Never call sf32_setup() directly
   * from here: that was the defect the review found (R1 follow-up).
   */

  if (!g_usart1_early_ok)
    {
      if (sf32_console_init() == OK)
        {
          syslog(LOG_WARNING, "SF32: console init succeeded on retry"
                              " (full chain re-run)\n");
        }
    }

  if (!g_usart1_early_ok)
    {
      /* Do not register a console whose state is known to be untrustworthy:
       * it would turn every later problem into a misleading driver bug.  The
       * board cannot work without its console, so fail loudly and stop here
       * instead; the message goes through the raw polled path, which may
       * still work even when the driver setup did not.
       */

      _err("FATAL: USART1 console could not be configured, refusing to"
           " register /dev/console\n");
      PANIC();
      return;
    }

#ifdef HAVE_SERIAL_CONSOLE
  uart_register("/dev/console", &CONSOLE_DEV);
#endif
  uart_register("/dev/ttyS0", &TTYS0_DEV);
}
