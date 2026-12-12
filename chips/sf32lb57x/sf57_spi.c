/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/mutex.h>
#include <nuttx/clock.h>
#include <nuttx/spi/spi.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#ifdef CONFIG_SF57_UART_DMA
#  include <arch/chip/sf57_bus.h>
#endif
#ifdef CONFIG_SF57_GPDMA
#  include <nuttx/cache.h>
#  include <nuttx/semaphore.h>
#endif
#include <syslog.h>
#include "sf57_iochip.h"

#ifdef CONFIG_SF57_SPI

#define SPI_CTRL_OFF      0x00u
#define SPI_FIFOCTRL_OFF  0x04u
#define SPI_INTEN_OFF     0x08u
#define SPI_STATUS_OFF    0x10u
#define SPI_DATA_OFF      0x14u
#define SPI_FRAMECTRL_OFF 0x1cu

#define SPI_CLOCK_ENABLE  (1u << 27)
#define SPI_CLOCK_BYPASS  (1u << 26)
#define SPI_DIVIDER       (127u << 19)
#define SPI_DI_SEL        (1u << 28)
#define SPI_PHASE         (1u << 11)
#define SPI_POLARITY      (1u << 10)
#define SPI_WORD_SIZE     (31u << 5)
#define SPI_ENABLE        1u
#define SPI_TX_SPACE      (1u << 6)
#define SPI_RX_DATA       (1u << 14)
#define SPI_BUSY          1u

#ifdef CONFIG_SF57_GPDMA
#define SPI_DMA_RX_ENABLE   (1u << 11)
#define SPI_DMA_TX_ENABLE   (1u << 10)
#define SPI_DMA_RX_STALL    (1u << 17)
#define SPI_DMA_RX_IRQ      (1u << 2)
#define SPI_DMA_TX_IRQ      (1u << 3)
#define SPI_DMA_RX_OVERRUN  (1u << 20)
#define SPI_DMA_BUFFER_SIZE 256u
#define SPI_DMA_UNAVAILABLE 1
#endif

struct sf57_spi_priv_s
{
  struct spi_dev_s dev;
  uintptr_t        base;
  uint32_t         rcc_bit;
  uint8_t          clk_func;
  uint8_t          di_func;
  uint8_t          dio_func;
  uint8_t          clk_pin;
  uint8_t          dio_pin;
  uint8_t          di_pin;
  uint8_t          cs_pin;
#ifdef CONFIG_SF57_GPDMA
  bool             use_dma;
  uint8_t          dma_rx_chan;
  uint8_t          dma_tx_chan;
  uint8_t          dma_rx_req;
  uint8_t          dma_tx_req;
  FAR uint8_t     *dma_tx_buf;
  FAR uint8_t     *dma_rx_buf;
#endif
  mutex_t          lock;
  uint32_t         ctrl;
  unsigned int     bits;
  int              error;
  bool             initialized;
#ifdef CONFIG_SF57_BUSCTL
  struct sf57_spi_stats_s stats;
#endif
};

static inline uint32_t spi_getreg(FAR struct sf57_spi_priv_s *priv, uint32_t off)
{
  return getreg32(priv->base + off);
}

static inline void spi_putreg(FAR struct sf57_spi_priv_s *priv, uint32_t off,
                              uint32_t val)
{
  putreg32(val, priv->base + off);
}

/* SSE crosses into the serial clock domain. Keep it low while changing
 * the divider, polarity or word size and allow the new clock to settle
 * before the first FIFO access (slowest supported SCLK is 48 MHz / 127).
 */
static void spi_activate(FAR struct sf57_spi_priv_s *priv)
{
  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl);
  up_udelay(4);
  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl | SPI_ENABLE);
  up_udelay(4);
}

/* The RX FIFO can report empty while the read pointer is still a word
 * ahead after a short transfer followed by an SSE change. Reset only
 * this SPI instance, before a new transaction with CS inactive.
 */
