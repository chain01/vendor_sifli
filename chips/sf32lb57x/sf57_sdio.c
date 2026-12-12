/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_sdio.c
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

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
#include <syslog.h>

#include <nuttx/arch.h>
#include <nuttx/irq.h>
#include <nuttx/spinlock.h>
#include <nuttx/clock.h>
#include <nuttx/mutex.h>
#include <nuttx/sdio.h>
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
#  include <nuttx/cache.h>
#  include <nuttx/semaphore.h>
#endif
#include <arch/chip/perf.h>
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
#  include <nuttx/wqueue.h>
#endif

#include "sf57_iochip.h"

#ifdef CONFIG_SF57_SDCARD

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* TF and AIC8800 use opposite controllers on the two boards. */

#ifdef CONFIG_SF57_BOARD_EPD
#  define SF57_SD_BASE          0x50046000u
#  define SF57_SD_RCC_BIT       SF57_RCC_SDMMC2
#  define SF57_SD_FUNCTION      3u
#  define SF57_SD_DRQ           59u
#  define SF57_SD_LOG           "SF57 SD2 "
#  if CONFIG_SF57_SDCARD_CLK_PIN != 47 || CONFIG_SF57_SDCARD_CMD_PIN != 48 || \
      CONFIG_SF57_SDCARD_D0_PIN != 49
#    error "EPD J1 requires SDMMC2 on PA45..50"
#  endif
#else
#  define SF57_SD_BASE          0x50045000u
#  define SF57_SD_RCC_BIT       SF57_RCC_SDMMC1
#  define SF57_SD_FUNCTION      2u
#  define SF57_SD_DRQ           57u
#  define SF57_SD_LOG           "SF57 SD1 "
#endif

#define SF57_SD_SR              (SF57_SD_BASE + 0x00u)
#define SF57_SD_CCR             (SF57_SD_BASE + 0x04u)
#define SF57_SD_CAR             (SF57_SD_BASE + 0x08u)
#define SF57_SD_RIR             (SF57_SD_BASE + 0x0cu)
#define SF57_SD_RAR1            (SF57_SD_BASE + 0x10u)
#define SF57_SD_RAR2            (SF57_SD_BASE + 0x14u)
#define SF57_SD_RAR3            (SF57_SD_BASE + 0x18u)
#define SF57_SD_RAR4            (SF57_SD_BASE + 0x1cu)
#define SF57_SD_TOR             (SF57_SD_BASE + 0x20u)
#define SF57_SD_DCR             (SF57_SD_BASE + 0x24u)
#define SF57_SD_DLR             (SF57_SD_BASE + 0x28u)
#define SF57_SD_IER             (SF57_SD_BASE + 0x2cu)
#define SF57_SD_CLKCR           (SF57_SD_BASE + 0x30u)
#define SF57_SD_PCR             (SF57_SD_BASE + 0x34u)
#define SF57_SD_PWR_UP          2u
#define SF57_SD_PWR_ON          3u
#define SF57_SD_CDR             (SF57_SD_BASE + 0x3cu)
#define SF57_SD_DSR             (SF57_SD_BASE + 0x54u)
#define SF57_SD_CASR            (SF57_SD_BASE + 0x5cu)
#define SF57_SD_NORMAL_REQ      (1u << 0)
#define SF57_SD_NORMAL_READY    (1u << 1)
#define SF57_SD_FDLR            (SF57_SD_BASE + 0x50u)
#define SF57_SD_FDLR_VALID_EN   (1u << 12)
#define SF57_SD_FIFO            (SF57_SD_BASE + 0x200u)
#define SF57_SD_SR_ALL          0x3ffffu
#define SF57_SD_MIN_TOR         20000u
#define SF57_SD_CMD_START       (1u << 0)
#define SF57_SD_CMD_TX_ENABLE   (1u << 8)
#define SF57_SD_CMD_RESPONSE    (1u << 16)
#define SF57_SD_CMD_LONG        (1u << 17)
#define SF57_SD_CMD_INDEX_SHIFT 18
#define SF57_SD_CMD_SENT        (1u << 12)
#define SF57_SD_CMD_DONE        (1u << 1)
#define SF57_SD_CMD_CRC_ERROR   (1u << 2)
#define SF57_SD_CMD_TIMEOUT     (1u << 3)
#define SF57_SD_DATA_DONE       (1u << 5)
#define SF57_SD_DATA_CRC_ERROR  (1u << 6)
#define SF57_SD_DATA_TIMEOUT    (1u << 7)
#define SF57_SD_STARTBIT_ERROR  (1u << 8)
#define SF57_SD_FIFO_UNDERRUN   (1u << 9)
#define SF57_SD_FIFO_OVERRUN    (1u << 10)
#define SF57_SD_STATUS_ERROR    (SF57_SD_CMD_CRC_ERROR | \
                                 SF57_SD_CMD_TIMEOUT | \
                                 SF57_SD_DATA_CRC_ERROR | \
                                 SF57_SD_DATA_TIMEOUT | \
                                 SF57_SD_STARTBIT_ERROR | \
                                 SF57_SD_FIFO_UNDERRUN | \
                                 SF57_SD_FIFO_OVERRUN | (1u << 17))
#define SF57_SD_COMMAND_FLAGS   (SF57_SD_CMD_SENT | SF57_SD_CMD_DONE | \
                                 SF57_SD_CMD_CRC_ERROR | SF57_SD_CMD_TIMEOUT)
