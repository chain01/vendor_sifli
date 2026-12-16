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
#include <string.h>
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
#include "include/sf32_serial.h"
#ifdef CONFIG_SF32_UART_DMARX
#include "include/sf32_dmarx.h"
#endif
#include "sf32lb57x/sf32lb57_irq.h"
#include "sf32lb57x/sf32lb57_usart.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifdef CONFIG_DEV_CONSOLE
#  define HAVE_SERIAL_CONSOLE 1
#endif

#ifdef CONFIG_SF32_USART1_RXBUFSIZE
#  define SF32_USART1_RXBUFSIZE CONFIG_SF32_USART1_RXBUFSIZE
#elif defined(CONFIG_SF32_UART_DMARX)
/* With the DMA receive path the ring is filled in batches: the DMA announces
 * a half buffer (half of CONFIG_SF32_UART_DMARX_BUFSIZE) at a time, so the
 * NuttX ring has to be able to take a whole batch or every announcement loses
 * the overflow.  A 2 KiB DMA buffer therefore pairs with a 2 KiB ring.
 */

#  define SF32_USART1_RXBUFSIZE (CONFIG_SF32_UART_DMARX_BUFSIZE)
#else
#  define SF32_USART1_RXBUFSIZE 256
#endif

#ifndef CONFIG_SF32_USART1_TXBUFSIZE
#  define SF32_USART1_TXBUFSIZE 256
#else
#  define SF32_USART1_TXBUFSIZE CONFIG_SF32_USART1_TXBUFSIZE
#endif

/* USART CR3.DMAR: bit 6 (SDK drivers/cmsis/Include/usart.h). */
#define SF32_UART_CR3_DMAR    (1u << 6)

#define SF32_USART1          (&g_usart1_priv)

/* The interrupt path is copied to RAM at boot (.ramfunc).  The image executes
 * in place from SPI NOR, and even with the instruction cache on, a handler
 * that spans several cache lines still pays fetch stalls per character - the
 * measured cost was ~36 us per interrupt, 3.6 byte times at 1 Mbaud.  RAM
 * code removes the fetch from the critical path.
 *
 * NOT ENABLED YET.  Putting sf32_interrupt() and the receive/transmit
 * primitives in .ramfunc made the image assert inside interrupt handling
 * (spin_lock_irqsave_nopreempt, arm_hardfault.c:186) on the first frame, so
 * the placement needs the NuttX interrupt/spinlock assumptions reviewed
 * before it can be used.  The measurement above was taken without this
 * attribute; the I-cache alone is what batch C relies on.
 */

#define SF32_RAMFUNC __attribute__((section(".ramfunc"), noinline))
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

#ifdef CONFIG_SF32_UART_DMARX
static void sf32_dmarx_deliver(struct uart_dev_s *dev, bool from_rxint);
#endif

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
 *
 * The counters are layered (hardware / driver / transmit); see
 * include/sf32_serial.h for what each one can and cannot prove.  Everything
 * here is incremented from interrupt context with a single store, so no
 * critical section is needed on the counting path; the snapshot in
 * sf32_usart1_stats() is the only place that needs one.
 */

volatile uint32_t g_sf32_usart1_rxbytes;
volatile uint32_t g_sf32_usart1_pe;
volatile uint32_t g_sf32_usart1_fe;
volatile uint32_t g_sf32_usart1_ne;
volatile uint32_t g_sf32_usart1_ore;

volatile uint32_t g_sf32_usart1_txbytes;    /* characters handed to TDR */
volatile uint32_t g_sf32_usart1_firsterr;   /* ISR word of the first error */
volatile uint32_t g_sf32_usart1_rxoff;      /* RX interrupt disable count */
volatile uint32_t g_sf32_usart1_rxon;       /* RX interrupt enable count */
volatile uint32_t g_sf32_usart1_isrcount;   /* USART interrupts serviced */

#ifdef CONFIG_SF32_UART_TEST
/* Timing needs a free-running cycle counter (DWT CYCCNT via up_perf_*).  It
 * is compiled in only for the diagnostic image: reading it costs a register
 * access per interrupt, which the shipped image should not pay.
 */