static void spi_reset(FAR struct sf57_spi_priv_s *priv)
{
  irqstate_t flags = up_irq_save();
  modifyreg32(SF57_RCC, 0, priv->rcc_bit);
  up_udelay(2);
  modifyreg32(SF57_RCC, priv->rcc_bit, 0);
  up_irq_restore(flags);
  up_udelay(2);

  spi_putreg(priv, SPI_FRAMECTRL_OFF, 0);
  spi_putreg(priv, SPI_INTEN_OFF, 0);
  spi_putreg(priv, SPI_FIFOCTRL_OFF, 0);
  spi_activate(priv);
}

static int spi_bus_lock(FAR struct spi_dev_s *dev, bool acquire)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  if (acquire)
    {
      int ret = nxmutex_lock(&priv->lock);
      if (ret == OK)
        {
          priv->error = OK;
        }

      return ret;
    }

  int status = priv->error;
  priv->error = OK;
  nxmutex_unlock(&priv->lock);
  return status;
}

static void spi_select(FAR struct spi_dev_s *dev, uint32_t devid, bool selected)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;
  if (SPIDEVID_INDEX(devid) != 0)
    {
      /* Each expansion port exposes CS0 only. Never clock CS0 for CS1. */
      if (selected) priv->error = -ENODEV;
      return;
    }

  if (selected &&
      (getreg32(sf57_bank(priv->cs_pin) + 4) & sf57_bit(priv->cs_pin)))
    {
      spi_reset(priv);
    }

  sf57_gpio_latch(priv->cs_pin, !selected);
}

static void spi_configure(FAR struct sf57_spi_priv_s *priv, uint32_t mask,
                          uint32_t value)
{
  uint32_t next = (priv->ctrl & ~mask) | (value & mask);
  if (next != priv->ctrl)
    {
      spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl);
      up_udelay(4);
      priv->ctrl = next;
      spi_activate(priv);
    }
}

static uint32_t spi_frequency(FAR struct spi_dev_s *dev, uint32_t hz)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  if (!hz)
    {
      priv->error = -EINVAL;
      return 0;
    }

  uint32_t div = 1u + (SF57_XTAL_HZ - 1u) / hz;
  if (div > 127u)
    {
      /* The 7-bit divider cannot satisfy a lower speed ceiling. */
      priv->error = -ERANGE;
      return 0;
    }

  spi_configure(priv, SPI_DIVIDER | SPI_CLOCK_BYPASS,
                div == 1u ? SPI_CLOCK_BYPASS : (div << 19));
  return SF57_XTAL_HZ / div;
}

static void spi_mode(FAR struct spi_dev_s *dev, enum spi_mode_e m)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;
  uint32_t bits = 0;

  if ((unsigned int)m > SPIDEV_MODE3)
    {
      priv->error = -EINVAL;
      return;
    }

  if (m == SPIDEV_MODE1 || m == SPIDEV_MODE3)
    {
      bits |= SPI_PHASE;
    }

  if (m == SPIDEV_MODE2 || m == SPIDEV_MODE3)
    {
      bits |= SPI_POLARITY;
    }

  spi_configure(priv, SPI_PHASE | SPI_POLARITY, bits);
}

static void spi_bits(FAR struct spi_dev_s *dev, int nbits)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  /* DSS stores the bit count minus one. NuttX uses one byte per word
   * through 8 bits and two bytes through 16. DMA remains 8/16 only.
   */

  if (nbits >= 4 && nbits <= 16)
    {
      priv->bits = (unsigned int)nbits;
      spi_configure(priv, SPI_WORD_SIZE, ((uint32_t)(nbits - 1)) << 5);
    }
  else
    {
      priv->error = -EINVAL;
    }
}

static int spi_wait_flag(FAR struct sf57_spi_priv_s *priv, uint32_t mask,
                         bool set)
{
  clock_t start = clock_systime_ticks();
  do
    {
      if (((spi_getreg(priv, SPI_STATUS_OFF) & mask) != 0) == set)
        {
          return OK;
        }
    }
  while (clock_systime_ticks() - start < MSEC2TICK(50));

  return -ETIMEDOUT;
}

/* Disabling SSE does not flush the receive FIFO. In particular, a
 * previous overrun or interrupted transfer may have left words pending.
 * Check only with the shifter idle and DMA requests disabled.
 */

