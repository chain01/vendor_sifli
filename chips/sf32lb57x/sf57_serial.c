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
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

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

struct sf57_uart_priv_s
{
  uintptr_t base;
  uintptr_t rcc_esr;
  uint32_t  rcc_bit;
  int       irq;
  bool      fixed_pads;
  uint8_t   tx_pin;
  uint8_t   rx_pin;
  uint8_t   rts_pin;
  uint8_t   cts_pin;
  uint8_t   tx_func;
  uint8_t   rx_func;
  uint8_t   rts_func;
  uint8_t   cts_func;
  bool      has_iflow;
  bool      has_oflow;
  speed_t   speed;
  tcflag_t  cflag;
};

static inline uint32_t uart_getreg(FAR struct sf57_uart_priv_s *priv,
                                   uint32_t off)
{
  return getreg32(priv->base + off);
}

static inline void uart_putreg(FAR struct sf57_uart_priv_s *priv,
                               uint32_t off, uint32_t val)
{
  putreg32(val, priv->base + off);
}

static void sf57_uart_hw_init(FAR struct sf57_uart_priv_s *priv)
{
  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(priv->rcc_bit, priv->rcc_esr);

  if (priv->fixed_pads)
    {
      modifyreg32(SF57_PIN_PA(18), 0xfffu,
                  SF57_PIN_UART | SF57_PIN_PULLUP | SF57_PIN_INPUT);
      modifyreg32(SF57_PIN_PA(19), 0xfffu,
                  SF57_PIN_UART | SF57_PIN_PULLUP | SF57_PIN_INPUT);
    }
  else
    {
      sf57_pinmux_set_freeio(priv->tx_pin, priv->tx_func, SF57_PIN_PULLUP);
      sf57_pinmux_set_freeio(priv->rx_pin, priv->rx_func, SF57_PIN_PULLUP);
    }

  if (priv->has_iflow || priv->has_oflow)
    {
      sf57_pinmux_set_freeio(priv->rts_pin, priv->rts_func, 0);
      sf57_pinmux_set_freeio(priv->cts_pin, priv->cts_func, SF57_PULLUP);
    }

  uart_putreg(priv, SF57_UART_CR1_OFF, 0);
  uart_putreg(priv, SF57_UART_CR2_OFF, 0);
  uart_putreg(priv, SF57_UART_CR3_OFF, 0);
  uart_putreg(priv, SF57_UART_CR1_OFF, SF57_UART_ENABLE);
  modifyreg32(priv->base + SF57_UART_MISC_OFF, 15u, 6u);
  uart_putreg(priv, SF57_UART_BRR_OFF,
              (SF57_XTAL_HZ + priv->speed / 2u) / priv->speed);
  uart_putreg(priv, SF57_UART_ICR_OFF, SF57_UART_ERRORS);
}

static int sf57_setup(FAR struct uart_dev_s *dev)
{
  sf57_uart_hw_init((FAR struct sf57_uart_priv_s *)dev->priv);
  return OK;
}

static void sf57_shutdown(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  modifyreg32(priv->base + SF57_UART_CR1_OFF,
              SF57_UART_RXNE | SF57_UART_TXE, 0);
}

static int sf57_interrupt(int irq, FAR void *context, FAR void *arg)
{
  FAR struct uart_dev_s *dev = arg;
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  uint32_t status = uart_getreg(priv, SF57_UART_ISR_OFF);
  uint32_t enabled = uart_getreg(priv, SF57_UART_CR1_OFF);

  (void)irq;
  (void)context;

  if ((status & enabled & SF57_UART_RXNE) != 0)
    {
      uart_recvchars(dev);
    }

  if ((status & enabled & SF57_UART_TXE) != 0)
    {
      uart_xmitchars(dev);
    }

  if (status & SF57_UART_ERRORS)
    {
      uart_putreg(priv, SF57_UART_ICR_OFF, status & SF57_UART_ERRORS);
    }

  return OK;
}

static int sf57_attach(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  int ret = irq_attach(priv->irq, sf57_interrupt, dev);
  if (ret >= 0)
    {
      up_enable_irq(priv->irq);
    }

  return ret;
}

