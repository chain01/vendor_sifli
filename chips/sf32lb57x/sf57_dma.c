/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_dma.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 ****************************************************************************/

#include <nuttx/config.h>

#ifdef CONFIG_SF57_GPDMA

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/arch.h>
#include <nuttx/dma/dma.h>
#include <nuttx/irq.h>
#include <nuttx/mutex.h>
#include <nuttx/spinlock.h>
#ifdef CONFIG_SF57_UART_DMA
#  include <arch/chip/sf57_bus.h>
#endif

#include "arm_internal.h"
#include "sf57_regs.h"

#define SF57_DMAC_BASE 0x50081000u
#define SF57_DMAC_ISR (SF57_DMAC_BASE + 0x00u)
#define SF57_DMAC_IFCR (SF57_DMAC_BASE + 0x04u)
#define SF57_DMAC_CCR(channel) (SF57_DMAC_BASE + 0x08u + (channel)*0x14u)
#define SF57_DMAC_CNDTR(channel) (SF57_DMAC_BASE + 0x0cu + (channel)*0x14u)
#define SF57_DMAC_CPAR(channel) (SF57_DMAC_BASE + 0x10u + (channel)*0x14u)
#define SF57_DMAC_CM0AR(channel) (SF57_DMAC_BASE + 0x14u + (channel)*0x14u)
#define SF57_DMAC_CSR(channel) (SF57_DMAC_BASE + 0x18u + (channel)*0x14u)
#define SF57_DMAC_CSELR1 (SF57_DMAC_BASE + 0xa8u)
#define SF57_DMAC_CSELR2 (SF57_DMAC_BASE + 0xacu)
#define SF57_DMAC_CHANNELS 8u
#define SF57_DMAC_CHANNEL_FLAGS(channel) (0x0fu << ((channel)*4u))
#define SF57_DMAC_TC_FLAG(channel) (1u << ((channel)*4u + 1u))
#define SF57_DMAC_HT_FLAG(channel) (1u << ((channel)*4u + 2u))
#define SF57_DMAC_TE_FLAG(channel) (1u << ((channel)*4u + 3u))
#define SF57_DMAC_CCR_ENABLE (1u << 0)
#define SF57_DMAC_CCR_TCIE (1u << 1)
#define SF57_DMAC_CCR_HTIE (1u << 2)
#define SF57_DMAC_CCR_CIRC (1u << 5)
#define SF57_DMAC_CCR_TEIE (1u << 3)
#define SF57_DMAC_CCR_DIR (1u << 4)
#define SF57_DMAC_CCR_PINC (1u << 6)
#define SF57_DMAC_CCR_MINC (1u << 7)
#define SF57_DMAC_CCR_PSIZE_SHIFT 8u
#define SF57_DMAC_CCR_MSIZE_SHIFT 10u
#define SF57_DMAC_CCR_PRIORITY_SHIFT 12u
#define SF57_DMAC_CCR_MEM2MEM (1u << 14)
#define SF57_DMAC_CSR_BUS_ERROR (1u << 20)
#define SF57_DMAC_CSR_CONFIG_ERROR (1u << 21)
#define SF57_DMAC_MAX_ITEMS 0x000fffffu
#define SF57_DMAC_STOP_LIMIT 100000u
#define SF57_DMAC_RCC_CLOCK 1u

struct sf57_dma_channel_s {
  struct dma_chan_s chan;
  mutex_t mutex;
  struct dma_config_s config;
  dma_callback_t callback;
  FAR void *callback_arg;
  size_t transfer_size;
  unsigned int index;
  bool configured;
  bool active;
  bool available;
  bool cyclic;
  bool second_half;
};

struct sf57_dma_s {
  struct dma_dev_s dev;
  struct sf57_dma_channel_s channel[SF57_DMAC_CHANNELS];
};

static struct sf57_dma_s g_sf57_dma;
static bool g_sf57_dma_initialized;

static int sf57_dma_config(FAR struct dma_chan_s *chan,
                           FAR const struct dma_config_s *config);
static int sf57_dma_start(FAR struct dma_chan_s *chan, dma_callback_t callback,
                          FAR void *arg, uintptr_t dst, uintptr_t src,
                          size_t len);
static int sf57_dma_start_cyclic(FAR struct dma_chan_s *chan,
                                 dma_callback_t callback, FAR void *arg,
                                 uintptr_t dst, uintptr_t src, size_t len,
                                 size_t period_len);
static int sf57_dma_stop(FAR struct dma_chan_s *chan);
static int sf57_dma_unsupported(FAR struct dma_chan_s *chan);
static size_t sf57_dma_residual(FAR struct dma_chan_s *chan);
static FAR struct dma_chan_s *sf57_dma_get_chan(FAR struct dma_dev_s *dev,
                                                unsigned int ident);