static int spi_drain(FAR struct sf57_spi_priv_s *priv)
{
  int ret = spi_wait_flag(priv, SPI_BUSY, false);
  if (ret < 0) return ret;
  for (int i = 0; i < 32; i++)
    {
      if (!(spi_getreg(priv, SPI_STATUS_OFF) & SPI_RX_DATA)) return OK;
      (void)spi_getreg(priv, SPI_DATA_OFF);
    }

  return (spi_getreg(priv, SPI_STATUS_OFF) & SPI_RX_DATA) ? -EIO : OK;
}

static void spi_recover(FAR struct sf57_spi_priv_s *priv)
{
  spi_activate(priv);
  (void)spi_drain(priv);
}

static uint32_t spi_send_word(FAR struct spi_dev_s *dev, uint32_t value)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  if (priv->error)
    {
      return 0xffffu;
    }

  priv->error = spi_wait_flag(priv, SPI_TX_SPACE, true);
  if (priv->error == OK)
    {
      spi_putreg(priv, SPI_DATA_OFF, value);
      priv->error = spi_wait_flag(priv, SPI_RX_DATA, true);
    }

  if (priv->error == OK)
    {
#ifdef CONFIG_SF57_BUSCTL
      priv->stats.pio_words++;
#endif
      return spi_getreg(priv, SPI_DATA_OFF) & ((1u << priv->bits) - 1u);
    }

  spi_recover(priv);
  return 0xffffu;
}

#ifdef CONFIG_SF57_GPDMA
struct spi_dma_completion_s
{
  sem_t   sem;
  ssize_t result;
};

static void spi_dma_done(FAR struct dma_chan_s *chan, FAR void *arg,
                         ssize_t len)
{
  FAR struct spi_dma_completion_s *completion = arg;
  (void)chan;
  completion->result = len;
  nxsem_post(&completion->sem);
}

static int spi_dma_chunk(FAR struct sf57_spi_priv_s *priv,
                         FAR struct dma_chan_s *rxchan,
                         FAR struct dma_chan_s *txchan,
                         FAR const uint8_t *tx, FAR uint8_t *rx,
                         size_t len)
{
  struct spi_dma_completion_s received;
  struct spi_dma_completion_s sent;
  uintptr_t rxaddr = (uintptr_t)priv->dma_rx_buf;
  uintptr_t txaddr = (uintptr_t)priv->dma_tx_buf;
  uintptr_t datareg = priv->base + SPI_DATA_OFF;
  uint32_t fifo = spi_getreg(priv, SPI_FIFOCTRL_OFF);
  uint32_t inte = spi_getreg(priv, SPI_INTEN_OFF);
  bool rxarmed = false;
  bool txarmed = false;
  int ret;
  int stopret;

  if (tx)
    {
      memcpy(priv->dma_tx_buf, tx, len);
    }
  else
    {
      memset(priv->dma_tx_buf, 0xff, len);
    }

  up_clean_dcache(txaddr, txaddr + SPI_DMA_BUFFER_SIZE);
  up_flush_dcache(rxaddr, rxaddr + SPI_DMA_BUFFER_SIZE);
  nxsem_init(&received.sem, 0, 0);
  nxsem_init(&sent.sem, 0, 0);

  spi_putreg(priv, SPI_STATUS_OFF, SPI_DMA_RX_OVERRUN);
  ret = DMA_START(rxchan, spi_dma_done, &received, rxaddr, datareg, len);
  if (ret == OK)
    {
      rxarmed = true;
      ret = DMA_START(txchan, spi_dma_done, &sent, datareg, txaddr, len);
    }

  if (ret == OK)
    {
      txarmed = true;
      spi_putreg(priv, SPI_INTEN_OFF, inte & ~(SPI_DMA_RX_IRQ | SPI_DMA_TX_IRQ));
      /* Pause SCLK on a full receive FIFO until DMA can drain it. */
      spi_putreg(priv, SPI_FIFOCTRL_OFF,
                 fifo | SPI_DMA_RX_STALL | SPI_DMA_RX_ENABLE);
      spi_putreg(priv, SPI_FIFOCTRL_OFF,
                 fifo | SPI_DMA_RX_STALL | SPI_DMA_RX_ENABLE |
                 SPI_DMA_TX_ENABLE);

      ret = nxsem_tickwait_uninterruptible(&sent.sem, MSEC2TICK(100));
      if (ret == OK && sent.result != (ssize_t)len)
        {
          ret = sent.result < 0 ? (int)sent.result : -EIO;
        }

      if (ret == OK)
        {
          ret = nxsem_tickwait_uninterruptible(&received.sem, MSEC2TICK(100));
          if (ret == OK && received.result != (ssize_t)len)
            {
              ret = received.result < 0 ? (int)received.result : -EIO;
            }
        }
    }

  spi_putreg(priv, SPI_FIFOCTRL_OFF, fifo);
  spi_putreg(priv, SPI_INTEN_OFF, inte);
  stopret = txarmed ? DMA_STOP(txchan) : OK;
  if (ret == OK && stopret < 0)
    {
      ret = stopret;
    }

  stopret = rxarmed ? DMA_STOP(rxchan) : OK;
  if (ret == OK && stopret < 0)
    {
      ret = stopret;
    }

  nxsem_destroy(&received.sem);
  nxsem_destroy(&sent.sem);

  if (ret == OK)
    {
      ret = spi_wait_flag(priv, SPI_BUSY, false);
    }

  if (ret == OK && (spi_getreg(priv, SPI_STATUS_OFF) & SPI_DMA_RX_OVERRUN))
    {
      ret = -EIO;
    }

  if (ret == OK && rx)
    {
      up_invalidate_dcache(rxaddr, rxaddr + SPI_DMA_BUFFER_SIZE);
      memcpy(rx, priv->dma_rx_buf, len);
    }

  return ret;
}