#define SF57_SD_DCR_START       (1u << 0)
#define SF57_SD_DCR_ENABLE      (1u << 8)
#define SF57_SD_DCR_READ        (1u << 9)
#define SF57_SD_DCR_4BIT        (1u << 11)
#define SF57_SD_DCR_BLOCK_SHIFT 16
#define SF57_SD_CLK_STOP        (1u << 0)
#define SF57_SD_CLK_VOID_FIFO   (1u << 1)
#define SF57_SD_CDR_CMD_OPEN    (1u << 5)
#define SF57_SD_CMD_TIMEOUT_MS  250u
#define SF57_SD_DATA_TIMEOUT_MS 1000u
#define SF57_SD_BLOCK_SIZE      512u
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
#  define SF57_SD_MAX_BLOCKS    CONFIG_MMCSD_MULTIBLOCK_LIMIT
#else
#  define SF57_SD_MAX_BLOCKS    1u
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_sdio_s
{
  struct sdio_dev_s dev;
  uint32_t blocklen;
  uint32_t nblocks;
  uint32_t wait_timeout;
  uint32_t cmd_timeout;
  uint32_t wire_mode;
  enum sdio_clock_e rate;
  FAR uint8_t *buffer;
  size_t nbytes;
  sdio_eventset_t wait_events;
  sdio_eventset_t pending_events;
  int error;
  bool data_pending;
  bool present;
  uint32_t write_cmd;
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  FAR struct dma_chan_s *dma;
  sem_t dma_done;
  volatile ssize_t dma_result;
  bool dma_fault;
#endif
  bool writing;
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
  worker_t callback;
  FAR void *callback_arg;
  sdio_eventset_t callback_events;
#endif
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct sf57_sdio_s g_sf57_sdio;

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

#ifdef CONFIG_SDIO_MUXBUS
static int sf57_sdio_lock(FAR struct sdio_dev_s *dev, bool lock);
#endif
static void sf57_sdio_reset(FAR struct sdio_dev_s *dev);
static sdio_capset_t sf57_sdio_capabilities(FAR struct sdio_dev_s *dev);
static sdio_statset_t sf57_sdio_status(FAR struct sdio_dev_s *dev);
static void sf57_sdio_widebus(FAR struct sdio_dev_s *dev, bool enable);
static void sf57_sdio_clock(FAR struct sdio_dev_s *dev,
                            enum sdio_clock_e rate);
static int sf57_sdio_attach(FAR struct sdio_dev_s *dev);
static int sf57_sdio_sendcmd(FAR struct sdio_dev_s *dev, uint32_t cmd,
                             uint32_t arg);
#ifdef CONFIG_SDIO_BLOCKSETUP
static void sf57_sdio_blocksetup(FAR struct sdio_dev_s *dev,
                                 unsigned int blocklen,
                                 unsigned int nblocks);
#endif
static int sf57_sdio_recvsetup(FAR struct sdio_dev_s *dev,
                               FAR uint8_t *buffer, size_t nbytes);
static int sf57_sdio_sendsetup(FAR struct sdio_dev_s *dev,
                               FAR const uint8_t *buffer, size_t nbytes);
static int sf57_sdio_cancel(FAR struct sdio_dev_s *dev);
static int sf57_sdio_waitresponse(FAR struct sdio_dev_s *dev, uint32_t cmd);
static int sf57_sdio_recvshort(FAR struct sdio_dev_s *dev, uint32_t cmd,
                               FAR uint32_t *response);
static int sf57_sdio_recvlong(FAR struct sdio_dev_s *dev, uint32_t cmd,
                              FAR uint32_t response[4]);
static void sf57_sdio_waitenable(FAR struct sdio_dev_s *dev,
                                 sdio_eventset_t eventset,
                                 uint32_t timeout);
static sdio_eventset_t sf57_sdio_eventwait(FAR struct sdio_dev_s *dev);
static void sf57_sdio_callbackenable(FAR struct sdio_dev_s *dev,
                                     sdio_eventset_t eventset);
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
static int sf57_sdio_registercallback(FAR struct sdio_dev_s *dev,
                                      worker_t callback, FAR void *arg);
#endif

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct sdio_dev_s g_sf57_sdio_template =
{
#ifdef CONFIG_SDIO_MUXBUS
  .lock = sf57_sdio_lock,
#endif
  .reset = sf57_sdio_reset,
  .capabilities = sf57_sdio_capabilities,
  .status = sf57_sdio_status,
  .widebus = sf57_sdio_widebus,
  .clock = sf57_sdio_clock,
  .attach = sf57_sdio_attach,
  .sendcmd = sf57_sdio_sendcmd,
#ifdef CONFIG_SDIO_BLOCKSETUP
  .blocksetup = sf57_sdio_blocksetup,
#endif
  .recvsetup = sf57_sdio_recvsetup,
  .sendsetup = sf57_sdio_sendsetup,
  .cancel = sf57_sdio_cancel,
  .waitresponse = sf57_sdio_waitresponse,
  .recv_r1 = sf57_sdio_recvshort,
  .recv_r2 = sf57_sdio_recvlong,
  .recv_r3 = sf57_sdio_recvshort,
  .recv_r4 = sf57_sdio_recvshort,
  .recv_r5 = sf57_sdio_recvshort,
  .recv_r6 = sf57_sdio_recvshort,
  .recv_r7 = sf57_sdio_recvshort,
  .waitenable = sf57_sdio_waitenable,
  .eventwait = sf57_sdio_eventwait,
  .callbackenable = sf57_sdio_callbackenable,
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
  .registercallback = sf57_sdio_registercallback,
#endif
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifdef CONFIG_SDIO_MUXBUS
static int sf57_sdio_lock(FAR struct sdio_dev_s *dev, bool lock)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  return lock ? nxmutex_lock(&priv->dev.mutex) :
                nxmutex_unlock(&priv->dev.mutex);
}
#endif

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
/* UM5701 sections 6.1 and 14.1: SDMMC1 DRQ 57, SDMMC2 DRQ 59.
 * Use HCPU DMA channel index 3. The radio uses index 2. The MMCSD layer
 * serializes transfers for the single slot. Both buffer boundaries must
 * be whole cache lines so maintenance never touches neighbouring data.
 */

#define SF57_SD_DMA_CHANNEL 3

static uint8_t g_sd_staging[CONFIG_MMCSD_MULTIBLOCK_LIMIT * 512]
  aligned_data(32);
static struct sf57_sd_stats_s g_sd_stats;

void sf57_sdio_stats(FAR struct sf57_sd_stats_s *stats)
{
  irqstate_t flags = enter_critical_section();
  *stats = g_sd_stats;
  if (stats->hz)
    {
      uint32_t div = ((getreg32(SF57_SD_CLKCR) >> 8) & 0x1fffu) + 1;
      stats->hz = sf57_hclk_hz() / div;
    }
  leave_critical_section(flags);
}

static void sf57_dma_done(FAR struct dma_chan_s *chan, FAR void *arg,
                          ssize_t length)
{
  FAR struct sf57_sdio_s *priv = arg;
  priv->dma_result = length;
  nxsem_post(&priv->dma_done);
}

/* Call in the same task that acquired the channel. Stop also disarms
 * the ISR under the DMA driver's critical section before a new request.
 */

static int sf57_dma_release(FAR struct sf57_sdio_s *priv)
{
  int ret = OK;

  if (priv->dma != NULL)
    {
      ret = DMA_STOP(priv->dma);
      DMA_PUT_CHAN(sf57_dma_get_device(), priv->dma);
      priv->dma = NULL;
      if (ret < 0)
        {
          priv->dma_fault = true;
        }
    }

  return ret;
}

static int sf57_dma_begin(FAR struct sf57_sdio_s *priv,
                          FAR const uint8_t *src)
{
  uintptr_t mem = (uintptr_t)g_sd_staging;
  size_t len = priv->nbytes;
  bool tx = src != NULL;
  struct dma_config_s config =
    {
      .direction = tx ? DMA_MEM_TO_DEV : DMA_DEV_TO_MEM,
      .priority = 1,
      .src_width = 4,
      .dst_width = 4,
      .src_drq = SF57_SD_DRQ,
      .dst_drq = SF57_SD_DRQ,
      .src_step = tx ? 4 : 0,
      .dst_step = tx ? 0 : 4
    };
  int ret;

  if (priv->dma_fault || priv->dma != NULL ||
      len > sizeof(g_sd_staging) || (len & 511u) != 0)
    {
      return -EIO;
    }

  priv->dma = DMA_GET_CHAN(sf57_dma_get_device(), SF57_SD_DMA_CHANNEL);
  if (priv->dma == NULL)
    {
      return -EBUSY;
    }

  ret = DMA_CONFIG(priv->dma, &config);
  if (ret < 0)
    {
      sf57_dma_release(priv);
      return ret;
    }

  if (tx)
    {
      memcpy(g_sd_staging, src, len);
      up_clean_dcache(mem, mem + len);
    }
  else
    {
      up_invalidate_dcache(mem, mem + len);
    }

  while (nxsem_trywait(&priv->dma_done) == OK)
    {
    }

  priv->dma_result = -EINPROGRESS;
  ret = DMA_START(priv->dma, sf57_dma_done, priv,
                  tx ? SF57_SD_FIFO : mem, tx ? mem : SF57_SD_FIFO, len);
  if (ret < 0)
    {
      sf57_dma_release(priv);
    }

  return ret;
}

/* DMA completion only proves that all words reached or left the FIFO.
 * The SD data phase and card CRC are checked independently. On an early
 * data error there may never be a DMA interrupt.
 */

static int sf57_dma_wait(FAR struct sf57_sdio_s *priv, clock_t start)
{
  clock_t limit = MSEC2TICK(priv->wait_timeout);
  clock_t slice = MSEC2TICK(10) + 1;

  while (priv->dma_result == -EINPROGRESS)
    {
      uint32_t status = getreg32(SF57_SD_SR);
      clock_t elapsed = clock_systime_ticks() - start;
      int ret;

      if (!sf57_sdio_status(&priv->dev))
        {
          return -ENODEV;
        }

      if (status & SF57_SD_STATUS_ERROR)
        {
          return (status & SF57_SD_DATA_TIMEOUT) ? -ETIMEDOUT : -EIO;
        }

      if (elapsed >= limit)
        {
          return -ETIMEDOUT;
        }

      ret = nxsem_tickwait_uninterruptible(&priv->dma_done,
                 limit - elapsed < slice ? limit - elapsed : slice);
      if (ret < 0 && ret != -ETIMEDOUT)
        {
          return ret;
        }
    }

  return priv->dma_result == (ssize_t)priv->nbytes ? OK : -EIO;
}
#endif

static void sf57_sdio_clear_status(uint32_t status)
{
  putreg32(status, SF57_SD_SR);
}

static void sf57_sdio_reset(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  /* A timed-out command can leave CMD_BUSY set. Reset only the TF host,
   * preserving the independent Wi-Fi link.
   */

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  sf57_dma_release(priv);
#endif
  modifyreg32(SF57_RCC + 0x04u, 0, SF57_SD_RCC_BIT);
  up_udelay(10);
  modifyreg32(SF57_RCC + 0x04u, SF57_SD_RCC_BIT, 0);
  putreg32(SF57_SD_CLK_VOID_FIFO | SF57_SD_CLK_STOP, SF57_SD_CLKCR);
  putreg32(SF57_SD_PWR_UP, SF57_SD_PCR);
  putreg32((511u << SF57_SD_DCR_BLOCK_SHIFT) | priv->wire_mode, SF57_SD_DCR);
  putreg32(0, SF57_SD_IER);
  putreg32(0, SF57_SD_CDR); /* DAT3 is not wired to card detect. */
  putreg32(SF57_SD_FDLR_VALID_EN, SF57_SD_FDLR);
  putreg32(SF57_SD_MIN_TOR, SF57_SD_TOR);
  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  priv->data_pending = false;
  priv->error = 0;
  priv->write_cmd = 0;
  priv->writing = false;
}

static sdio_capset_t sf57_sdio_capabilities(FAR struct sdio_dev_s *dev)
{
  (void)dev;
#if defined(CONFIG_SF57_BOARD_EPD) && !defined(CONFIG_SDIO_WIDTH_D1_ONLY)
#  ifdef CONFIG_SF57_SDCARD_HIGHSPEED
  return SDIO_CAPS_4BIT | SDIO_CAPS_SD_HS_MODE;
#  else
  return SDIO_CAPS_4BIT;
#  endif
#else
  return SDIO_CAPS_1BIT_ONLY;
#endif
}

static sdio_statset_t sf57_sdio_status(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  irqstate_t flags = enter_critical_section();
  bool present = priv->present;
  leave_critical_section(flags);
  return present ? SDIO_STATUS_PRESENT : 0;
}

static void sf57_sdio_widebus(FAR struct sdio_dev_s *dev, bool enable)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  bool wide = enable && (sf57_sdio_capabilities(dev) & SDIO_CAPS_4BIT);
  irqstate_t flags = enter_critical_section();
  priv->wire_mode = wide ? SF57_SD_DCR_4BIT : 0;
  leave_critical_section(flags);
}