static void sf57_dma_put_chan(FAR struct dma_dev_s *dev,
                              FAR struct dma_chan_s *chan);

#ifdef CONFIG_DMA_LINK
static int sf57_dma_start_link(FAR struct dma_chan_s *chan,
                                dma_callback_t callback, FAR void *arg,
                                unsigned int work_mode,
                                FAR struct dma_link_config_s *config)
{
  return -ENOTSUP;
}
#endif

static const struct dma_ops_s g_sf57_dma_ops = {
    .config = sf57_dma_config,
    .start = sf57_dma_start,
    .start_cyclic = sf57_dma_start_cyclic,
#ifdef CONFIG_DMA_LINK
    .start_link = sf57_dma_start_link,
#endif
    .stop = sf57_dma_stop,
    .pause = sf57_dma_unsupported,
    .resume = sf57_dma_unsupported,
    .residual = sf57_dma_residual,
};

FAR struct dma_dev_s *sf57_dma_get_device(void) { return &g_sf57_dma.dev; }

static int sf57_dma_irq(int irq, FAR void *context, FAR void *arg) {
  FAR struct sf57_dma_channel_s *channel = (FAR struct sf57_dma_channel_s *)arg;
  uint32_t flags = SF57_DMAC_CHANNEL_FLAGS(channel->index);
  uint32_t status = getreg32(SF57_DMAC_ISR);
  uint32_t channel_status = getreg32(SF57_DMAC_CSR(channel->index));
  dma_callback_t callback = channel->callback;
  FAR void *callback_arg = channel->callback_arg;
  ssize_t result;

  (void)irq;
  (void)context;

  uint32_t half = SF57_DMAC_HT_FLAG(channel->index);
  uint32_t full = SF57_DMAC_TC_FLAG(channel->index);
  uint32_t error = SF57_DMAC_TE_FLAG(channel->index);

  if (!(status & (full | error | (channel->cyclic ? half : 0))))
    {
      return OK;
    }

  /* Half and full interrupts alternate in circular mode. A coalesced
   * pair means that DMA has already wrapped over a period. Report the
   * loss instead of returning a buffer currently owned by hardware.
   */

  if (channel->cyclic && channel->active &&
      (status & (half | full | error)) ==
      (channel->second_half ? full : half) &&
      !(channel_status & (SF57_DMAC_CSR_BUS_ERROR |
                          SF57_DMAC_CSR_CONFIG_ERROR)))
    {
      putreg32(status & (half | full), SF57_DMAC_IFCR);
      channel->second_half = !channel->second_half;
      callback(&channel->chan, callback_arg, channel->transfer_size / 2);
      return OK;
    }

  putreg32(flags, SF57_DMAC_IFCR);
  modifyreg32(SF57_DMAC_CCR(channel->index), SF57_DMAC_CCR_ENABLE, 0);
  channel->active = false;
  channel->callback = NULL;
  channel->callback_arg = NULL;

  if (channel->cyclic || (status & SF57_DMAC_TE_FLAG(channel->index)) != 0 ||
      (channel_status &
       (SF57_DMAC_CSR_BUS_ERROR | SF57_DMAC_CSR_CONFIG_ERROR)) != 0) {
    result = -EIO;
  } else if ((status & SF57_DMAC_TC_FLAG(channel->index)) != 0) {
    result = (ssize_t)channel->transfer_size;
  } else {
    result = -EIO;
  }

  if (callback != NULL) {
    callback(&channel->chan, callback_arg, result);
  }

  return OK;
}

static int sf57_dma_config(FAR struct dma_chan_s *chan,
                           FAR const struct dma_config_s *config) {
  FAR struct sf57_dma_channel_s *channel =
      (FAR struct sf57_dma_channel_s *)chan;
  unsigned int width;

  if (config == NULL || channel->active) {
    return -EINVAL;
  }

  if (config->timeout != 0 || config->option != 0) {
    return -ENOTSUP;
  }

  if (config->direction != DMA_MEM_TO_MEM &&
      config->direction != DMA_MEM_TO_DEV &&
      config->direction != DMA_DEV_TO_MEM) {
    return -ENOTSUP;
  }

  if (config->src_width != config->dst_width ||
      (config->src_width != 1 && config->src_width != 2 &&
       config->src_width != 4)) {
    return -EINVAL;
  }

  width = config->src_width;
  if ((config->src_step != 0 && config->src_step != (int)width) ||
      (config->dst_step != 0 && config->dst_step != (int)width)) {
    return -ENOTSUP;
  }

  if (config->priority > 3 || config->src_drq > 0x7f ||
      config->dst_drq > 0x7f) {
    return -EINVAL;
  }

  memcpy(&channel->config, config, sizeof(*config));
  channel->configured = true;
  return OK;
}