static void sf57_detach(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  up_disable_irq(priv->irq);
  irq_detach(priv->irq);
}

#ifdef CONFIG_SERIAL_TERMIOS
static int sf57_configure(FAR struct uart_dev_s *dev,
                          FAR struct sf57_uart_priv_s *priv,
                          FAR const struct termios *requested)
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

  if (bits == CS7)
    {
      if (!parity)
        {
          return -ENOTSUP;
        }

      word_length = UART_M1;
    }
  else if (bits == CS8)
    {
      word_length = parity ? (UART_M0 | UART_M1) : UART_M1;
    }
  else
    {
      return -ENOTSUP;
    }

  if (baud < 3000 || baud > 3000000)
    {
      return -EINVAL;
    }

  baud_div = (SF57_XTAL_HZ + baud / 2u) / baud;
  if (baud_div < 16u || baud_div > 0xfffu)
    {
      return -EINVAL;
    }

  if (flags & CRTS_IFLOW)
    {
      if (!priv->has_iflow)
        {
          return -ENOTSUP;
        }

      iflow = true;
    }

  if (flags & CCTS_OFLOW)
    {
      if (!priv->has_oflow)
        {
          return -ENOTSUP;
        }

      oflow = true;
    }

  cr1 = uart_getreg(priv, SF57_UART_CR1_OFF);
  cr2 = uart_getreg(priv, SF57_UART_CR2_OFF);
  cr3 = uart_getreg(priv, SF57_UART_CR3_OFF);

  cr1 &= ~(UART_M0 | UART_M1 | UART_PARITY | UART_PARITY_ODD | UART_PEIE);
  cr1 |= word_length | (parity ? UART_PARITY | UART_PEIE : 0) |
         ((parity && (flags & PARODD)) ? UART_PARITY_ODD : 0);
  cr2 = (cr2 & ~UART_STOP) | ((flags & CSTOPB) ? (2u << 12) : 0);
  cr3 &= ~(UART_RTSE | UART_CTSE | UART_ERROR_IRQ);
  if (iflow) cr3 |= UART_RTSE;
  if (oflow) cr3 |= UART_CTSE;
  if (parity) cr3 |= UART_ERROR_IRQ;

  start = clock_systime_ticks();
  for (;;)
    {
      irqstate_t lockflags = uart_spinlock(dev, false);
      bool pending = dev->xmit.head != dev->xmit.tail;
      uart_spinunlock(dev, false, lockflags);
      if (!pending)
        {
          break;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(250))
        {
          return -ETIMEDOUT;
        }

      nxsig_usleep(1000);
    }

  while ((uart_getreg(priv, SF57_UART_ISR_OFF) & SF57_UART_TC) == 0)
    {
      if (clock_systime_ticks() - start >= MSEC2TICK(250))
        {
          return -ETIMEDOUT;
        }
    }

  irqflags = up_irq_save();
  uart_putreg(priv, SF57_UART_CR1_OFF, cr1 & ~SF57_UART_ENABLE);
  uart_putreg(priv, SF57_UART_CR2_OFF, cr2);
  uart_putreg(priv, SF57_UART_CR3_OFF, cr3);
  uart_putreg(priv, SF57_UART_BRR_OFF, baud_div);
  uart_putreg(priv, SF57_UART_CR1_OFF, cr1);
  up_irq_restore(irqflags);

  priv->speed = baud;
  priv->cflag = flags;
  return OK;
}
#endif

static int sf57_ioctl(FAR struct file *filep, int cmd, unsigned long arg)
{
#ifdef CONFIG_SERIAL_TERMIOS
  FAR struct termios *settings = (FAR struct termios *)(uintptr_t)arg;
  FAR struct uart_dev_s *dev = filep->f_inode->i_private;
  FAR struct sf57_uart_priv_s *priv = dev->priv;

  if (cmd == TCGETS)
    {
      if (!settings)
        {
          return -EINVAL;
        }

      memset(settings, 0, sizeof(*settings));
      settings->c_speed = priv->speed;
      settings->c_cflag = priv->cflag;
      if (priv->has_iflow && (uart_getreg(priv, SF57_UART_CR3_OFF) & UART_RTSE))
        {
          settings->c_cflag |= CRTS_IFLOW;
        }

      if (priv->has_oflow && (uart_getreg(priv, SF57_UART_CR3_OFF) & UART_CTSE))
        {
          settings->c_cflag |= CCTS_OFLOW;
        }

      return OK;
    }
  else if (cmd == TCSETS)
    {
      if (!settings)
        {
          return -EINVAL;
        }

      return sf57_configure(dev, priv, settings);
    }
#else
  (void)filep;
  (void)cmd;
  (void)arg;
#endif
  return -ENOTTY;
}