static void sf57_sdio_clock(FAR struct sdio_dev_s *dev,
                            enum sdio_clock_e rate)
{
  uint32_t source_hz;
  uint32_t hz;
  uint32_t divider;
  uint32_t value;

  struct sf57_sdio_s *priv = (struct sf57_sdio_s *)dev;

  priv->rate = rate;
  if (rate == CLOCK_SDIO_DISABLED)
    {
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
      g_sd_stats.hz = 0;
#endif
      modifyreg32(SF57_SD_CLKCR, 0, SF57_SD_CLK_STOP);
      putreg32(0, SF57_SD_PCR);
      sf57_sdio_widebus(dev, false);
      return;
    }

  if (rate == CLOCK_IDMODE)
    {
      sf57_sdio_reset(dev);
      up_udelay(1000);
    }

  source_hz = sf57_hclk_hz();
#ifdef CONFIG_SF57_SDCARD_FREQ
  hz = rate == CLOCK_IDMODE ? 400000u : CONFIG_SF57_SDCARD_FREQ;
#else
  hz = rate == CLOCK_IDMODE ? 400000u : 12000000u;
#endif
#ifdef CONFIG_SF57_SDCARD_HIGHSPEED
  /* ACMD6 changes width only. Only the SD memory CMD6 handshake in the
   * MMCSD layer can request the faster 3.3 V transfer clock.
   */

