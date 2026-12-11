/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/mutex.h>
#include <nuttx/clock.h>
#include <nuttx/spi/spi.h>
#include <errno.h>
#include <stdbool.h>
#ifdef CONFIG_SF57_GPDMA
#  include <string.h>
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
#define SPI_LOOPBACK      (1u << 12)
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
  (void)devid;
  sf57_gpio_latch(priv->cs_pin, !selected);
}

static void spi_configure(FAR struct sf57_spi_priv_s *priv, uint32_t mask,
                          uint32_t value)
{
  uint32_t next = (priv->ctrl & ~mask) | (value & mask);
  if (next != priv->ctrl)
    {
      spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl);
      priv->ctrl = next;
      spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl | SPI_ENABLE);
    }
}

static uint32_t spi_frequency(FAR struct spi_dev_s *dev, uint32_t hz)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;

  if (!hz)
    {
      return 0;
    }

  uint32_t div = 1u + (SF57_XTAL_HZ - 1u) / hz;
  if (div > 127u)
    {
      div = 127u;
    }

  spi_configure(priv, SPI_DIVIDER | SPI_CLOCK_BYPASS,
                div == 1u ? SPI_CLOCK_BYPASS : (div << 19));
  return SF57_XTAL_HZ / div;
}

static void spi_mode(FAR struct spi_dev_s *dev, enum spi_mode_e m)
{
  FAR struct sf57_spi_priv_s *priv = (FAR struct sf57_spi_priv_s *)dev;
  uint32_t bits = 0;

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

  if (nbits == 8 || nbits == 16)
    {
      priv->bits = (unsigned int)nbits;
      spi_configure(priv, SPI_WORD_SIZE, ((uint32_t)(nbits - 1)) << 5);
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

static void spi_recover(FAR struct sf57_spi_priv_s *priv)
{
  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl);
  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl | SPI_ENABLE);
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
      ret = DMA_START(txchan, spi_dma_done, &sent, datareg, txaddr, len);
    }

  if (ret == OK)
    {
      spi_putreg(priv, SPI_INTEN_OFF, inte & ~(SPI_DMA_RX_IRQ | SPI_DMA_TX_IRQ));
      spi_putreg(priv, SPI_FIFOCTRL_OFF,
                 (fifo & ~SPI_DMA_RX_STALL) | SPI_DMA_RX_ENABLE |
                 SPI_DMA_TX_ENABLE);

      ret = nxsem_tickwait_uninterruptible(&sent.sem, MSEC2TICK(100));
      if (ret == OK && sent.result < 0)
        {
          ret = (int)sent.result;
        }

      if (ret == OK)
        {
          ret = nxsem_tickwait_uninterruptible(&received.sem, MSEC2TICK(100));
          if (ret == OK && received.result < 0)
            {
              ret = (int)received.result;
            }
        }
    }

  spi_putreg(priv, SPI_FIFOCTRL_OFF, fifo);
  spi_putreg(priv, SPI_INTEN_OFF, inte);
  stopret = DMA_STOP(txchan);
  if (ret == OK && stopret < 0)
    {
      ret = stopret;
    }

  stopret = DMA_STOP(rxchan);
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

  rxchan = DMA_GET_CHAN(dma, priv->dma_rx_chan);
  if (rxchan == NULL)
    {
      return -EBUSY;
    }

  txchan = DMA_GET_CHAN(dma, priv->dma_tx_chan);
  if (txchan == NULL)
    {
      DMA_PUT_CHAN(dma, rxchan);
      return -EBUSY;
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

#ifdef CONFIG_SF57_GPDMA
  if (priv->use_dma && priv->error == OK && words >= 32 &&
      (priv->bits == 8 || priv->bits == 16))
    {
      priv->error = spi_dma_exchange(priv, tx, rx, words);
      if (priv->error < 0)
        {
          spi_recover(priv);
        }

      return;
    }
#endif

  for (size_t i = 0; i < words && !priv->error; i++)
    {
      uint32_t val = 0xffffu;
      if (tx)
        {
          val = priv->bits > 8 ? ((FAR const uint16_t *)tx)[i] :
                                 ((FAR const uint8_t *)tx)[i];
        }

      val = spi_send_word(dev, val);
      if (rx && priv->bits > 8)
        {
          ((FAR uint16_t *)rx)[i] = (uint16_t)val;
        }
      else if (rx)
        {
          ((FAR uint8_t *)rx)[i] = (uint8_t)val;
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

static const struct spi_ops_s g_spi_ops =
{
  .lock         = spi_bus_lock,
  .select       = spi_select,
  .setfrequency = spi_frequency,
  .setmode      = spi_mode,
  .setbits      = spi_bits,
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

  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl);
  spi_putreg(priv, SPI_FRAMECTRL_OFF, 0);
  spi_putreg(priv, SPI_INTEN_OFF, 0);
  spi_putreg(priv, SPI_FIFOCTRL_OFF, 0);
  spi_putreg(priv, SPI_CTRL_OFF, priv->ctrl | SPI_ENABLE);
  priv->initialized = true;
  return &priv->dev;
}

int sf57_spi_loopback(int bus, unsigned hz, enum spi_mode_e m, int width,
                      FAR const void *tx, FAR void *rx, size_t n)
{
  FAR struct sf57_spi_priv_s *priv = sf57_spi_lookup(bus);
  int ret;

  if (priv == NULL)
    {
      return -ENODEV;
    }

  ret = spi_bus_lock(&priv->dev, true);
  if (ret < 0)
    {
      return ret;
    }

  uint32_t saved = priv->ctrl;
  unsigned int saved_bits = priv->bits;
  spi_frequency(&priv->dev, hz);
  spi_mode(&priv->dev, m);
  spi_bits(&priv->dev, width);
  spi_configure(priv, 0, SPI_LOOPBACK);
  spi_exchange(&priv->dev, tx, rx, n);
  spi_configure(priv, UINT32_MAX, saved);
  priv->bits = saved_bits;
  return spi_bus_lock(&priv->dev, false);
}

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