#ifdef CONFIG_SERIAL_IFLOWCONTROL
static bool sf57_rxflowcontrol(FAR struct uart_dev_s *dev,
                               unsigned int nbuffered, bool upper)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  (void)nbuffered;

  if (!priv->has_iflow)
    {
      return false;
    }

  if (upper)
    {
      sf57_pad(priv->rts_pin, 0, 0);
      sf57_gpio_latch(priv->rts_pin, true);
      sf57_gpio_drive(priv->rts_pin, true);
      return true;
    }

  sf57_pinmux_set_freeio(priv->rts_pin, priv->rts_func, 0);
  return false;
}
#endif

static int sf57_receive(FAR struct uart_dev_s *dev, FAR unsigned int *status)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  *status = uart_getreg(priv, SF57_UART_ISR_OFF);
  return (int)(uart_getreg(priv, SF57_UART_RDR_OFF) & 0xffu);
}

static void sf57_irqbit(FAR struct uart_dev_s *dev, uint32_t bit, bool enable)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  irqstate_t flags = up_irq_save();
  modifyreg32(priv->base + SF57_UART_CR1_OFF, enable ? 0 : bit,
              enable ? bit : 0);
  up_irq_restore(flags);
}

static void sf57_rxint(FAR struct uart_dev_s *dev, bool enable)
{
  sf57_irqbit(dev, SF57_UART_RXNE, enable);
}

static bool sf57_rxavailable(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  return (uart_getreg(priv, SF57_UART_ISR_OFF) & SF57_UART_RXNE) != 0;
}

static void sf57_send(FAR struct uart_dev_s *dev, int ch)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  uart_putreg(priv, SF57_UART_TDR_OFF, (uint8_t)ch);
}

static void sf57_txint(FAR struct uart_dev_s *dev, bool enable)
{
  sf57_irqbit(dev, SF57_UART_TXE, enable);
}

static bool sf57_txready(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  return (uart_getreg(priv, SF57_UART_ISR_OFF) & SF57_UART_TXE) != 0;
}

static bool sf57_txempty(FAR struct uart_dev_s *dev)
{
  FAR struct sf57_uart_priv_s *priv = dev->priv;
  return (uart_getreg(priv, SF57_UART_ISR_OFF) & SF57_UART_TC) != 0;
}

static const struct uart_ops_s g_uart_ops =
{
  .setup       = sf57_setup,
  .shutdown    = sf57_shutdown,
  .attach      = sf57_attach,
  .detach      = sf57_detach,
  .ioctl       = sf57_ioctl,
#ifdef CONFIG_SERIAL_IFLOWCONTROL
  .rxflowcontrol = sf57_rxflowcontrol,
#endif
  .receive     = sf57_receive,
  .rxint       = sf57_rxint,
  .rxavailable = sf57_rxavailable,
  .send        = sf57_send,
  .txint       = sf57_txint,
  .txready     = sf57_txready,
  .txempty     = sf57_txempty
};