static int spi_dma_exchange(FAR struct sf57_spi_priv_s *priv,
                            FAR const void *tx, FAR void *rx, size_t words)
{
  FAR struct dma_dev_s *dma = sf57_dma_get_device();
  FAR struct dma_chan_s *rxchan;
  FAR struct dma_chan_s *txchan;
  struct dma_config_s rxconfig;
  struct dma_config_s txconfig;
  FAR const uint8_t *input = tx;
  FAR uint8_t *output = rx;
  size_t width = priv->bits / 8u;
  size_t chunk = SPI_DMA_BUFFER_SIZE / width;
  int ret = OK;

  if (dma == NULL || priv->dma_tx_buf == NULL || priv->dma_rx_buf == NULL)
    {
      return -ENODEV;
    }

#ifdef CONFIG_SF57_UART_DMA
  rxchan = sf57_dma_try_get(priv->dma_rx_chan);
#else
  rxchan = DMA_GET_CHAN(dma, priv->dma_rx_chan);
#endif
  if (rxchan == NULL)
    {
      return SPI_DMA_UNAVAILABLE;
    }

#ifdef CONFIG_SF57_UART_DMA
  txchan = sf57_dma_try_get(priv->dma_tx_chan);
#else
  txchan = DMA_GET_CHAN(dma, priv->dma_tx_chan);
#endif
  if (txchan == NULL)
    {
      DMA_PUT_CHAN(dma, rxchan);
      return SPI_DMA_UNAVAILABLE;
    }

  memset(&rxconfig, 0, sizeof(rxconfig));
  rxconfig.direction = DMA_DEV_TO_MEM;
  rxconfig.priority  = 2;
  rxconfig.src_width = width;
  rxconfig.dst_width = width;
  rxconfig.src_drq   = priv->dma_rx_req;
  rxconfig.src_step  = 0;
  rxconfig.dst_step  = width;

  memset(&txconfig, 0, sizeof(txconfig));
  txconfig.direction = DMA_MEM_TO_DEV;
  txconfig.priority  = 1;
  txconfig.src_width = width;
  txconfig.dst_width = width;
  txconfig.dst_drq   = priv->dma_tx_req;
  txconfig.src_step  = width;
  txconfig.dst_step  = 0;

  ret = DMA_CONFIG(rxchan, &rxconfig);
  if (ret == OK)
    {
      ret = DMA_CONFIG(txchan, &txconfig);
    }

  while (ret == OK && words > 0)
    {
      size_t frames = words > chunk ? chunk : words;
      size_t len = frames * width;

      ret = spi_dma_chunk(priv, rxchan, txchan, input, output, len);
#ifdef CONFIG_SF57_BUSCTL
      if (ret == OK)
        {
          priv->stats.dma_words += frames;
          priv->stats.dma_chunks++;
        }
#endif
      if (input)
        {
          input += len;
        }

      if (output)
        {
          output += len;
        }

      words -= frames;
    }

  DMA_PUT_CHAN(dma, txchan);
  DMA_PUT_CHAN(dma, rxchan);
  return ret;
}
#endif