  if (rate == CLOCK_SD_TRANSFER_4BIT_HS && priv->wire_mode)
    {
      hz = 48000000u;
    }
#endif

#ifdef CONFIG_SF57_CPUFREQ
  /* A card can be inserted with HCLK reduced. Size the divider for the
   * highest OPP so raising HCLK later cannot overclock the slot.
   */

  if (source_hz < 240000000u)
    {
      source_hz = 240000000u;
    }
#endif

  if (hz > source_hz)
    {
      hz = source_hz;
    }

  divider = source_hz / hz;
  if (source_hz % hz != 0)
    {
      divider++;
    }

  if (divider < 2)
    {
      divider = 2;
    }

  if (divider > 0x2000u)
    {
      divider = 0x2000u;
    }

  divider--;
  value = getreg32(SF57_SD_CLKCR) &
          ~((0x1fffu << 8) | SF57_SD_CLK_STOP);
  value |= (divider & 0x1fffu) << 8;
  value |= SF57_SD_CLK_VOID_FIFO;
  putreg32(value, SF57_SD_CLKCR);
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  g_sd_stats.hz = source_hz / (divider + 1u);
#endif
  priv->cmd_timeout = source_hz / (divider + 1u) / 10u;
  if (priv->cmd_timeout < SF57_SD_MIN_TOR)
    {
      priv->cmd_timeout = SF57_SD_MIN_TOR;
    }

  putreg32(priv->cmd_timeout, SF57_SD_TOR);
  putreg32(SF57_SD_PWR_ON, SF57_SD_PCR);
  if (rate == CLOCK_IDMODE)
    {
      /* Supply >74 clocks before the first CMD0 after insertion. */
      up_udelay(1000);
    }
}

static void sf57_sdio_recover(FAR struct sf57_sdio_s *priv)
{
  enum sdio_clock_e rate = priv->rate;

  /* Reset only the TF host to empty its FIFO and clear busy. Restore the
   * negotiated transfer clock without resetting the card or Wi-Fi.
   */

  sf57_sdio_clock(&priv->dev, CLOCK_IDMODE);
  if (rate != CLOCK_IDMODE)
    {
      sf57_sdio_clock(&priv->dev, rate);
    }
}

static int sf57_sdio_timeout(FAR struct sf57_sdio_s *priv)
{
  sf57_sdio_recover(priv);
  priv->error = -ETIMEDOUT;
  return priv->error;
}

static int sf57_sdio_attach(FAR struct sdio_dev_s *dev)
{
  (void)dev;
  return OK;
}

