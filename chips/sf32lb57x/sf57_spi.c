/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/mutex.h>
#include <nuttx/clock.h>
#include <nuttx/spi/spi.h>
#include <errno.h>
#ifdef CONFIG_SF57_GPDMA
#  include <string.h>
#  include <nuttx/cache.h>
#  include <nuttx/semaphore.h>
#endif
#include <syslog.h>
#include "sf57_iochip.h"

#define SPI2          0x50096000u
#define CTRL          SPI2
#define FIFOCTRL      (SPI2 + 4)
#define INTEN         (SPI2 + 8)
#define STATUS        (SPI2 + 0x10)
#define DATA          (SPI2 + 0x14)
#define FRAMECTRL     (SPI2 + 0x1c)
#define CLOCK_ENABLE  (1u << 27)
#define CLOCK_BYPASS  (1u << 26)
#define DIVIDER       (127u << 19)
#define LOOPBACK      (1u << 12)
#define PHASE         (1u << 11)
#define POLARITY      (1u << 10)
#define WORD_SIZE     (31u << 5)
#define ENABLE        1u
#define TX_SPACE      (1u << 6)
#define RX_DATA       (1u << 14)
#define BUSY          1u
#define CLOCK_GATE    (1u << 21)
#ifndef CONFIG_SF57_SPI2_CLK_PIN
#  define CONFIG_SF57_SPI2_CLK_PIN 39
#endif
#ifndef CONFIG_SF57_SPI2_DIO_PIN
#  define CONFIG_SF57_SPI2_DIO_PIN 37
#endif
#ifndef CONFIG_SF57_SPI2_DI_PIN
#  define CONFIG_SF57_SPI2_DI_PIN 38
#endif
#ifndef CONFIG_SF57_SPI2_CS_PIN
#  define CONFIG_SF57_SPI2_CS_PIN 40
#endif
#define BOARD_CS CONFIG_SF57_SPI2_CS_PIN

static mutex_t g_lock = NXMUTEX_INITIALIZER;
static uint32_t g_ctrl = CLOCK_ENABLE | (48u << 19) | (7u << 5);
static unsigned g_bits = 8;
static int g_error;

static int bus_lock(struct spi_dev_s *dev, bool acquire)
{
  if (acquire)
    {
      int ret = nxmutex_lock(&g_lock);
      if (ret == 0) g_error = 0;
      return ret;
    }
  int ret = g_error;
  nxmutex_unlock(&g_lock);
  return ret;
}

static void select_device(struct spi_dev_s *dev, uint32_t id, bool selected)
{
  if ((id & 0xffffu) == 0) sf57_gpio_latch(BOARD_CS, !selected);
  else if (selected) g_error = -ENODEV;
}

static void configure(uint32_t clear, uint32_t set)
{
  uint32_t next = (g_ctrl & ~clear) | set;
  if (next != g_ctrl)
    {
      putreg32(g_ctrl, CTRL);
      g_ctrl = next;
      putreg32(g_ctrl | ENABLE, CTRL);
    }
}

static uint32_t frequency(struct spi_dev_s *dev, uint32_t hz)
{
  if (!hz) return 0;
  uint32_t div = 1u + (SF57_XTAL_HZ - 1u) / hz;
  if (div > 127) div = 127;
  configure(DIVIDER | CLOCK_BYPASS, div == 1 ? CLOCK_BYPASS : div << 19);
  return SF57_XTAL_HZ / div;
}

static void mode(struct spi_dev_s *dev, enum spi_mode_e val)
{
  if ((unsigned)val > 3) { g_error = -ENOTSUP; return; }
  configure(PHASE | POLARITY,
            ((val & 1u) ? PHASE : 0) | ((val & 2u) ? POLARITY : 0));
}

static void bits(struct spi_dev_s *dev, int n)
{
  if (n < 4 || n > 16) { g_error = -ENOTSUP; return; }
  g_bits = n;
  configure(WORD_SIZE, (uint32_t)(n - 1) << 5);
}

static int wait_flag(uint32_t mask, bool set)
{
  if (((getreg32(STATUS) & mask) != 0) == set) return 0;
  clock_t start = clock_systime_ticks();
  do
    {
      if (((getreg32(STATUS) & mask) != 0) == set) return 0;
    }
  while (clock_systime_ticks() - start < MSEC2TICK(20));
  return -ETIMEDOUT;
}

static void recover(void)
{
  uint32_t status = getreg32(STATUS);
  putreg32(g_ctrl, CTRL);
  for (unsigned n = 0; n < 32 && (getreg32(STATUS) & RX_DATA); n++)
    getreg32(DATA);
  putreg32(g_ctrl | ENABLE, CTRL);
  syslog(LOG_ERR, "SPI2 timeout, status=%08lx\n", (unsigned long)status);
}