volatile uint32_t g_sf32_usart1_isrmax;     /* longest handler run, cycles */
volatile uint32_t g_sf32_usart1_isrsum;     /* total handler cycles */
volatile uint32_t g_sf32_usart1_recvsum;    /* cycles spent inside uart_recvchars */
volatile uint32_t g_sf32_usart1_rxoffmax;   /* longest RX-off window, cycles */
volatile uint32_t g_sf32_usart1_isrgapmax;  /* longest service gap, cycles */
static uint32_t g_usart1_isrlast;           /* entry cycle of previous ISR */
static uint32_t g_usart1_rxoffstart;        /* cycle when RX was disabled */
#endif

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
#ifdef CONFIG_SF32_UART_DMARX
  /* setup() runs again when the tty layer opens the device.  Writing CR3 = 0
   * here cleared DMAR and silently stopped the receive DMA mid-run (the
   * symptom was a delivery call count of zero while the application still saw
   * the bytes that had already been buffered).
   */

  sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, SF32_UART_CR3_DMAR);
#else
  sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, 0);
#endif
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
#ifdef CONFIG_SF32_UART_DMARX
      /* Short packets must still be delivered promptly; the DMA
       * half/full events alone would hold a 31-byte burst until
       * the next boundary (measured: no event at all).
       */

      cr1 |= SF32LB57_USART_CR1_IDLEIE;
#endif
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

  /* Record the window in which the driver itself refused to be interrupted.
   * This is what distinguishes "the driver turned the receiver off" from
   * "the hardware overran while interrupts were allowed" - the two have very
   * different fixes, so they must not share a counter.
   */

  if (enable)
    {
      g_sf32_usart1_rxon++;

#ifdef CONFIG_SF32_UART_DMARX
      /* The ring has room again: move the next slice out of the DMA buffer.
       * This runs in thread context (uart_read), so it is the right place for
       * work that would otherwise lengthen the interrupt.
       */

      sf32_dmarx_deliver(dev, true);
#endif
#ifdef CONFIG_SF32_UART_TEST
      if (g_usart1_rxoffstart != 0)
        {
          uint32_t window = up_perf_gettime() - g_usart1_rxoffstart;
          if (window > g_sf32_usart1_rxoffmax)
            {
              g_sf32_usart1_rxoffmax = window;
            }

          g_usart1_rxoffstart = 0;
        }
#endif
    }
  else
    {
      g_sf32_usart1_rxoff++;
#ifdef CONFIG_SF32_UART_TEST
      if (g_usart1_rxoffstart == 0)
        {
          g_usart1_rxoffstart = up_perf_gettime();
        }
#endif
    }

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
  g_sf32_usart1_txbytes++;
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
 * Name: sf32_dmarx_deliver
 *
 * Description:
 *   Move whatever the DMA has produced since the last call into the NuttX
 *   receive ring.  Runs in interrupt context: no printing, no waiting.
 *
 *   The producer position is "wraps * size + pos".  A consumer that falls more
 *   than one buffer behind cannot be detected from the index alone, so a gap
 *   larger than the buffer is treated as an overwrite: those bytes are counted
 *   and skipped instead of silently replayed as if they were current.
 *
 ****************************************************************************/

#ifdef CONFIG_SF32_UART_DMARX
static volatile uint32_t g_dmarx_delivered; /* bytes moved into the ring     */
static volatile uint32_t g_dmarx_dropped;   /* bytes lost to ring overflow   */
static volatile uint32_t g_dmarx_overwrite; /* times the producer lapped us  */
static volatile uint32_t g_dmarx_calls;     /* delivery calls                */
static volatile uint32_t g_dmarx_ringfull;  /* delivery stopped: ring full   */
static volatile uint32_t g_dmarx_rxint;     /* deliveries from rxint(enable) */