static void spi_exchange(FAR struct spi_dev_s *dev, FAR const void *tx,
                         FAR void *rx, size_t words)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  if (!priv->error && words)
    {
      priv->error = spi_drain(priv);
      if (priv->error)
        {
          spi_recover(priv);
          return;
        }
    }

#ifdef CONFIG_SF57_GPDMA
  if (priv->use_dma && priv->error == OK && words >= 32 &&
      (priv->bits == 8 || priv->bits == 16))
    {
      priv->error = spi_dma_exchange(priv, tx, rx, words);
      if (priv->error == SPI_DMA_UNAVAILABLE)
        {
          /* No channel pair available, and no data has been clocked.
           * Continue in PIO mode without replaying a partial transfer.
           */
          priv->error = OK;
        }
      else
        {
          if (priv->error < 0) spi_recover(priv);
          return;
        }
    }
#endif

  for (size_t i = 0; i < words && !priv->error; i++)
    {
      size_t width = priv->bits > 8 ? 2u : 1u;
      uint32_t val = 0xffffu;
      if (tx)
        {
          memcpy(&val, (const uint8_t *)tx + width * i, width);
        }

      val = spi_send_word(dev, val & ((1u << priv->bits) - 1u));
      if (rx && !priv->error)
        {
          memcpy((uint8_t *)rx + width * i, &val, width);
        }
    }

  if (!priv->error)
    {
      priv->error = spi_wait_flag(priv, SPI_BUSY, false);
      if (priv->error < 0)
        {
          spi_recover(priv);
        }
    }
}

#ifdef CONFIG_SPI_CMDDATA
static int spi_cmddata(FAR struct spi_dev_s *dev, uint32_t devid, bool cmd)
{
  /* Neither expansion SPI port has a board-defined D/C pin. */
  return -ENOSYS;
}
#endif

static const struct spi_ops_s g_spi_ops =
{
  .lock         = spi_bus_lock,
  .select       = spi_select,
  .setfrequency = spi_frequency,
  .setmode      = spi_mode,
  .setbits      = spi_bits,
#ifdef CONFIG_SPI_CMDDATA
  .cmddata      = spi_cmddata,
#endif
  .send         = spi_send_word,
  .exchange     = spi_exchange
};

#ifdef CONFIG_SF57_SPI1
#  if defined(CONFIG_SF57_GPDMA) && defined(CONFIG_SF57_SPI1_DMA)
static uint8_t g_spi1_dma_tx[SPI_DMA_BUFFER_SIZE] aligned_data(32);
static uint8_t g_spi1_dma_rx[SPI_DMA_BUFFER_SIZE] aligned_data(32);
#  endif

static struct sf57_spi_priv_s g_spi1 =
{
  .dev         = { .ops = &g_spi_ops },
  .base        = SF57_SPI1_BASE,
  .rcc_bit     = SF57_RCC_SPI1,
  .clk_func    = SF57_FREEIO_SPI1_CLK,
  .di_func     = SF57_FREEIO_SPI1_DI,
  .dio_func    = SF57_FREEIO_SPI1_DIO,
  .clk_pin     = CONFIG_SF57_SPI1_CLK_PIN,
  .dio_pin     = CONFIG_SF57_SPI1_DIO_PIN,
  .di_pin      = CONFIG_SF57_SPI1_DI_PIN,
  .cs_pin      = CONFIG_SF57_SPI1_CS_PIN,
#ifdef CONFIG_SF57_GPDMA
#  ifdef CONFIG_SF57_SPI1_DMA
  .use_dma     = true,
  .dma_rx_chan = 5,
  .dma_tx_chan = 6,
  .dma_rx_req  = 29,
  .dma_tx_req  = 28,
  .dma_tx_buf  = g_spi1_dma_tx,
  .dma_rx_buf  = g_spi1_dma_rx,
#  endif
#endif
  .lock        = NXMUTEX_INITIALIZER,
  .ctrl        = SPI_CLOCK_ENABLE | (48u << 19) | (7u << 5),
  .bits        = 8,
};
#endif

