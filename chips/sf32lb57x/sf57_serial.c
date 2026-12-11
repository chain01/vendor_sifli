/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <nuttx/serial/serial.h>
#include <nuttx/arch.h>
#include <nuttx/spinlock.h>
#include <nuttx/signal.h>
#include <nuttx/clock.h>
#include <termios.h>
#include <errno.h>
#include "arm_internal.h"
#include "chip.h"
#include "sf57_regs.h"
#include "sf57_iochip.h"
#include <arch/chip/perf.h>

#define UART_M0          (1u << 12)
#define UART_M1          (1u << 28)
#define UART_PARITY      (1u << 10)
#define UART_PARITY_ODD  (1u << 9)
#define UART_PEIE        (1u << 8)
#define UART_STOP        (3u << 12)
#define UART_CTSE        (1u << 9)
#define UART_RTSE        (1u << 8)
#define UART_ERROR_IRQ   (1u << 0)
#ifndef CONFIG_SF57_USART1_RTS_PIN
#  define CONFIG_SF57_USART1_RTS_PIN 41
#endif
#ifndef CONFIG_SF57_USART1_CTS_PIN
#  define CONFIG_SF57_USART1_CTS_PIN 42
#endif
#define UART_RTS_FUNC SF57_FREEIO_USART1_RTS
#define UART_CTS_FUNC SF57_FREEIO_USART1_CTS
#define UART_RTS_PAD CONFIG_SF57_USART1_RTS_PIN
#define UART_CTS_PAD CONFIG_SF57_USART1_CTS_PIN

struct sf57_uart_settings_s
{
  speed_t speed;
  tcflag_t cflag;
};

static struct sf57_uart_settings_s g_uart_settings =
{
  .speed = CONFIG_USART1_BAUD,
  .cflag = CS8 | CREAD | CLOCAL
};

void sf57_uart_setup(void)
{
  putreg32(SF57_RCC_PINMUX | SF57_RCC_USART1, SF57_RCC_ESR1);
  modifyreg32(SF57_PIN_PA(18), 0xfffu,
              SF57_PIN_UART | SF57_PIN_PULLUP | SF57_PIN_INPUT);
  modifyreg32(SF57_PIN_PA(19), 0xfffu,
              SF57_PIN_UART | SF57_PIN_PULLUP | SF57_PIN_INPUT);
#if defined(CONFIG_USART1_IFLOWCONTROL) || defined(CONFIG_USART1_OFLOWCONTROL)
  sf57_pinmux_set_freeio(CONFIG_SF57_USART1_RTS_PIN,
                         UART_RTS_FUNC, 0);
  sf57_pinmux_set_freeio(CONFIG_SF57_USART1_CTS_PIN,
                         UART_CTS_FUNC, SF57_PULLUP);
#endif
  putreg32(0, SF57_UART_CR1);
  putreg32(0, SF57_UART_CR2);
  putreg32(0, SF57_UART_CR3);
  putreg32(SF57_UART_ENABLE, SF57_UART_CR1);
  modifyreg32(SF57_UART_MISC, 15, 6);
  putreg32((SF57_XTAL_HZ + CONFIG_USART1_BAUD / 2) / CONFIG_USART1_BAUD,
           SF57_UART_BRR);
  putreg32(SF57_UART_ERRORS, SF57_UART_ICR);
}

void arm_lowputc(char ch)
{
  while ((getreg32(SF57_UART_ISR) & SF57_UART_TXE) == 0) {}
  putreg32((uint8_t)ch, SF57_UART_TDR);
}

void up_putc(int ch)
{
  arm_lowputc(ch);
}

static int sf57_setup(struct uart_dev_s *dev)
{
  sf57_uart_setup();
  return OK;
}

static void sf57_shutdown(struct uart_dev_s *dev)
{
  modifyreg32(SF57_UART_CR1, SF57_UART_RXNE | SF57_UART_TXE, 0);
}

static int sf57_interrupt(int irq, void *context, void *arg)
{
  struct uart_dev_s *dev = arg;
  uint32_t status = getreg32(SF57_UART_ISR);
  uint32_t enabled = getreg32(SF57_UART_CR1);

  if ((status & enabled & SF57_UART_RXNE) != 0)
    uart_recvchars(dev);
  if ((status & enabled & SF57_UART_TXE) != 0)
    uart_xmitchars(dev);
  if (status & SF57_UART_ERRORS)
    putreg32(status & SF57_UART_ERRORS, SF57_UART_ICR);
  return OK;
}