#ifdef CONFIG_SDIO_BLOCKSETUP
static void sf57_sdio_blocksetup(FAR struct sdio_dev_s *dev,
                                 unsigned int blocklen,
                                 unsigned int nblocks)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  priv->blocklen = blocklen;
  priv->nblocks = nblocks;
}
#endif

static int sf57_sdio_sendcmd(FAR struct sdio_dev_s *dev, uint32_t cmd,
                             uint32_t arg)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t response = cmd & MMCSD_RESPONSE_MASK;
  uint32_t transfer = cmd & MMCSD_DATAXFR_MASK;
  uint32_t ccr;

  /* The upper layer can request a response even after sendcmd fails. */

  priv->write_cmd = 0;
  if (!sf57_sdio_status(dev))
    {
      priv->error = -ENODEV;
      return priv->error;
    }

  /* NuttX provides BLOCKSETUP before a read command, but only AFTER
   * CMD24/CMD25 and R1 for a write. Never validate a new write against
   * the previous request's block count.
   */

  if (((cmd & MMCSD_MULTIBLOCK) &&
       (SF57_SD_MAX_BLOCKS == 1 ||
        (cmd != MMCSD_CMD18 && cmd != MMCSD_CMD25))) ||
      (transfer != MMCSD_NODATAXFR && transfer != MMCSD_RDDATAXFR &&
       cmd != MMCSD_CMD24 && cmd != MMCSD_CMD25))
    {
      priv->error = -ENOTSUP;
      return priv->error;
    }

  if (SF57_SD_MAX_BLOCKS == 1 && cmd == MMCSD_CMD24 &&
      (priv->blocklen != SF57_SD_BLOCK_SIZE || priv->nblocks != 1))
    {
      priv->error = -EINVAL;
      return priv->error;
    }

  if (transfer == MMCSD_RDDATAXFR &&
      (!priv->data_pending || priv->writing ||
       (cmd == MMCSD_CMD18) != (priv->nblocks > 1) ||
       (cmd == MMCSD_CMD17 && priv->blocklen != SF57_SD_BLOCK_SIZE)))
    {
      priv->error = -EINVAL;
      return priv->error;
    }

  /* The TF host is dedicated to its socket. Keep normal access until the
   * next peripheral reset, with no memory-mapped reads of the card.
   */

  if (cmd != MMCSD_CMD0 &&
      !(getreg32(SF57_SD_CASR) & SF57_SD_NORMAL_READY))
    {
      putreg32(SF57_SD_NORMAL_REQ, SF57_SD_CASR);
      for (unsigned int i = 0; !(getreg32(SF57_SD_CASR) &
                               SF57_SD_NORMAL_READY); i++)
        {
          if (i >= 1000)
            {
              syslog(LOG_ERR, SF57_SD_LOG "CASR timeout\n");
              return sf57_sdio_timeout(priv);
            }

          up_udelay(1);
        }
    }

  /* Allow eight clocks of turnaround. During identification the 400 kHz
   * divider can yield 80 kHz at the lowest HCLK operating point.
   */

  up_udelay(priv->rate == CLOCK_IDMODE ? 105 : 2);
  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  putreg32(transfer == MMCSD_NODATAXFR ? priv->cmd_timeout :
           5u * priv->cmd_timeout, SF57_SD_TOR);
  modifyreg32(SF57_SD_CDR, SF57_SD_CDR_CMD_OPEN,
              (cmd & MMCSD_OPENDRAIN) != 0 ?
              SF57_SD_CDR_CMD_OPEN : 0);
  putreg32(arg, SF57_SD_CAR);

  ccr = SF57_SD_CMD_START | SF57_SD_CMD_TX_ENABLE |
        (((cmd & MMCSD_CMDIDX_MASK) >> MMCSD_CMDIDX_SHIFT) <<
         SF57_SD_CMD_INDEX_SHIFT);
  if (response == MMCSD_R2_RESPONSE)
    {
      ccr |= SF57_SD_CMD_RESPONSE | SF57_SD_CMD_LONG;
    }
  else if (response != MMCSD_NO_RESPONSE)
    {
      ccr |= SF57_SD_CMD_RESPONSE;
    }

  priv->error = 0;
  if (transfer == MMCSD_RDDATAXFR)
    {
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
      if (cmd == MMCSD_CMD18)
        {
          priv->error = sf57_dma_begin(priv, NULL);
          if (priv->error < 0)
            {
              return priv->error;
            }
        }
#endif
      modifyreg32(SF57_SD_DCR, 0, SF57_SD_DCR_START);
    }

  putreg32(ccr, SF57_SD_CCR);

  return OK;
}

static void sf57_sdio_waitenable(FAR struct sdio_dev_s *dev,
                                 sdio_eventset_t eventset,
                                 uint32_t timeout)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  priv->wait_events = eventset;
  priv->wait_timeout = timeout == 0 ? SF57_SD_DATA_TIMEOUT_MS : timeout;
  priv->pending_events = 0;
}