static void sf32_dmarx_deliver(struct uart_dev_s *dev, bool from_rxint)
{
  struct uart_buffer_s *rxbuf = &dev->recv;
  uint32_t wraps;
  uint32_t pos;
  uint32_t dma_size = 0;
  const uint8_t *dma_base = sf32_dmarx_buffer(&dma_size);
  uint32_t produced;
  uint32_t available;
  uint32_t copied = 0;
  irqstate_t flags;

  g_dmarx_calls++;
  if (from_rxint)
    {
      g_dmarx_rxint++;
    }

  if (dma_size == 0)
    {
      return;
    }

  /* Serialize the producer snapshot with consumption. A DMA or IDLE
   * IRQ must not advance the consumer between the two reads.
   */

  flags = uart_spinlock(dev, false);
  pos = sf32_dmarx_position(&wraps);
  produced = wraps + pos;
  available = produced - g_dmarx_delivered;

  if (available > dma_size)
    {
      /* The consumer was lapped: those bytes are already gone.  Skip them
       * explicitly instead of delivering stale data.
       */

      g_dmarx_overwrite++;
      g_dmarx_delivered = produced - dma_size;
      available = dma_size;
    }

  /* Copy at most one slice per call.  The rest stays in the DMA buffer and is
   * picked up when the tty layer asks for more input (sf32_rxint(true)), which
   * it does as soon as the ring has room again.  Doing the whole batch here
   * held the interrupt for hundreds of microseconds while the DMA kept
   * filling - that was the measured 496 us handler.
   */

  while (available > 0 && copied < CONFIG_SF32_UART_DMARX_SLICE)
    {
      uint32_t head = rxbuf->head;
      uint32_t tail = rxbuf->tail;
      uint32_t free;
      uint32_t chunk;
      uint32_t offset;
      uint32_t ring_left;
      uint32_t src_left;

      free = (head >= tail) ? (rxbuf->size - 1 - (head - tail))
                            : (tail - head - 1);
      if (free == 0)
        {
          g_dmarx_ringfull++;
          break;
        }

      chunk = available;
      if (chunk > free)
        {
          chunk = free;
        }

      if (chunk > CONFIG_SF32_UART_DMARX_SLICE - copied)
        {
          chunk = CONFIG_SF32_UART_DMARX_SLICE - copied;
        }

      offset    = g_dmarx_delivered % dma_size;
      ring_left = rxbuf->size - head;
      src_left  = dma_size - offset;

      if (chunk > ring_left)
        {
          chunk = ring_left;
        }

      if (chunk > src_left)
        {
          chunk = src_left;
        }

      memcpy(&rxbuf->buffer[head], &dma_base[offset], chunk);

      head += chunk;
      if (head >= rxbuf->size)
        {
          head = 0;
        }

      rxbuf->head = head;
      g_dmarx_delivered += chunk;
      available -= chunk;
      copied += chunk;
    }

  uart_spinunlock(dev, false, flags);

  if (copied > 0)
    {
      uart_datareceived(dev);
    }
}
#endif /* CONFIG_SF32_UART_DMARX */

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

#ifdef CONFIG_SF32_UART_TEST
  uint32_t entry = up_perf_gettime();
  uint32_t gap;

  /* Service spacing, not arrival latency: the previous entry also happened
   * while characters were flowing, so the gap bounds how long a character
   * could have waited for this handler (it may be shorter than the true
   * arrival-to-entry time, never longer).
   */

  if (g_usart1_isrlast != 0)
    {
      gap = entry - g_usart1_isrlast;

      /* A gap longer than 10 ms of line time means the line was idle, not
       * that the receiver was starved: at 1 Mbaud that is 1000 characters.
       * Keeping those out of the maximum is what makes this figure mean
       * "service spacing while data was flowing".
       */

      if (gap < (BOARD_HCLK_FREQUENCY / 100) && gap > g_sf32_usart1_isrgapmax)
        {
          g_sf32_usart1_isrgapmax = gap;
        }
    }

  g_usart1_isrlast = entry;