static int sf57_attach(struct uart_dev_s *dev)
{
  int ret = irq_attach(SF57_USART1_IRQ, sf57_interrupt, dev);
  if (ret >= 0) up_enable_irq(SF57_USART1_IRQ);
  return ret;
}

static void sf57_detach(struct uart_dev_s *dev)
{
  up_disable_irq(SF57_USART1_IRQ);
  irq_detach(SF57_USART1_IRQ);
}

static int sf57_configure(struct uart_dev_s *dev,
                          struct sf57_uart_settings_s *current,
                          const struct termios *requested)
{
  tcflag_t flags = requested->c_cflag;
  tcflag_t bits = flags & CSIZE;
  bool parity = (flags & PARENB) != 0;
  bool iflow = false;
  bool oflow = false;
  uint32_t word_length;
  uint32_t baud_div;
  speed_t baud = requested->c_speed;
  uint32_t cr1;
  uint32_t cr2;
  uint32_t cr3;
  clock_t start;
  irqstate_t irqflags;

  /* M1 selects an 8-bit UART word. With parity enabled the UART uses
   * the most significant bit as parity, yielding seven payload bits.
   * M0|M1 selects nine bits and is required for eight data bits plus parity. */
  if (bits == CS7)
    {
      if (!parity) return -ENOTSUP;
      word_length = UART_M1;
    }
  else if (bits == CS8)
    word_length = parity ? (UART_M0 | UART_M1) : UART_M1;
  else
    return -ENOTSUP;

  if (baud < 3000 || baud > 3000000) return -EINVAL;
  baud_div = (SF57_XTAL_HZ + baud / 2) / baud;
  if (baud_div < 16 || baud_div > 0xfff) return -EINVAL;

#ifdef CONFIG_USART1_IFLOWCONTROL
  iflow = (flags & CRTS_IFLOW) != 0;
#else
  if (flags & CRTS_IFLOW) return -ENOTSUP;
#endif
#ifdef CONFIG_USART1_OFLOWCONTROL
  oflow = (flags & CCTS_OFLOW) != 0;
#else
  if (flags & CCTS_OFLOW) return -ENOTSUP;
#endif

  cr1 = getreg32(SF57_UART_CR1);
  cr2 = getreg32(SF57_UART_CR2);
  cr3 = getreg32(SF57_UART_CR3);
  cr1 &= ~(UART_M0 | UART_M1 | UART_PARITY | UART_PARITY_ODD | UART_PEIE);
  cr1 |= word_length | (parity ? UART_PARITY | UART_PEIE : 0) |
         ((parity && (flags & PARODD)) ? UART_PARITY_ODD : 0);
  cr2 = (cr2 & ~UART_STOP) | ((flags & CSTOPB) ? (2u << 12) : 0);
  cr3 &= ~(UART_RTSE | UART_CTSE | UART_ERROR_IRQ);
  if (iflow) cr3 |= UART_RTSE;
  if (oflow) cr3 |= UART_CTSE;
  if (parity) cr3 |= UART_ERROR_IRQ;

  /* Drain software-queued output as well as the current UART frame.
   * Otherwise changing baud can corrupt the NSH command echo that requested it.
   */
  start = clock_systime_ticks();
  for (;;)
    {
      irqstate_t lockflags = uart_spinlock(dev, false);
      bool pending = dev->xmit.head != dev->xmit.tail;
      uart_spinunlock(dev, false, lockflags);
      if (!pending) break;
      if (clock_systime_ticks() - start >= MSEC2TICK(250))
        return -ETIMEDOUT;
      nxsig_usleep(1000);
    }

  while ((getreg32(SF57_UART_ISR) & SF57_UART_TC) == 0)
    {
      if (clock_systime_ticks() - start >= MSEC2TICK(250))
        return -ETIMEDOUT;
    }

  irqflags = up_irq_save();
  putreg32(cr1 & ~SF57_UART_ENABLE, SF57_UART_CR1);
  putreg32(cr2, SF57_UART_CR2);
  putreg32(cr3, SF57_UART_CR3);
  putreg32(baud_div, SF57_UART_BRR);
  putreg32(cr1, SF57_UART_CR1);
  up_irq_restore(irqflags);

  current->speed = baud;
  current->cflag = flags;
  return OK;
}