static int sf57_sdio_waitresponse(FAR struct sdio_dev_s *dev, uint32_t cmd)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t response = cmd & MMCSD_RESPONSE_MASK;
  clock_t start = clock_systime_ticks();

  while (clock_systime_ticks() - start <
         MSEC2TICK(SF57_SD_CMD_TIMEOUT_MS))
    {
      uint32_t status = getreg32(SF57_SD_SR);

      if (status & SF57_SD_CMD_TIMEOUT)
        {
          syslog(LOG_ERR, SF57_SD_LOG "CMD%u timeout SR=%08lx\n",
                 (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
                 (unsigned long)status);
          return sf57_sdio_timeout(priv);
        }

      if (response != MMCSD_R3_RESPONSE &&
          response != MMCSD_R4_RESPONSE &&
          (status & SF57_SD_CMD_CRC_ERROR))
        {
          syslog(LOG_ERR, SF57_SD_LOG "CMD%u CRC error SR=%08lx\n",
                 (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
                 (unsigned long)status);
          priv->error = -EIO;
          return priv->error;
        }

      /* R3/R4 do not contain a valid CRC. A fast SCR response can finish
       * the data phase before this poll, so leave all data flags latched.
       */

      if (status & SF57_SD_CMD_DONE)
        {
          sf57_sdio_clear_status(status & SF57_SD_COMMAND_FLAGS);
          if (cmd == MMCSD_CMD0 || cmd == SD_ACMD41)
            {
              up_mdelay(5);
            }

          if (response == MMCSD_R1B_RESPONSE)
            {
              up_udelay(priv->rate == CLOCK_IDMODE ? 105 : 2);
              while ((getreg32(SF57_SD_DSR) & 1u) == 0)
                {
                  if (clock_systime_ticks() - start >=
                      MSEC2TICK(SF57_SD_CMD_TIMEOUT_MS))
                    {
                      return sf57_sdio_timeout(priv);
                    }
                }
            }

          return OK;
        }
    }

  syslog(LOG_ERR, SF57_SD_LOG "CMD%u wait timeout SR=%08lx RIR=%08lx\n",
         (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
         (unsigned long)getreg32(SF57_SD_SR),
         (unsigned long)getreg32(SF57_SD_RIR));
  return sf57_sdio_timeout(priv);
}

static int sf57_sdio_check_response(FAR struct sf57_sdio_s *priv,
                                    uint32_t cmd, uint32_t response_type)
{
  if ((cmd & MMCSD_RESPONSE_MASK) != response_type)
    {
      return -EINVAL;
    }

  if (priv->error < 0)
    {
      return priv->error;
    }

  if (response_type != MMCSD_NO_RESPONSE &&
      response_type != MMCSD_R2_RESPONSE &&
      response_type != MMCSD_R3_RESPONSE &&
      response_type != MMCSD_R4_RESPONSE &&
      (getreg32(SF57_SD_RIR) & 0x3fu) !=
      ((cmd & MMCSD_CMDIDX_MASK) >> MMCSD_CMDIDX_SHIFT))
    {
      syslog(LOG_ERR, SF57_SD_LOG "response index mismatch CMD%u RIR=%08lx\n",
             (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
             (unsigned long)getreg32(SF57_SD_RIR));
      return -EIO;
    }

  return OK;
}

static int sf57_sdio_recvshort(FAR struct sdio_dev_s *dev, uint32_t cmd,
                               FAR uint32_t *response)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t type = cmd & MMCSD_RESPONSE_MASK;
  int ret;

  if (!response)
    {
      return -EINVAL;
    }

  ret = sf57_sdio_check_response(priv, cmd, type);
  if (ret < 0)
    {
      return ret;
    }

  *response = getreg32(SF57_SD_RAR1);
  priv->write_cmd = cmd == MMCSD_CMD24 || cmd == MMCSD_CMD25 ? cmd : 0;
  return OK;
}

static int sf57_sdio_recvlong(FAR struct sdio_dev_s *dev, uint32_t cmd,
                              FAR uint32_t response[4])
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  int ret;

  if (!response)
    {
      return -EINVAL;
    }

  ret = sf57_sdio_check_response(priv, cmd, MMCSD_R2_RESPONSE);
  if (ret < 0)
    {
      return ret;
    }

  /* RAR1 is the low word. SF57 drops the CRC and end bit of a
   * 136-bit R2 frame. NuttX decodes CSD[127:126] from response[0].
   */

  uint32_t lo = getreg32(SF57_SD_RAR1);
  uint32_t midlo = getreg32(SF57_SD_RAR2);
  uint32_t midhi = getreg32(SF57_SD_RAR3);
  uint32_t hi = getreg32(SF57_SD_RAR4);
  response[0] = (hi << 8) | (midhi >> 24);
  response[1] = (midhi << 8) | (midlo >> 24);
  response[2] = (midlo << 8) | (lo >> 24);
  response[3] = lo << 8;
  return OK;
}

static int sf57_sdio_recvsetup(FAR struct sdio_dev_s *dev,
                               FAR uint8_t *buffer, size_t nbytes)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t blocklen = priv->blocklen;
  priv->data_pending = false;
  priv->writing = false;
  if (buffer == NULL || blocklen == 0 || blocklen > SF57_SD_BLOCK_SIZE ||
      priv->nblocks == 0 || priv->nblocks > SF57_SD_MAX_BLOCKS ||
      (priv->nblocks > 1 && blocklen != SF57_SD_BLOCK_SIZE) ||
      nbytes != blocklen * priv->nblocks)
    {
      return -EINVAL;
    }

  priv->buffer = buffer;
  priv->nbytes = nbytes;
  priv->error = 0;
  putreg32(0, SF57_SD_DCR);
  putreg32((uint32_t)(nbytes - 1u), SF57_SD_DLR);
  putreg32(SF57_SD_DCR_ENABLE | SF57_SD_DCR_READ | priv->wire_mode |
           ((blocklen - 1u) << SF57_SD_DCR_BLOCK_SHIFT), SF57_SD_DCR);
  priv->data_pending = true;
  return OK;
}