static uint32_t send_word(struct spi_dev_s *dev, uint32_t value)
{
  if (g_error < 0) return 0xffffu;
  g_error = wait_flag(TX_SPACE, true);
  if (g_error == 0)
    {
      putreg32(value, DATA);
      g_error = wait_flag(RX_DATA, true);
    }
  if (g_error == 0) return getreg32(DATA) & ((1u << g_bits) - 1);
  recover();
  return 0xffffu;
}

#ifdef CONFIG_SF57_GPDMA
#define SPI2_DMA_RX_CHANNEL  4
#define SPI2_DMA_TX_CHANNEL  7
#define SPI2_DMA_RX_REQUEST  31
#define SPI2_DMA_TX_REQUEST  30
#define SPI2_DMA_RX_ENABLE   (1u << 11)
#define SPI2_DMA_TX_ENABLE   (1u << 10)
#define SPI2_DMA_RX_STALL    (1u << 17)
#define SPI2_DMA_RX_IRQ      (1u << 2)
#define SPI2_DMA_TX_IRQ      (1u << 3)
#define SPI2_DMA_RX_OVERRUN  (1u << 20)
#define SPI2_DMA_BUFFER_SIZE 256

/* The bus lock protects these buffers. Each one occupies whole cache lines. */

static uint8_t g_spi2_dma_tx[SPI2_DMA_BUFFER_SIZE] aligned_data(32);
static uint8_t g_spi2_dma_rx[SPI2_DMA_BUFFER_SIZE] aligned_data(32);

struct spi2_dma_completion_s
{
  sem_t sem;
  ssize_t result;
};

static void spi2_dma_done(FAR struct dma_chan_s *chan, FAR void *arg,
                          ssize_t len)
{
  FAR struct spi2_dma_completion_s *completion = arg;

  completion->result = len;
  nxsem_post(&completion->sem);
}

/* Arm RX before TX can generate any clocks. Disable request generation
 * before stopping either channel so its callback can no longer fire.
 */

static int spi2_dma_chunk(FAR struct dma_chan_s *rxchan,
                           FAR struct dma_chan_s *txchan,
                           FAR const uint8_t *tx, FAR uint8_t *rx,
                           size_t len)
{
  struct spi2_dma_completion_s received;
  struct spi2_dma_completion_s sent;
  uintptr_t rxaddr = (uintptr_t)g_spi2_dma_rx;
  uintptr_t txaddr = (uintptr_t)g_spi2_dma_tx;
  uint32_t fifo = getreg32(FIFOCTRL);
  uint32_t inte = getreg32(INTEN);
  int ret;
  int stopret;

  if (tx)
    {
      memcpy(g_spi2_dma_tx, tx, len);
    }
  else
    {
      memset(g_spi2_dma_tx, 0xff, len);
    }

  up_clean_dcache(txaddr, txaddr + SPI2_DMA_BUFFER_SIZE);
  up_flush_dcache(rxaddr, rxaddr + SPI2_DMA_BUFFER_SIZE);
  nxsem_init(&received.sem, 0, 0);
  nxsem_init(&sent.sem, 0, 0);

  putreg32(SPI2_DMA_RX_OVERRUN, STATUS);
  ret = DMA_START(rxchan, spi2_dma_done, &received, rxaddr, DATA, len);
  if (ret == OK)
    {
      ret = DMA_START(txchan, spi2_dma_done, &sent, DATA, txaddr, len);
    }

  if (ret == OK)
    {
      /* SPI service interrupts are routed to DMA. The SPI NVIC line
       * remains disabled.
       */

      putreg32(inte | SPI2_DMA_RX_IRQ | SPI2_DMA_TX_IRQ, INTEN);
      putreg32(fifo | SPI2_DMA_RX_ENABLE | SPI2_DMA_TX_ENABLE |
               SPI2_DMA_RX_STALL, FIFOCTRL);
      ret = nxsem_tickwait_uninterruptible(&sent.sem, MSEC2TICK(100));
      if (ret == OK && sent.result != (ssize_t)len)
        {
          ret = -EIO;
        }
    }

  if (ret == OK)
    {
      ret = nxsem_tickwait_uninterruptible(&received.sem, MSEC2TICK(100));
      if (ret == OK && received.result != (ssize_t)len)
        {
          ret = -EIO;
        }
    }

  putreg32(fifo, FIFOCTRL);
  putreg32(inte, INTEN);
  stopret = DMA_STOP(txchan);
  if (ret == OK)
    {
      ret = stopret;
    }

  stopret = DMA_STOP(rxchan);
  if (ret == OK)
    {
      ret = stopret;
    }

  nxsem_destroy(&received.sem);
  nxsem_destroy(&sent.sem);

  if (ret == OK)
    {
      ret = wait_flag(BUSY, false);
    }

  if (ret == OK && (getreg32(STATUS) & SPI2_DMA_RX_OVERRUN) != 0)
    {
      ret = -EIO;
    }

  if (ret == OK && rx)
    {
      up_invalidate_dcache(rxaddr, rxaddr + SPI2_DMA_BUFFER_SIZE);
      memcpy(rx, g_spi2_dma_rx, len);
    }

  return ret;
}