#ifdef CONFIG_SF57_SPI2
#  if defined(CONFIG_SF57_GPDMA) && defined(CONFIG_SF57_SPI2_DMA)
static uint8_t g_spi2_dma_tx[SPI_DMA_BUFFER_SIZE] aligned_data(32);
static uint8_t g_spi2_dma_rx[SPI_DMA_BUFFER_SIZE] aligned_data(32);
#  endif

static struct sf57_spi_priv_s g_spi2 =
{
  .dev         = { .ops = &g_spi_ops },
  .base        = SF57_SPI2_BASE,
  .rcc_bit     = SF57_RCC_SPI2,
  .clk_func    = SF57_FREEIO_SPI2_CLK,
  .di_func     = SF57_FREEIO_SPI2_DI,
  .dio_func    = SF57_FREEIO_SPI2_DIO,
  .clk_pin     = CONFIG_SF57_SPI2_CLK_PIN,
  .dio_pin     = CONFIG_SF57_SPI2_DIO_PIN,
  .di_pin      = CONFIG_SF57_SPI2_DI_PIN,
  .cs_pin      = CONFIG_SF57_SPI2_CS_PIN,
#ifdef CONFIG_SF57_GPDMA
#  ifdef CONFIG_SF57_SPI2_DMA
  .use_dma     = true,
  .dma_rx_chan = 4,
  .dma_tx_chan = 7,
  .dma_rx_req  = 31,
  .dma_tx_req  = 30,
  .dma_tx_buf  = g_spi2_dma_tx,
  .dma_rx_buf  = g_spi2_dma_rx,
#  endif
#endif
  .lock        = NXMUTEX_INITIALIZER,
  .ctrl        = SPI_CLOCK_ENABLE | (48u << 19) | (7u << 5),
  .bits        = 8,
};
#endif

static FAR struct sf57_spi_priv_s *sf57_spi_lookup(int bus)
{
  switch (bus)
    {
#ifdef CONFIG_SF57_SPI1
      case 1: return &g_spi1;
#endif
#ifdef CONFIG_SF57_SPI2
      case 2: return &g_spi2;
#endif
      default: return NULL;
    }
}

FAR struct spi_dev_s *sf57_spi_initialize(int bus)
{
  FAR struct sf57_spi_priv_s *priv = sf57_spi_lookup(bus);

  if (priv == NULL)
    {
      return NULL;
    }

  if (priv->initialized)
    {
      return &priv->dev;
    }

  putreg32(priv->rcc_bit | SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);

  sf57_gpio_latch(priv->cs_pin, true);
  sf57_pad(priv->cs_pin, 0, SF57_PULLUP);
  sf57_gpio_drive(priv->cs_pin, true);

  if (sf57_pinmux_set_freeio(priv->dio_pin, priv->dio_func, 0) < 0 ||
      sf57_pinmux_set_freeio(priv->di_pin, priv->di_func, SF57_PULLDOWN) < 0 ||
      sf57_pinmux_set_freeio(priv->clk_pin, priv->clk_func, 0) < 0)
    {
      return NULL;
    }

  spi_reset(priv);
  priv->initialized = true;
  return &priv->dev;
}

