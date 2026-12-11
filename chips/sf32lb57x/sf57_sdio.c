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
#include <nuttx/clock.h>
#include <nuttx/mutex.h>
#include <nuttx/sdio.h>
#include <arch/chip/perf.h>
#if defined(CONFIG_SCHED_WORKQUEUE) && defined(CONFIG_SCHED_HPWORK)
#  include <nuttx/wqueue.h>
#endif

#include "sf57_iochip.h"

#ifdef CONFIG_SF57_SDCARD

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF57_SD_RCC_ESR2        0x50000014u
#define SF57_SD_RCC_SDMMC1      (1u << 4)
#define SF57_SD_BASE            0x50045000u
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
#define SF57_SD_CDR             (SF57_SD_BASE + 0x3cu)
#define SF57_SD_BLR             (SF57_SD_BASE + 0x4cu)
#define SF57_SD_FDLR            (SF57_SD_BASE + 0x50u)
#define SF57_SD_FDLR_VALID_EN   (1u << 12)
#define SF57_SD_FIFO            (SF57_SD_BASE + 0x200u)
#define SF57_SD_RCC_HZ          48000000u
#define SF57_SD_SR_ALL          0x3ffffu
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
#define SF57_SD_DCR_START       (1u << 0)
#define SF57_SD_DCR_ENABLE      (1u << 8)
#define SF57_SD_DCR_READ        (1u << 9)
#define SF57_SD_DCR_BLOCK_SHIFT 16
#define SF57_SD_CLK_STOP        (1u << 0)
#define SF57_SD_CLK_VOID_FIFO   (1u << 1)
#define SF57_SD_CDR_CMD_OPEN    (1u << 5)
#define SF57_SD_CMD_TIMEOUT_MS  250u
#define SF57_SD_DATA_TIMEOUT_MS 1000u
#define SF57_SD_MAX_TRANSFER    512u

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sf57_sdio_s
{
  struct sdio_dev_s dev;
  uint32_t blocklen;
  uint32_t nblocks;
  uint32_t response_status;
  uint32_t wait_timeout;
  FAR uint8_t *buffer;
  size_t nbytes;
  sdio_eventset_t wait_events;
  sdio_eventset_t pending_events;
  int error;
  bool data_pending;
  bool card_selected;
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

static void sf57_sdio_clear_status(uint32_t status)
{
  putreg32(status, SF57_SD_SR);
}

static void sf57_sdio_reset(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  putreg32(0, SF57_SD_DCR);
  putreg32(0, SF57_SD_IER);
  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  priv->data_pending = false;
  priv->error = 0;
  priv->card_selected = false;
}

static sdio_capset_t sf57_sdio_capabilities(FAR struct sdio_dev_s *dev)
{
  (void)dev;
  return SDIO_CAPS_1BIT_ONLY;
}

static sdio_statset_t sf57_sdio_status(FAR struct sdio_dev_s *dev)
{
  (void)dev;
  return SDIO_STATUS_PRESENT;
}

static void sf57_sdio_widebus(FAR struct sdio_dev_s *dev, bool enable)
{
  (void)dev;
  (void)enable;
}

static void sf57_sdio_clock(FAR struct sdio_dev_s *dev,
                            enum sdio_clock_e rate)
{
  uint32_t source_hz;
  uint32_t hz;
  uint32_t divider;
  uint32_t value;

  (void)dev;
  if (rate == CLOCK_SDIO_DISABLED)
    {
      modifyreg32(SF57_SD_CLKCR, 0, SF57_SD_CLK_STOP);
      return;
    }

  source_hz = sf57_hclk_hz();
  hz = rate == CLOCK_IDMODE ? 400000u : 25000000u;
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

  if (transfer != MMCSD_NODATAXFR && transfer != MMCSD_RDDATAXFR)
    {
      return -EROFS;
    }

  if (transfer == MMCSD_RDDATAXFR && !priv->data_pending)
    {
      return -EINVAL;
    }

  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  modifyreg32(SF57_SD_CDR, SF57_SD_CDR_CMD_OPEN,
              (cmd & MMCSD_OPENDRAIN) != 0 ?
              SF57_SD_CDR_CMD_OPEN : 0);
  putreg32(arg, SF57_SD_CAR);

  ccr = SF57_SD_CMD_START | SF57_SD_CMD_TX_ENABLE |
        (((cmd & MMCSD_CMDIDX_MASK) >> MMCSD_CMDIDX_SHIFT) <<
         SF57_SD_CMD_INDEX_SHIFT);
  if (response == MMCSD_R2_RESPONSE)
    {
      ccr |= SF57_SD_CMD_LONG;
    }
  else if (response != MMCSD_NO_RESPONSE)
    {
      ccr |= SF57_SD_CMD_RESPONSE;
    }

  priv->error = 0;
  if (transfer == MMCSD_RDDATAXFR)
    {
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
  uint32_t complete = response == MMCSD_NO_RESPONSE ?
                      SF57_SD_CMD_SENT : SF57_SD_CMD_DONE;
  clock_t start = clock_systime_ticks();

  while (clock_systime_ticks() - start <
         MSEC2TICK(SF57_SD_CMD_TIMEOUT_MS))
    {
      uint32_t status = getreg32(SF57_SD_SR);

      if (status & SF57_SD_CMD_TIMEOUT)
        {
          syslog(LOG_ERR, "SF57 SD1 CMD%u timeout SR=%08lx\n",
                 (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
                 (unsigned long)status);
          priv->error = -ETIMEDOUT;
          return priv->error;
        }

      if (response != MMCSD_R3_RESPONSE &&
          response != MMCSD_R4_RESPONSE &&
          (status & SF57_SD_CMD_CRC_ERROR))
        {
          syslog(LOG_ERR, "SF57 SD1 CMD%u CRC error SR=%08lx\n",
                 (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
                 (unsigned long)status);
          priv->error = -EIO;
          return priv->error;
        }

      if (status & complete)
        {
          priv->response_status = status;
          sf57_sdio_clear_status(status);
          if ((cmd & MMCSD_CMDIDX_MASK) == MMCSD_CMDIDX7)
            {
              priv->card_selected = true;
            }

          return OK;
        }
    }

  syslog(LOG_ERR, "SF57 SD1 CMD%u wait timeout SR=%08lx RIR=%08lx\n",
         (unsigned int)(cmd & MMCSD_CMDIDX_MASK),
         (unsigned long)getreg32(SF57_SD_SR),
         (unsigned long)getreg32(SF57_SD_RIR));
  priv->error = -ETIMEDOUT;
  return priv->error;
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
      (getreg32(SF57_SD_RIR) & 0x3fu) !=
      ((cmd & MMCSD_CMDIDX_MASK) >> MMCSD_CMDIDX_SHIFT))
    {
      syslog(LOG_ERR, "SF57 SD1 response index mismatch CMD%u RIR=%08lx\n",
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

  response[0] = getreg32(SF57_SD_RAR1);
  response[1] = getreg32(SF57_SD_RAR2);
  response[2] = getreg32(SF57_SD_RAR3);
  response[3] = getreg32(SF57_SD_RAR4);
  return OK;
}

static int sf57_sdio_recvsetup(FAR struct sdio_dev_s *dev,
                               FAR uint8_t *buffer, size_t nbytes)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;
  uint32_t blocklen = priv->blocklen == 0 ?
                      (uint32_t)nbytes : priv->blocklen;
  uint32_t nblocks = priv->nblocks == 0 ? 1 : priv->nblocks;

  if (!buffer || nbytes == 0 || nbytes > SF57_SD_MAX_TRANSFER ||
      blocklen == 0 || nblocks == 0 || nbytes != blocklen * nblocks)
    {
      return -EINVAL;
    }

  priv->buffer = buffer;
  priv->nbytes = nbytes;
  priv->error = 0;
  putreg32(SF57_SD_DCR_ENABLE | SF57_SD_DCR_READ |
           ((blocklen - 1u) << SF57_SD_DCR_BLOCK_SHIFT), SF57_SD_DCR);
  putreg32((uint32_t)(nbytes - 1u), SF57_SD_DLR);
  priv->data_pending = true;
  return OK;
}

static int sf57_sdio_sendsetup(FAR struct sdio_dev_s *dev,
                               FAR const uint8_t *buffer, size_t nbytes)
{
  (void)dev;
  (void)buffer;
  (void)nbytes;
  return -EROFS;
}

static int sf57_sdio_cancel(FAR struct sdio_dev_s *dev)
{
  FAR struct sf57_sdio_s *priv = (FAR struct sf57_sdio_s *)dev;

  putreg32(0, SF57_SD_DCR);
  sf57_sdio_clear_status(SF57_SD_SR_ALL);
  priv->data_pending = false;
  priv->error = 0;
  return OK;
}

static int sf57_sdio_read_block(FAR struct sf57_sdio_s *priv)
{
  size_t offset = 0;
  clock_t start = clock_systime_ticks();

  while (offset < priv->nbytes)
    {
      uint32_t available = getreg32(SF57_SD_FDLR) & 0x3ffu;

      if (available != 0)
        {
          uint32_t value = getreg32(SF57_SD_FIFO);
          size_t count = priv->nbytes - offset;
          if (count > sizeof(value))
            {
              count = sizeof(value);
            }

          for (size_t byte = 0; byte < count; byte++)
            {
              priv->buffer[offset + byte] = (uint8_t)(value >> (byte * 8));
            }

          offset += count;
          continue;
        }

      uint32_t status = getreg32(SF57_SD_SR);
      if (status & SF57_SD_STATUS_ERROR)
        {
          return status & SF57_SD_DATA_TIMEOUT ?
                 -ETIMEDOUT : -EIO;
        }

      if (clock_systime_ticks() - start >=
          MSEC2TICK(SF57_SD_DATA_TIMEOUT_MS))
        {
          return -ETIMEDOUT;
        }
    }

  for (;;)
    {
      uint32_t status = getreg32(SF57_SD_SR);
      if (status & SF57_SD_STATUS_ERROR)
        {
          syslog(LOG_ERR, "SF57 SD1 data done error SR=%08lx FDLR=%08lx\n",
                 (unsigned long)status,
                 (unsigned long)getreg32(SF57_SD_FDLR));
          return status & SF57_SD_DATA_TIMEOUT ? -ETIMEDOUT : -EIO;
        }

      if (status & SF57_SD_DATA_DONE)
        {
          return OK;
        }

      if (clock_systime_ticks() - start >=
          MSEC2TICK(SF57_SD_DATA_TIMEOUT_MS))
        {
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

  priv->error = sf57_sdio_read_block(priv);
  priv->data_pending = false;
  sf57_sdio_clear_status(SF57_SD_SR_ALL);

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
  priv->callback_events = eventset;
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

  priv->callback = callback;
  priv->callback_arg = arg;
  priv->callback_events = 0;
  return OK;
}
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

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

  putreg32(SF57_SD_RCC_SDMMC1, SF57_SD_RCC_ESR2);
  sf57_pad(CONFIG_SF57_SDCARD_CLK_PIN, 2u, SF57_PULLDOWN);
  sf57_pad(CONFIG_SF57_SDCARD_CMD_PIN, 2u, SF57_PULLUP);
  sf57_pad(CONFIG_SF57_SDCARD_D0_PIN, 2u, SF57_PULLUP);

  putreg32(0, SF57_SD_DCR);
  modifyreg32(SF57_SD_CDR, 1u << 1, 0);
  putreg32(SF57_SD_FDLR_VALID_EN, SF57_SD_FDLR);
  putreg32(SF57_SD_SR_ALL, SF57_SD_SR);
  putreg32(0, SF57_SD_IER);
  putreg32(10000000u, SF57_SD_TOR);
  putreg32(SF57_SD_CLK_VOID_FIFO | SF57_SD_CLK_STOP, SF57_SD_CLKCR);
  priv->blocklen = 512;
  priv->nblocks = 1;
  priv->wait_timeout = SF57_SD_DATA_TIMEOUT_MS;
  sf57_sdio_clock(dev, CLOCK_IDMODE);
  return dev;
}

#endif /* CONFIG_SF57_SDCARD */