static int spi2_dma_exchange(FAR const void *tx, FAR void *rx, size_t words)
{
  FAR struct dma_dev_s *dma = sf57_dma_get_device();
  FAR struct dma_chan_s *rxchan;
  FAR struct dma_chan_s *txchan;
  unsigned int width = g_bits > 8 ? 2 : 1;
  struct dma_config_s receive =
    {
      .direction = DMA_DEV_TO_MEM,
      .priority = 2,
      .src_width = width,
      .dst_width = width,
      .src_drq = SPI2_DMA_RX_REQUEST,
      .dst_step = width
    };
  struct dma_config_s send =
    {
      .direction = DMA_MEM_TO_DEV,
      .priority = 1,
      .src_width = width,
      .dst_width = width,
      .dst_drq = SPI2_DMA_TX_REQUEST,
      .src_step = width
    };
  FAR const uint8_t *input = tx;
  FAR uint8_t *output = rx;
  int ret;

  rxchan = DMA_GET_CHAN(dma, SPI2_DMA_RX_CHANNEL);
  if (!rxchan)
    {
      return -EBUSY;
    }

  txchan = DMA_GET_CHAN(dma, SPI2_DMA_TX_CHANNEL);
  if (!txchan)
    {
      DMA_PUT_CHAN(dma, rxchan);
      return -EBUSY;
    }

  ret = DMA_CONFIG(rxchan, &receive);
  if (ret == OK)
    {
      ret = DMA_CONFIG(txchan, &send);
    }

  while (words != 0 && ret == OK)
    {
      size_t frames = SPI2_DMA_BUFFER_SIZE / width;
      size_t len;

      if (frames > words)
        {
          frames = words;
        }

      len = frames * width;
      ret = spi2_dma_chunk(rxchan, txchan, input, output, len);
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

static void exchange(struct spi_dev_s *dev, const void *tx, void *rx,
                     size_t words)
{
#ifdef CONFIG_SF57_GPDMA
  if (g_error == OK && words >= 32 && (g_bits == 8 || g_bits == 16))
    {
      g_error = spi2_dma_exchange(tx, rx, words);
      if (g_error < 0)
        {
          recover();
        }

      return;
    }
#endif

  for (size_t i = 0; i < words && !g_error; i++)
    {
      uint32_t val = 0xffff;
      if (tx) val = g_bits > 8 ? ((const uint16_t *)tx)[i] : ((const uint8_t *)tx)[i];
      val = send_word(dev, val);
      if (rx && g_bits > 8) ((uint16_t *)rx)[i] = val;
      else if (rx) ((uint8_t *)rx)[i] = val;
    }
  if (!g_error)
    {
      g_error = wait_flag(BUSY, false);
      if (g_error < 0) recover();
    }
}

static const struct spi_ops_s g_ops =
{
  .lock = bus_lock, .select = select_device, .setfrequency = frequency,
  .setmode = mode, .setbits = bits, .send = send_word, .exchange = exchange
};
static struct spi_dev_s g_spi = { .ops = &g_ops };

struct spi_dev_s *sf57_spi2_initialize(void)
{
  putreg32(CLOCK_GATE | SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  sf57_gpio_latch(BOARD_CS, true);
  sf57_pad(BOARD_CS, 0, SF57_PULLUP);
  sf57_gpio_drive(BOARD_CS, true);
  if (sf57_pinmux_set_freeio(CONFIG_SF57_SPI2_DIO_PIN,
                             SF57_FREEIO_SPI2_DIO, 0) < 0 ||
      sf57_pinmux_set_freeio(CONFIG_SF57_SPI2_DI_PIN,
                             SF57_FREEIO_SPI2_DI, SF57_PULLDOWN) < 0 ||
      sf57_pinmux_set_freeio(CONFIG_SF57_SPI2_CLK_PIN,
                             SF57_FREEIO_SPI2_CLK, 0) < 0)
    {
      return NULL;
    }
  putreg32(g_ctrl, CTRL);
  putreg32(0, FRAMECTRL);
  putreg32(0, INTEN);
  putreg32(0, FIFOCTRL);
  putreg32(g_ctrl | ENABLE, CTRL);
  return &g_spi;
}

int sf57_spi2_loopback(unsigned hz, enum spi_mode_e m, int width,
                       const void *tx, void *rx, size_t n)
{
  int ret = bus_lock(&g_spi, true);
  if (ret < 0) return ret;
  uint32_t saved = g_ctrl;
  unsigned saved_bits = g_bits;
  frequency(&g_spi, hz);
  mode(&g_spi, m);
  bits(&g_spi, width);
  configure(0, LOOPBACK);
  exchange(&g_spi, tx, rx, n);
  configure(UINT32_MAX, saved);
  g_bits = saved_bits;
  return bus_lock(&g_spi, false);
}