#ifdef CONFIG_SF57_USART1
static struct sf57_uart_priv_s g_usart1_priv =
{
  .base       = SF57_USART1,
  .rcc_esr    = SF57_RCC_ESR1,
  .rcc_bit    = SF57_RCC_USART1,
  .irq        = SF57_USART1_IRQ,
#ifdef CONFIG_SF57_USART1_USE_FREEIO
  .fixed_pads = false,
  .tx_pin     = CONFIG_SF57_USART1_TX_PIN,
  .rx_pin     = CONFIG_SF57_USART1_RX_PIN,
#else
  .fixed_pads = true,
  .tx_pin     = 19,
  .rx_pin     = 18,
#endif
#if defined(CONFIG_USART1_IFLOWCONTROL) || defined(CONFIG_USART1_OFLOWCONTROL)
  .rts_pin    = CONFIG_SF57_USART1_RTS_PIN,
  .cts_pin    = CONFIG_SF57_USART1_CTS_PIN,
#endif
  .tx_func    = SF57_FREEIO_USART1_TXD,
  .rx_func    = SF57_FREEIO_USART1_RXD,
  .rts_func   = SF57_FREEIO_USART1_RTS,
  .cts_func   = SF57_FREEIO_USART1_CTS,
#ifdef CONFIG_USART1_IFLOWCONTROL
  .has_iflow  = true,
#endif
#ifdef CONFIG_USART1_OFLOWCONTROL
  .has_oflow  = true,
#endif
  .speed      = CONFIG_USART1_BAUD,
  .cflag      = CS8 | CREAD | CLOCAL
};

static char g_usart1_rxbuf[CONFIG_USART1_RXBUFSIZE];
static char g_usart1_txbuf[CONFIG_USART1_TXBUFSIZE];
static struct uart_dev_s g_usart1_dev =
{
  .recv      = { .size = sizeof(g_usart1_rxbuf), .buffer = g_usart1_rxbuf },
  .xmit      = { .size = sizeof(g_usart1_txbuf), .buffer = g_usart1_txbuf },
  .ops       = &g_uart_ops,
  .priv      = &g_usart1_priv,
#ifdef CONFIG_USART1_SERIAL_CONSOLE
  .isconsole = true,
#endif
};
#endif

#ifdef CONFIG_SF57_USART2
static struct sf57_uart_priv_s g_usart2_priv =
{
  .base       = SF57_USART2,
  .rcc_esr    = SF57_RCC_ESR1,
  .rcc_bit    = SF57_RCC_USART2,
  .irq        = SF57_USART2_IRQ,
  .fixed_pads = false,
  .tx_pin     = CONFIG_SF57_USART2_TX_PIN,
  .rx_pin     = CONFIG_SF57_USART2_RX_PIN,
#if defined(CONFIG_USART2_IFLOWCONTROL) || defined(CONFIG_USART2_OFLOWCONTROL)
  .rts_pin    = CONFIG_SF57_USART2_RTS_PIN,
  .cts_pin    = CONFIG_SF57_USART2_CTS_PIN,
#endif
  .tx_func    = SF57_FREEIO_USART2_TXD,
  .rx_func    = SF57_FREEIO_USART2_RXD,
  .rts_func   = SF57_FREEIO_USART2_RTS,
  .cts_func   = SF57_FREEIO_USART2_CTS,
#ifdef CONFIG_USART2_IFLOWCONTROL
  .has_iflow  = true,
#endif
#ifdef CONFIG_USART2_OFLOWCONTROL
  .has_oflow  = true,
#endif
  .speed      = CONFIG_USART2_BAUD,
  .cflag      = CS8 | CREAD | CLOCAL
};

static char g_usart2_rxbuf[CONFIG_USART2_RXBUFSIZE];
static char g_usart2_txbuf[CONFIG_USART2_TXBUFSIZE];
static struct uart_dev_s g_usart2_dev =
{
  .recv      = { .size = sizeof(g_usart2_rxbuf), .buffer = g_usart2_rxbuf },
  .xmit      = { .size = sizeof(g_usart2_txbuf), .buffer = g_usart2_txbuf },
  .ops       = &g_uart_ops,
  .priv      = &g_usart2_priv,
#ifdef CONFIG_USART2_SERIAL_CONSOLE
  .isconsole = true,
#endif
};
#endif