static int sf57_dma_arm(FAR struct dma_chan_s *chan, dma_callback_t callback,
                        FAR void *arg, uintptr_t dst, uintptr_t src,
                        size_t len, bool cyclic) {
  FAR struct sf57_dma_channel_s *channel =
      (FAR struct sf57_dma_channel_s *)chan;
  FAR const struct dma_config_s *config = &channel->config;
  unsigned int index = channel->index;
  unsigned int width;
  unsigned int request;
  uintptr_t peripheral;
  uintptr_t memory;
  irqstate_t flags;
  uint32_t ccr;
  uintptr_t cselr;
  unsigned int cselr_shift;
  if (!channel->configured || channel->active || callback == NULL || src == 0 ||
      dst == 0 || len == 0) {
    return -EINVAL;
  }

  width = config->src_width;
  if (cyclic && (config->direction == DMA_MEM_TO_MEM ||
                 len % (2u * width) != 0)) {
    return -EINVAL;
  }

  if ((src & (width - 1u)) != 0 || (dst & (width - 1u)) != 0 ||
      len % width != 0 || len / width > SF57_DMAC_MAX_ITEMS) {
    return -EINVAL;
  }

  ccr = SF57_DMAC_CCR_TCIE | SF57_DMAC_CCR_TEIE |
        (config->priority << SF57_DMAC_CCR_PRIORITY_SHIFT) |
        ((width == 4   ? 2u
          : width == 2 ? 1u
                       : 0u)
         << SF57_DMAC_CCR_PSIZE_SHIFT) |
        ((width == 4   ? 2u
          : width == 2 ? 1u
                       : 0u)
         << SF57_DMAC_CCR_MSIZE_SHIFT);

  if (cyclic) {
    ccr |= SF57_DMAC_CCR_HTIE | SF57_DMAC_CCR_CIRC;
  }

  if (config->direction == DMA_MEM_TO_MEM) {
    peripheral = src;
    memory = dst;
    ccr |= SF57_DMAC_CCR_MEM2MEM;
    if (config->src_step != 0) {
      ccr |= SF57_DMAC_CCR_PINC;
    }

    if (config->dst_step != 0) {
      ccr |= SF57_DMAC_CCR_MINC;
    }

    request = 0;
  } else if (config->direction == DMA_MEM_TO_DEV) {
    peripheral = dst;
    memory = src;
    ccr |= SF57_DMAC_CCR_DIR;
    if (config->dst_step != 0) {
      ccr |= SF57_DMAC_CCR_PINC;
    }

    if (config->src_step != 0) {
      ccr |= SF57_DMAC_CCR_MINC;
    }

    request = config->dst_drq;
  } else {
    peripheral = src;
    memory = dst;
    if (config->src_step != 0) {
      ccr |= SF57_DMAC_CCR_PINC;
    }

    if (config->dst_step != 0) {
      ccr |= SF57_DMAC_CCR_MINC;
    }

    request = config->src_drq;
  }

  cselr = index < 4 ? SF57_DMAC_CSELR1 : SF57_DMAC_CSELR2;
  cselr_shift = (index & 3u) * 8u;
  flags = enter_critical_section();
  if ((getreg32(SF57_DMAC_CCR(index)) & SF57_DMAC_CCR_ENABLE) != 0)
    {
      leave_critical_section(flags);
      return -EBUSY;
    }

  modifyreg32(cselr, 0x7fu << cselr_shift, request << cselr_shift);

  putreg32(SF57_DMAC_CHANNEL_FLAGS(index), SF57_DMAC_IFCR);
  putreg32((uint32_t)(len / width), SF57_DMAC_CNDTR(index));
  putreg32((uint32_t)peripheral, SF57_DMAC_CPAR(index));
  putreg32((uint32_t)memory, SF57_DMAC_CM0AR(index));

  channel->transfer_size = len;
  channel->cyclic = cyclic;
  channel->second_half = false;
  channel->callback = callback;
  channel->callback_arg = arg;
  channel->active = true;
  __asm__ volatile("dsb sy" ::: "memory");
  putreg32(ccr | SF57_DMAC_CCR_ENABLE, SF57_DMAC_CCR(index));
  leave_critical_section(flags);

  return OK;
}

static int sf57_dma_start(FAR struct dma_chan_s *chan, dma_callback_t callback,
                          FAR void *arg, uintptr_t dst, uintptr_t src,
                          size_t len) {
  return sf57_dma_arm(chan, callback, arg, dst, src, len, false);
}

static int sf57_dma_start_cyclic(FAR struct dma_chan_s *chan,
                                 dma_callback_t callback, FAR void *arg,
                                 uintptr_t dst, uintptr_t src, size_t len,
                                 size_t period_len) {
  if (period_len == 0 || len < period_len || len - period_len != period_len) {
    return -ENOTSUP;
  }

  return sf57_dma_arm(chan, callback, arg, dst, src, len, true);
}