static int sf57_sdio_sendsetup(FAR struct sdio_dev_s *dev,
                               FAR const uint8_t *buffer, size_t nbytes)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t cmd = priv->write_cmd;
  uint32_t dcr;

  priv->write_cmd = 0;
  priv->data_pending = false;
  if (buffer == NULL || priv->blocklen != SF57_SD_BLOCK_SIZE ||
      priv->nblocks == 0 || priv->nblocks > SF57_SD_MAX_BLOCKS ||
      cmd != (priv->nblocks == 1 ? MMCSD_CMD24 : MMCSD_CMD25) ||
      nbytes != priv->nblocks * SF57_SD_BLOCK_SIZE)
    {
      return -EINVAL;
    }

  if (!sf57_sdio_status(dev))
    {
      return -ENODEV;
    }

  priv->writing = true;
  priv->data_pending = true;
  priv->nbytes = nbytes;
  putreg32(0, SF57_SD_DCR);
  putreg32(nbytes - 1, SF57_SD_DLR);
  dcr = SF57_SD_DCR_ENABLE | priv->wire_mode |
        ((priv->blocklen - 1u) << SF57_SD_DCR_BLOCK_SHIFT);

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  if (priv->nblocks > 1)
    {
      putreg32(dcr, SF57_SD_DCR);
      priv->error = sf57_dma_begin(priv, buffer);
      if (priv->error == OK)
        {
          putreg32(dcr | SF57_SD_DCR_START, SF57_SD_DCR);
        }

      return priv->error;
    }
#endif

  /* One sector fits entirely in the FIFO. */

  putreg32(dcr | SF57_SD_DCR_START, SF57_SD_DCR);
  clock_t start = clock_systime_ticks();
  for (size_t off = 0; off < nbytes; off += sizeof(uint32_t))
    {
      uint32_t status = getreg32(SF57_SD_SR);
      uint32_t value;
      if (status & SF57_SD_STATUS_ERROR)
        {
          priv->error = status & SF57_SD_DATA_TIMEOUT ? -ETIMEDOUT : -EIO;
          return priv->error;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(priv->wait_timeout))
        {
          priv->error = -ETIMEDOUT;
          return priv->error;
        }

      memcpy(&value, buffer + off, sizeof(value));
      putreg32(value, SF57_SD_FIFO);
    }

  return OK;
}

static int sf57_sdio_cancel(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  if (priv->dma != NULL || (priv->data_pending && !priv->writing))
    {
      sf57_dma_release(priv);
      if (sf57_sdio_status(dev))
        {
          sf57_sdio_recover(priv);
        }
    }
#endif
  putreg32(0, SF57_SD_DCR);
  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  priv->data_pending = false;
  priv->writing = false;
  priv->write_cmd = 0;
  priv->error = 0;
  return OK;
}

static int sf57_sdio_finish(FAR struct sf57_sdio_s *priv)
{
  clock_t start = clock_systime_ticks();

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  if (priv->nblocks > 1)
    {
      int ret = sf57_dma_wait(priv, start);
      int stop = sf57_dma_release(priv);

      if (ret < 0 || stop < 0)
        {
          syslog(LOG_ERR, SF57_SD_LOG "DMA error %d stop %d SR=%08lx\n",
                 ret, stop, (unsigned long)getreg32(SF57_SD_SR));
          return ret < 0 ? ret : stop;
        }
    }
#endif

  /* Wait for the card, even when DMA has emptied or filled the FIFO. */

  for (;;)
    {
      uint32_t status = getreg32(SF57_SD_SR);
      if (status & SF57_SD_STATUS_ERROR)
        {
          syslog(LOG_ERR, SF57_SD_LOG "data done error SR=%08lx FDLR=%08lx\n",
                 (unsigned long)status,
                 (unsigned long)getreg32(SF57_SD_FDLR));
          return status & SF57_SD_DATA_TIMEOUT ? -ETIMEDOUT : -EIO;
        }

      if (status & SF57_SD_DATA_DONE)
        {
          if (!sf57_sdio_status(&priv->dev))
            {
              return -ENODEV;
            }

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
          if (priv->nblocks > 1)
            {
              uint32_t blocks = getreg32(SF57_SD_DLR) >> 16;
              if (blocks != priv->nblocks)
                {
                  syslog(LOG_ERR, SF57_SD_LOG "short transfer %lu/%lu\n",
                         (unsigned long)blocks, (unsigned long)priv->nblocks);
                  return -EIO;
                }

              if (priv->writing)
                {
                  g_sd_stats.writes++;
                }
              else
                {
                  uintptr_t mem = (uintptr_t)g_sd_staging;
                  up_invalidate_dcache(mem, mem + priv->nbytes);
                  memcpy(priv->buffer, g_sd_staging, priv->nbytes);
                  g_sd_stats.reads++;
                }

              return OK;
            }
#endif
          if (!priv->writing)
            {
              for (size_t off = 0; off < priv->nbytes; off += sizeof(uint32_t))
                {
                  uint32_t word = getreg32(SF57_SD_FIFO);
                  size_t count = priv->nbytes - off;
                  if (count > sizeof(word)) count = sizeof(word);
                  memcpy(priv->buffer + off, &word, count);
                }
            }

          return OK;
        }

      if (clock_systime_ticks() - start >=
          MSEC2TICK(priv->wait_timeout))
        {
          syslog(LOG_ERR, SF57_SD_LOG "data timeout w=%u n=%u SR=%lx DCR=%lx "
                 "DLR=%lx FDLR=%lx DSR=%lx CLK=%lx\n", priv->writing,
                 (unsigned)priv->nbytes, (unsigned long)status,
                 (unsigned long)getreg32(SF57_SD_DCR),
                 (unsigned long)getreg32(SF57_SD_DLR),
                 (unsigned long)getreg32(SF57_SD_FDLR),
                 (unsigned long)getreg32(SF57_SD_DSR),
                 (unsigned long)getreg32(SF57_SD_CLKCR));
          return -ETIMEDOUT;
        }
    }
}