static int spi_echo(int bus, unsigned hz, enum spi_mode_e m, int width,
                    FAR const void *tx, FAR void *rx, size_t n, bool wire)
{
  FAR struct sf57_spi_priv_s *priv = sf57_spi_lookup(bus);
  int ret;

  if (priv == NULL || !priv->initialized)
    {
      return -ENODEV;
    }

  if (!hz || !tx || !rx || !n || width < 4 || width > 16 ||
      (unsigned int)m > SPIDEV_MODE3)
    {
      return -EINVAL;
    }

  ret = spi_bus_lock(&priv->dev, true);
  if (ret < 0)
    {
      return ret;
    }

  uint32_t saved = priv->ctrl;
  unsigned int saved_bits = priv->bits;

  /* Neither test selects a peripheral or reroutes a pad. A concurrent
   * pin owner or an asserted CS means the bus is unsafe to exercise.
   */

  if ((getreg32(SF57_PIN_PA(priv->dio_pin)) & 0xff) != priv->dio_func ||
      (getreg32(SF57_PIN_PA(priv->di_pin)) & 0xff) != priv->di_func ||
      (getreg32(SF57_PIN_PA(priv->clk_pin)) & 0xff) != priv->clk_func ||
      (getreg32(SF57_PIN_PA(priv->cs_pin)) & 0xff) != 0 ||
      !(getreg32(sf57_bank(priv->cs_pin) + 4) & sf57_bit(priv->cs_pin)))
    {
      spi_bus_lock(&priv->dev, false);
      return -EBUSY;
    }

  spi_frequency(&priv->dev, hz);
  spi_mode(&priv->dev, m);
  spi_bits(&priv->dev, width);
  /* For the local echo test sample the driven DIO line. LBM alone reads
   * back as zero on the 57. Restore the normal separate DI on exit.
   */
  spi_configure(priv, SPI_DI_SEL, wire ? 0 : SPI_DI_SEL);
  spi_reset(priv);
#ifdef CONFIG_SF57_BUSCTL
  uint32_t before = spi_getreg(priv, SPI_STATUS_OFF);
#endif
  spi_exchange(&priv->dev, tx, rx, n);
#ifdef CONFIG_SF57_BUSCTL
  if (priv->error || ((width == 8 || width == 16) &&
                      memcmp(tx, rx, n * (width / 8)) != 0))
    {
      syslog(LOG_ERR, "SPI%d ctrl=%08lx fifo=%08lx sr=%08lx->%08lx err=%d\n",
             bus, (unsigned long)spi_getreg(priv, SPI_CTRL_OFF),
             (unsigned long)spi_getreg(priv, SPI_FIFOCTRL_OFF),
             (unsigned long)before, (unsigned long)spi_getreg(priv, SPI_STATUS_OFF),
             priv->error);
    }
#endif
  spi_configure(priv, UINT32_MAX, saved);
  priv->bits = saved_bits;
  return spi_bus_lock(&priv->dev, false);
}

int sf57_spi_loopback(int bus, unsigned hz, enum spi_mode_e m, int width,
                      FAR const void *tx, FAR void *rx, size_t n)
{
  return spi_echo(bus, hz, m, width, tx, rx, n, false);
}

#ifdef CONFIG_SF57_BUSCTL
int sf57_spi_stats(int bus, struct sf57_spi_stats_s *out)
{
  struct sf57_spi_priv_s *priv = sf57_spi_lookup(bus);
  if (!priv || !priv->initialized) return -ENODEV;
  if (!out) return -EINVAL;
  int ret = nxmutex_lock(&priv->lock);
  if (ret < 0) return ret;
  *out = priv->stats;
#ifdef CONFIG_SF57_GPDMA
  out->dma_enabled = priv->use_dma;
#endif
  nxmutex_unlock(&priv->lock);
  return OK;
}

int sf57_spi_wire(int bus, unsigned hz, enum spi_mode_e m, int width,
                  const void *tx, void *rx, size_t n)
{
  return spi_echo(bus, hz, m, width, tx, rx, n, true);
}
#endif

#ifdef CONFIG_SF57_SPI2
FAR struct spi_dev_s *sf57_spi2_initialize(void)
{
  return sf57_spi_initialize(2);
}

int sf57_spi2_loopback(unsigned hz, enum spi_mode_e m, int width,
                       FAR const void *tx, FAR void *rx, size_t n)
{
  return sf57_spi_loopback(2, hz, m, width, tx, rx, n);
}
#endif

#endif /* CONFIG_SF57_SPI */