static int sf57_dma_stop(FAR struct dma_chan_s *chan) {
  FAR struct sf57_dma_channel_s *channel =
      (FAR struct sf57_dma_channel_s *)chan;
  irqstate_t flags;
  uint32_t value;
  unsigned int retry = SF57_DMAC_STOP_LIMIT;

  /* The caller may release the callback argument after stopping. */

  flags = enter_critical_section();
  channel->callback = NULL;
  channel->callback_arg = NULL;
  putreg32(0, SF57_DMAC_CCR(channel->index));
  do {
    value = getreg32(SF57_DMAC_CCR(channel->index));
  } while ((value & SF57_DMAC_CCR_ENABLE) != 0 && --retry > 0);

  putreg32(SF57_DMAC_CHANNEL_FLAGS(channel->index), SF57_DMAC_IFCR);
  channel->active = false;
  leave_critical_section(flags);
  return retry == 0 ? -ETIMEDOUT : OK;
}

static int sf57_dma_unsupported(FAR struct dma_chan_s *chan)
{
  return -ENOTSUP;
}

static size_t sf57_dma_residual(FAR struct dma_chan_s *chan) {
  FAR struct sf57_dma_channel_s *channel =
      (FAR struct sf57_dma_channel_s *)chan;

  if (!channel->active) {
    return 0;
  }

  return (size_t)getreg32(SF57_DMAC_CNDTR(channel->index)) *
         channel->config.src_width;
}

static FAR struct dma_chan_s *sf57_dma_get_chan(FAR struct dma_dev_s *dev,
                                                unsigned int ident) {
  FAR struct sf57_dma_channel_s *channel;
  int ret;

  if (dev != &g_sf57_dma.dev || ident >= SF57_DMAC_CHANNELS) {
    return NULL;
  }

  channel = &g_sf57_dma.channel[ident];
  if (!channel->available)
    {
      return NULL;
    }

  ret = nxmutex_lock(&channel->mutex);
  if (ret < 0) {
    return NULL;
  }

  return &channel->chan;
}

#ifdef CONFIG_SF57_UART_DMA
/* A synchronous UART ioctl must not block indefinitely behind other
 * users (e.g. SPI1). Release through the normal DMA_PUT_CHAN path.
 */

struct dma_chan_s *sf57_dma_try_get(unsigned int index)
{
  if (index >= SF57_DMAC_CHANNELS || !g_sf57_dma.channel[index].available)
    {
      return NULL;
    }

  struct sf57_dma_channel_s *channel = &g_sf57_dma.channel[index];
  return nxmutex_trylock(&channel->mutex) == OK ? &channel->chan : NULL;
}
#endif

static void sf57_dma_put_chan(FAR struct dma_dev_s *dev,
                              FAR struct dma_chan_s *chan) {
  uintptr_t address = (uintptr_t)chan;
  uintptr_t first = (uintptr_t)&g_sf57_dma.channel[0];
  uintptr_t end = (uintptr_t)&g_sf57_dma.channel[SF57_DMAC_CHANNELS];

  if (dev == &g_sf57_dma.dev && address >= first && address < end) {
    FAR struct sf57_dma_channel_s *channel =
        (FAR struct sf57_dma_channel_s *)chan;
    if (channel->active)
      {
        sf57_dma_stop(chan);
      }

    channel->configured = false;
    nxmutex_unlock(&channel->mutex);
  }
}

void sf57_dma_initialize(void) {
  if (g_sf57_dma_initialized) {
    return;
  }

  memset(&g_sf57_dma, 0, sizeof(g_sf57_dma));
  g_sf57_dma.dev.get_chan = sf57_dma_get_chan;
  g_sf57_dma.dev.put_chan = sf57_dma_put_chan;
  putreg32(SF57_DMAC_RCC_CLOCK, SF57_RCC_ESR1);

  for (unsigned int channel = 0; channel < SF57_DMAC_CHANNELS; channel++) {
    FAR struct sf57_dma_channel_s *priv = &g_sf57_dma.channel[channel];
    int irq = 16 + 50 + channel;

    priv->chan.ops = &g_sf57_dma_ops;
    priv->index = channel;
    nxmutex_init(&priv->mutex);
    putreg32(0, SF57_DMAC_CCR(channel));
    putreg32(SF57_DMAC_CHANNEL_FLAGS(channel), SF57_DMAC_IFCR);
    if (irq_attach(irq, sf57_dma_irq, priv) == OK)
      {
        priv->available = true;
        up_enable_irq(irq);
      }
  }

  g_sf57_dma_initialized = true;
}

void arm_dma_initialize(void) { sf57_dma_initialize(); }
#endif /* CONFIG_SF57_GPDMA */