static sdio_eventset_t sf57_sdio_eventwait(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  if (!priv->data_pending)
    {
      return SDIOWAIT_ERROR;
    }

  if (priv->error == 0)
    {
      priv->error = sf57_sdio_finish(priv);
    }

  putreg32(0, SF57_SD_DCR);
  priv->writing = false;
  priv->data_pending = false;
  sf57_sdio_clear_status(SF57_SD_SR_ALL);

#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  if (priv->error < 0)
    {
      int error = priv->error;
      if (priv->nblocks > 1)
        {
          g_sd_stats.errors++;
          sf57_dma_release(priv);
        }

      /* Discard partial data before the next command, including a failed
       * 64-byte CMD6 status read. Preserve the original error and never
       * replay a write. Timeouts are handled below.
       */

      if (error != -ETIMEDOUT && sf57_sdio_status(dev))
        {
          sf57_sdio_recover(priv);
          priv->error = error;
        }
    }
#endif

  if (priv->error == -ETIMEDOUT)
    {
      sf57_sdio_timeout(priv);
    }

  if (priv->error < 0)
    {
      priv->pending_events = SDIOWAIT_ERROR |
        (priv->error == -ETIMEDOUT ? SDIOWAIT_TIMEOUT : 0);
    }
  else
    {
      priv->pending_events = SDIOWAIT_TRANSFERDONE;
    }

  return priv->pending_events & priv->wait_events;
}

static void sf57_sdio_callbackenable(FAR struct sdio_dev_s *dev,
                                     sdio_eventset_t eventset)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
  irqstate_t flags = enter_critical_section();
  priv->callback_events = eventset;
  leave_critical_section(flags);
#else
  (void)priv;
  (void)eventset;
#endif
}

#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
static int sf57_sdio_registercallback(FAR struct sdio_dev_s *dev,
                                      worker_t callback, FAR void *arg)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  irqstate_t flags = enter_critical_section();
  priv->callback = callback;
  priv->callback_arg = arg;
  priv->callback_events = 0;
  leave_critical_section(flags);
  return OK;
}
#endif

static void sf57_sdio_connect(void)
{
  static const uint8_t pins[] =
    {
      CONFIG_SF57_SDCARD_CLK_PIN,
      CONFIG_SF57_SDCARD_CMD_PIN,
      CONFIG_SF57_SDCARD_D0_PIN,
#ifdef CONFIG_SF57_BOARD_EPD
      50, 45, 46   /* DAT1, DAT2, DAT3 */
#endif
    };

  for (unsigned int i = 0; i < sizeof(pins) / sizeof(pins[0]); i++)
    {
      sf57_pad(pins[i], SF57_SD_FUNCTION, i == 0 ? 0 : SF57_PULLUP);
      sf57_pinmux_set_drive(pins[i], 8);
    }
}

#ifdef CONFIG_SF57_BOARD_EPD
static void sf57_sdio_disconnect(void)
{
  /* Avoid backfeeding an unpowered card through the SD bus. */

  for (unsigned pin = 45; pin <= 50; pin++)
    {
      sf57_pinmux_set_input(pin);
      sf57_pinmux_set_fixed(pin, 0, 0); /* No pull or digital input buffer. */
    }
}
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

unsigned int sf57_sdio_buswidth(void)
{
  irqstate_t flags = enter_critical_section();
  unsigned int width = g_sf57_sdio.wire_mode ? 4 : 1;
  leave_critical_section(flags);
  return width;
}

/* Invoked only by the serialized board detect worker, never in an ISR.
 * NuttX re-arms its one-shot callback when probe/removal has finished.
 */

void sf57_sdio_mediachange(struct sdio_dev_s *dev, bool present)
{
  struct sf57_sdio_s *priv = (struct sf57_sdio_s *)dev;
  sdio_eventset_t event = present ? SDIOMEDIA_INSERTED : SDIOMEDIA_EJECTED;
  worker_t callback = NULL;
  void *arg = NULL;
  irqstate_t flags;

  flags = enter_critical_section();
  if (priv->present == present)
    {
      leave_critical_section(flags);
      return;
    }

#ifdef CONFIG_SF57_BOARD_EPD
  if (present) sf57_sdio_connect();
#endif
  priv->present = present;
  if (priv->callback_events & event)
    {
      callback = priv->callback;
      arg = priv->callback_arg;
      priv->callback_events = 0;
    }

  leave_critical_section(flags);
  if (callback)
    {
      callback(arg);
    }

#ifdef CONFIG_SF57_BOARD_EPD
  if (!present) sf57_sdio_disconnect();
#endif
}

struct sdio_dev_s *sf57_sdio_initialize(int slotno)
{
  FAR struct sf57_sdio_s *priv = &g_sf57_sdio;
  FAR struct sdio_dev_s *dev = &priv->dev;

  if (slotno != 0)
    {
      return NULL;
    }

  memset(priv, 0, sizeof(*priv));
  memcpy(dev, &g_sf57_sdio_template, sizeof(*dev));
  nxmutex_init(&dev->mutex);
#if CONFIG_MMCSD_MULTIBLOCK_LIMIT > 1
  nxsem_init(&priv->dma_done, 0, 0);
#endif

  putreg32(SF57_SD_RCC_BIT, SF57_RCC_ESR2);
#ifdef CONFIG_SF57_BOARD_EPD
  sf57_sdio_disconnect();
#else
  sf57_sdio_connect();
#endif

  sf57_sdio_reset(dev);
  sf57_sdio_clock(dev, CLOCK_SDIO_DISABLED);
  priv->blocklen = 512;
  priv->nblocks = 1;
  priv->wait_timeout = SF57_SD_DATA_TIMEOUT_MS;
  return dev;
}

#endif /* CONFIG_SF57_SDCARD */