#ifdef CONFIG_SF57_USART3
static struct sf57_uart_priv_s g_usart3_priv =
{
  .base       = SF57_USART3,
  .rcc_esr    = SF57_RCC_ESR2,
  .rcc_bit    = SF57_RCC_USART3,
  .irq        = SF57_USART3_IRQ,
  .fixed_pads = false,
  .tx_pin     = CONFIG_SF57_USART3_TX_PIN,
  .rx_pin     = CONFIG_SF57_USART3_RX_PIN,
#if defined(CONFIG_USART3_IFLOWCONTROL) || defined(CONFIG_USART3_OFLOWCONTROL)
  .rts_pin    = CONFIG_SF57_USART3_RTS_PIN,
  .cts_pin    = CONFIG_SF57_USART3_CTS_PIN,
#endif
  .tx_func    = SF57_FREEIO_USART3_TXD,
  .rx_func    = SF57_FREEIO_USART3_RXD,
  .rts_func   = SF57_FREEIO_USART3_RTS,
  .cts_func   = SF57_FREEIO_USART3_CTS,
#ifdef CONFIG_USART3_IFLOWCONTROL
  .has_iflow  = true,
#endif
#ifdef CONFIG_USART3_OFLOWCONTROL
  .has_oflow  = true,
#endif
  .speed      = CONFIG_USART3_BAUD,
  .cflag      = CS8 | CREAD | CLOCAL
};

static char g_usart3_rxbuf[CONFIG_USART3_RXBUFSIZE];
static char g_usart3_txbuf[CONFIG_USART3_TXBUFSIZE];
static struct uart_dev_s g_usart3_dev =
{
  .recv      = { .size = sizeof(g_usart3_rxbuf), .buffer = g_usart3_rxbuf },
  .xmit      = { .size = sizeof(g_usart3_txbuf), .buffer = g_usart3_txbuf },
  .ops       = &g_uart_ops,
  .priv      = &g_usart3_priv,
#ifdef CONFIG_USART3_SERIAL_CONSOLE
  .isconsole = true,
#endif
};
#endif

#if defined(CONFIG_USART1_SERIAL_CONSOLE) && defined(CONFIG_SF57_USART1)
#  define CONSOLE_DEV g_usart1_dev
#elif defined(CONFIG_USART2_SERIAL_CONSOLE) && defined(CONFIG_SF57_USART2)
#  define CONSOLE_DEV g_usart2_dev
#elif defined(CONFIG_USART3_SERIAL_CONSOLE) && defined(CONFIG_SF57_USART3)
#  define CONSOLE_DEV g_usart3_dev
#elif defined(CONFIG_SF57_USART1)
#  define CONSOLE_DEV g_usart1_dev
#elif defined(CONFIG_SF57_USART2)
#  define CONSOLE_DEV g_usart2_dev
#elif defined(CONFIG_SF57_USART3)
#  define CONSOLE_DEV g_usart3_dev
#endif

void sf57_uart_setup(void)
{
#ifdef CONSOLE_DEV
  sf57_uart_hw_init((FAR struct sf57_uart_priv_s *)CONSOLE_DEV.priv);
#endif
}

void arm_lowputc(char ch)
{
#ifdef CONSOLE_DEV
  FAR struct sf57_uart_priv_s *priv = CONSOLE_DEV.priv;
  while ((uart_getreg(priv, SF57_UART_ISR_OFF) & SF57_UART_TXE) == 0) {}
  uart_putreg(priv, SF57_UART_TDR_OFF, (uint8_t)ch);
#else
  (void)ch;
#endif
}

void up_putc(int ch)
{
  arm_lowputc((char)ch);
}

void arm_serialinit(void)
{
  int minor = 0;
  char path[16];

#ifdef CONSOLE_DEV
  uart_register("/dev/console", &CONSOLE_DEV);
  snprintf(path, sizeof(path), "/dev/ttyS%d", minor++);
  uart_register(path, &CONSOLE_DEV);
#endif

#ifdef CONFIG_SF57_USART1
  if (&g_usart1_dev != &CONSOLE_DEV)
    {
      snprintf(path, sizeof(path), "/dev/ttyS%d", minor++);
      uart_register(path, &g_usart1_dev);
    }
#endif

#ifdef CONFIG_SF57_USART2
  if (&g_usart2_dev != &CONSOLE_DEV)
    {
      snprintf(path, sizeof(path), "/dev/ttyS%d", minor++);
      uart_register(path, &g_usart2_dev);
    }
#endif

#ifdef CONFIG_SF57_USART3
  if (&g_usart3_dev != &CONSOLE_DEV)
    {
      snprintf(path, sizeof(path), "/dev/ttyS%d", minor++);
      uart_register(path, &g_usart3_dev);
    }
#endif
}