static int sf57_ioctl(struct file *filep, int cmd, unsigned long arg)
{
#ifdef CONFIG_SERIAL_TERMIOS
  struct termios *settings = (struct termios *)(uintptr_t)arg;
  struct uart_dev_s *dev = filep->f_inode->i_private;
  struct sf57_uart_settings_s *current = dev->priv;

  if (cmd == TCGETS)
    {
      if (!settings) return -EINVAL;
      memset(settings, 0, sizeof(*settings));
      settings->c_speed = current->speed;
      settings->c_cflag = current->cflag;
#ifdef CONFIG_USART1_IFLOWCONTROL
      if (getreg32(SF57_UART_CR3) & UART_RTSE)
        settings->c_cflag |= CRTS_IFLOW;
#endif
#ifdef CONFIG_USART1_OFLOWCONTROL
      if (getreg32(SF57_UART_CR3) & UART_CTSE)
        settings->c_cflag |= CCTS_OFLOW;
#endif
      return OK;
    }
  else if (cmd == TCSETS)
    {
      if (!settings) return -EINVAL;
      return sf57_configure(dev, current, settings);
    }
#endif
  return -ENOTTY;
}

#ifdef CONFIG_SERIAL_IFLOWCONTROL
static bool sf57_rxflowcontrol(struct uart_dev_s *dev,
                               unsigned int nbuffered, bool upper)
{
  if (upper)
    {
      /* Assert active-low nRTS by holding PA41 high while receive data
       * must stop. PA41 is routed to PA42/CTS on the board expansion header. */
      sf57_pad(CONFIG_SF57_USART1_RTS_PIN, 0, 0);
      sf57_gpio_latch(UART_RTS_PAD, true);
      sf57_gpio_drive(UART_RTS_PAD, true);
      return true;
    }

  sf57_pinmux_set_freeio(CONFIG_SF57_USART1_RTS_PIN,
                         UART_RTS_FUNC, 0);
  return false;
}
#endif

static int sf57_receive(struct uart_dev_s *dev, unsigned int *status)
{
  *status = getreg32(SF57_UART_ISR);
  return getreg32(SF57_UART_RDR) & 0xff;
}

static void sf57_irqbit(uint32_t bit, bool enable)
{
  irqstate_t flags = up_irq_save();
  modifyreg32(SF57_UART_CR1, enable ? 0 : bit, enable ? bit : 0);
  up_irq_restore(flags);
}

static void sf57_rxint(struct uart_dev_s *dev, bool enable)
{
  sf57_irqbit(SF57_UART_RXNE, enable);
}

static bool sf57_rxavailable(struct uart_dev_s *dev)
{
  return (getreg32(SF57_UART_ISR) & SF57_UART_RXNE) != 0;
}

static void sf57_send(struct uart_dev_s *dev, int ch)
{
  putreg32((uint8_t)ch, SF57_UART_TDR);
}

static void sf57_txint(struct uart_dev_s *dev, bool enable)
{
  sf57_irqbit(SF57_UART_TXE, enable);
}

static bool sf57_txready(struct uart_dev_s *dev)
{
  return (getreg32(SF57_UART_ISR) & SF57_UART_TXE) != 0;
}

static bool sf57_txempty(struct uart_dev_s *dev)
{
  return (getreg32(SF57_UART_ISR) & SF57_UART_TC) != 0;
}

static const struct uart_ops_s g_uart_ops =
{
  .setup = sf57_setup, .shutdown = sf57_shutdown,
  .attach = sf57_attach, .detach = sf57_detach, .ioctl = sf57_ioctl,
#ifdef CONFIG_SERIAL_IFLOWCONTROL
  .rxflowcontrol = sf57_rxflowcontrol,
#endif
  .receive = sf57_receive, .rxint = sf57_rxint, .rxavailable = sf57_rxavailable,
  .send = sf57_send, .txint = sf57_txint, .txready = sf57_txready,
  .txempty = sf57_txempty
};

static char g_rxbuf[CONFIG_USART1_RXBUFSIZE];
static char g_txbuf[CONFIG_USART1_TXBUFSIZE];
static struct uart_dev_s g_uart =
{
  .recv = { .size = sizeof(g_rxbuf), .buffer = g_rxbuf },
  .xmit = { .size = sizeof(g_txbuf), .buffer = g_txbuf },
  .ops = &g_uart_ops,
  .priv = &g_uart_settings,
  .isconsole = true
};

void arm_serialinit(void)
{
  uart_register("/dev/console", &g_uart);
  uart_register("/dev/ttyS0", &g_uart);
}