#endif

  DEBUGASSERT(dev != NULL && dev->priv != NULL);
  priv = (struct sf32_usart_s *)dev->priv;

  g_sf32_usart1_isrcount++;

  for (passes = 0; passes < 64; passes++)
    {
      uint32_t isr = sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET);
      uint32_t cr1 = sf32_getreg(priv, SF32LB57_USART_CR1_OFFSET);
      bool     progress = false;

      if ((isr & SF32_USART_ERRFLAGS) != 0)
        {
          /* Keep the first error word: it is the only record of *which*
           * flags fired together the very first time, which a per-flag
           * counter set cannot reconstruct.
           */

          if (g_sf32_usart1_firsterr == 0)
            {
              g_sf32_usart1_firsterr = isr & SF32_USART_ERRFLAGS;
            }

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

#ifdef CONFIG_SF32_UART_DMARX
      if ((isr & SF32LB57_USART_ISR_IDLE) != 0)
        {
          /* Idle line: the packet stopped short of a half/full boundary.
           * Clear IDLECF and hand over what arrived.
           */

          sf32_putreg(priv, SF32LB57_USART_ICR_OFFSET,
                      SF32LB57_USART_ICR_IDLECF);
          sf32_dmarx_deliver(dev, false);
          progress = true;
        }
#endif

      if ((isr & SF32LB57_USART_ISR_RXNE) != 0)
        {
          bool read_rdr = true;

#ifdef CONFIG_SF32_UART_DMARX
          /* The DMA owns RDR once DMAR is set; reading it here would steal
           * bytes from the DMA stream.
           */

          if ((sf32_getreg(priv, SF32LB57_USART_CR3_OFFSET) &
               SF32_UART_CR3_DMAR) != 0)
            {
              read_rdr = false;
            }
#endif

          if (read_rdr)
            {
#ifdef CONFIG_SF32_UART_TEST
              {
                uint32_t t0 = up_perf_gettime();

                uart_recvchars(dev);

                /* Split the handler cost: how much is the generic upper half
                 * (ring insert, poll notify, semaphore post) versus our own
                 * register work.
                 */

                g_sf32_usart1_recvsum += up_perf_gettime() - t0;
              }
#else
              uart_recvchars(dev);
#endif
            }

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

#ifdef CONFIG_SF32_UART_TEST
  {
    uint32_t elapsed = up_perf_gettime() - entry;
    g_sf32_usart1_isrsum += elapsed;
    if (elapsed > g_sf32_usart1_isrmax)
      {
        g_sf32_usart1_isrmax = elapsed;
      }
  }
#endif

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

#ifdef CONFIG_SF32_UART_DMARX
  /* Hand the receive path to the DMA.  From here on the USART ISR no longer
   * reads RDR for data (only IDLE and errors); the DMA fills its circular
   * buffer and the ISR moves bytes into the NuttX ring.
   */

  if (sf32_dmarx_start(CONFIG_SF32_UART_DMARX_BUFSIZE) < 0)
    {
      _err("FATAL: USART1 receive DMA could not be started\n");
      PANIC();
    }

  syslog(LOG_INFO, "SF32: USART1 receive on DMA (%u byte ring)\n",
         CONFIG_SF32_UART_DMARX_BUFSIZE);
#endif
}

/****************************************************************************
 * Name: sf32_usart1_stats / sf32_usart1_stats_reset
 *
 * Description:
 *   Layered counter snapshot for the receive/transmit path.  The critical
 *   section only copies words: no formatting, no printing, no allocation.
 *   This is what the raw/no-echo measurement uses to say whether a missing
 *   character was an overrun, a ring drop, or something else.
 *
 ****************************************************************************/

void sf32_usart1_stats(FAR struct sf32_usart_stats_s *out)
{
  irqstate_t flags;

  if (out == NULL)
    {
      return;
    }

  flags = enter_critical_section();

  out->ore         = g_sf32_usart1_ore;
  out->fe          = g_sf32_usart1_fe;
  out->ne          = g_sf32_usart1_ne;
  out->pe          = g_sf32_usart1_pe;
  out->first_error = g_sf32_usart1_firsterr;

#ifdef CONFIG_SF32_UART_DMARX
  /* With DMA the ISR path no longer reads RDR, so "pulled out of the
   * hardware" is what the DMA delivered into the ring.
   */
  out->rdr_reads = g_dmarx_delivered;
  out->dmarx_bytes = g_dmarx_delivered;
  out->dmarx_dropped = g_dmarx_dropped;
  out->dmarx_overwrite = g_dmarx_overwrite;
  out->dmarx_calls     = g_dmarx_calls;
  out->dmarx_ringfull  = g_dmarx_ringfull;
  out->dmarx_rxint     = g_dmarx_rxint;
#else
  out->rdr_reads   = g_sf32_usart1_rxbytes;
  out->dmarx_bytes = 0;
  out->dmarx_dropped = 0;
  out->dmarx_overwrite = 0;
  out->dmarx_calls = 0;
  out->dmarx_ringfull = 0;
  out->dmarx_rxint = 0;
#endif
  out->rxint_off   = g_sf32_usart1_rxoff;
  out->rxint_on    = g_sf32_usart1_rxon;

  out->tdr_writes  = g_sf32_usart1_txbytes;

  out->isr_count   = g_sf32_usart1_isrcount;

#ifdef CONFIG_SF32_UART_TEST
  out->isr_sum_cyc     = g_sf32_usart1_isrsum;
  out->recv_sum_cyc    = g_sf32_usart1_recvsum;
  out->isr_max_cyc     = g_sf32_usart1_isrmax;
  out->rxoff_max_cyc   = g_sf32_usart1_rxoffmax;
  out->isr_gap_max_cyc = g_sf32_usart1_isrgapmax;
  out->cycle_freq      = (uint32_t)up_perf_getfreq();
  out->sample_cycles   = up_perf_gettime();
#else
  out->isr_sum_cyc     = 0;
  out->recv_sum_cyc    = 0;
  out->isr_max_cyc     = 0;
  out->rxoff_max_cyc   = 0;
  out->isr_gap_max_cyc = 0;
  out->cycle_freq      = 0;
  out->sample_cycles   = 0;
#endif

  leave_critical_section(flags);
}

#ifdef CONFIG_SF32_UART_DMARX
/****************************************************************************
 * Name: sf32_usart1_dma_event
 *
 * Description:
 *   Called from the DMA interrupt when a half-transfer or transfer-complete
 *   event happened.  Without this the ring was only fed on idle-line
 *   interrupts, i.e. once per packet instead of every half buffer.
 *
 ****************************************************************************/

void sf32_usart1_dma_event(void)
{
  sf32_dmarx_deliver(&CONSOLE_DEV, false);
}

#ifdef CONFIG_SF32_PM
/* Called with IRQ delivery masked. The channel remains configured so
 * that CNDTR, circular-buffer contents and consumer offsets survive.
 * Stop the request first, then recheck for a byte racing the transition.
 */

int sf32_usart1_pm_pause(void)
{
  struct sf32_usart_s *priv = SF32_USART1;
  uint32_t cr3 = sf32_getreg(priv, SF32LB57_USART_CR3_OFFSET);
  uint32_t laps;
  uint32_t pos;
  uint32_t busy = SF32LB57_USART_ISR_BUSY | SF32LB57_USART_ISR_RXNE |
                  SF32LB57_USART_ISR_ORE | SF32LB57_USART_ISR_IDLE;

  if (!(cr3 & SF32_UART_CR3_DMAR) ||
      CONSOLE_DEV.recv.head != CONSOLE_DEV.recv.tail ||
      (sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET) & busy))
    {
      return -EBUSY;
    }

  sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, cr3 & ~SF32_UART_CR3_DMAR);
  __asm__ volatile ("dsb sy" ::: "memory");
  pos = sf32_dmarx_position(&laps);
  if (pos + laps != g_dmarx_delivered ||
      (sf32_getreg(priv, SF32LB57_USART_ISR_OFFSET) & busy))
    {
      sf32_putreg(priv, SF32LB57_USART_CR3_OFFSET, cr3);
      return -EBUSY;
    }

  return OK;
}

void sf32_usart1_pm_resume(void)
{
  modifyreg32(SF32LB57_USART1_BASE + SF32LB57_USART_CR3_OFFSET, 0,
              SF32_UART_CR3_DMAR);
}
#endif
#endif

void sf32_usart1_stats_reset(void)
{
  irqstate_t flags;

  flags = enter_critical_section();

  g_sf32_usart1_ore      = 0;
  g_sf32_usart1_fe       = 0;
  g_sf32_usart1_ne       = 0;
  g_sf32_usart1_pe       = 0;
  g_sf32_usart1_firsterr = 0;

  g_sf32_usart1_rxbytes  = 0;
  g_sf32_usart1_rxoff    = 0;
  g_sf32_usart1_rxon     = 0;

  g_sf32_usart1_txbytes  = 0;

  g_sf32_usart1_isrcount = 0;

#ifdef CONFIG_SF32_UART_TEST
  g_sf32_usart1_isrmax     = 0;
  g_sf32_usart1_isrsum     = 0;
  g_sf32_usart1_recvsum    = 0;
  g_sf32_usart1_rxoffmax   = 0;
  g_sf32_usart1_isrgapmax  = 0;
  g_usart1_isrlast         = 0;
  g_usart1_rxoffstart      = 0;
#endif

  leave_critical_section(flags);
}
