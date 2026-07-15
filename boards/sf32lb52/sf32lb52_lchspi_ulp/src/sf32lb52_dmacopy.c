/****************************************************************************
 * DMA2 copy backend.  Dynamic channel allocation is provided by the SiFli
 * HAL; this adapter supplies the NuttX IRQ dispatch that the SDK vector table
 * normally provides.
 ****************************************************************************/

#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/semaphore.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bf0_hal.h"
#include "bf0_hal_ext_dma.h"
#include "irq.h"
#include "sf32lb52_dmacopy.h"

#define SF32LB52_DMACOPY_IRQ_FIRST (DMAC2_CH1_IRQn + NVIC_IRQ_FIRST)
#define SF32LB52_DMACOPY_IRQ_LAST  (DMAC2_CH8_IRQn + NVIC_IRQ_FIRST)
#define SF32LB52_EXTDMA_IRQ        (EXTDMA_IRQn + NVIC_IRQ_FIRST)
#define SF32LB52_DMACOPY_USE_EXTDMA 1

struct sf32lb52_dmacopy_context_s
{
  DMA_HandleTypeDef dma;
  EXT_DMA_HandleTypeDef extdma;
  sem_t done;
  struct sf32lb52_dmacopy_job_s job;
  volatile bool initialized;
  volatile bool active;
  volatile bool extdma_active;
  volatile int result;
  uint16_t row;
};

static struct sf32lb52_dmacopy_context_s g_dmacopy =
{
  .done = SEM_INITIALIZER(0),
};

static void sf32lb52_dmacopy_finish(int result)
{
  g_dmacopy.result = result;
  g_dmacopy.active = false;
  nxsem_post(&g_dmacopy.done);
}

static int sf32lb52_dmacopy_start_row(void)
{
  FAR const uint8_t *src = g_dmacopy.job.src +
                           (size_t)g_dmacopy.row * g_dmacopy.job.src_stride;
  FAR uint8_t *dst = g_dmacopy.job.dst +
                     (size_t)g_dmacopy.row * g_dmacopy.job.dst_stride;
  size_t bytes = g_dmacopy.job.row_bytes;
  uint32_t unit;
  HAL_StatusTypeDef status;

  if ((((uintptr_t)src | (uintptr_t)dst | bytes) & 3) == 0)
    {
      g_dmacopy.dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
      g_dmacopy.dma.Init.MemDataAlignment = DMA_MDATAALIGN_WORD;
      unit = 4;
    }
  else if ((((uintptr_t)src | (uintptr_t)dst | bytes) & 1) == 0)
    {
      g_dmacopy.dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD;
      g_dmacopy.dma.Init.MemDataAlignment = DMA_MDATAALIGN_HALFWORD;
      unit = 2;
    }
  else
    {
      g_dmacopy.dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
      g_dmacopy.dma.Init.MemDataAlignment = DMA_MDATAALIGN_BYTE;
      unit = 1;
    }

  /* Dynamic HAL only reconfigures a retained handle when the channel owner
   * changes.  Re-initialize every row so that an odd-width source row cannot
   * inherit the preceding row's transfer unit.
   */

  if (HAL_DMA_Init(&g_dmacopy.dma) != HAL_OK)
    {
      return -EIO;
    }

  /* Transfer cache ownership only for active bytes.  In particular, do not
   * flush the destination stride gap: line-valid can permit LCDC to read that
   * unrelated part of the retained framebuffer concurrently.
   */

  up_clean_dcache((uintptr_t)src, (uintptr_t)src + bytes);
  up_flush_dcache((uintptr_t)dst, (uintptr_t)dst + bytes);

  status = HAL_DMA_Start_IT(&g_dmacopy.dma, (uint32_t)(uintptr_t)src,
                            (uint32_t)(uintptr_t)dst,
                            bytes / unit);
  return status == HAL_OK ? OK : -EIO;
}

static void sf32lb52_dmacopy_complete(DMA_HandleTypeDef *dma)
{
  int ret;

  (void)dma;
  g_dmacopy.row++;
  if (g_dmacopy.row == g_dmacopy.job.rows)
    {
      sf32lb52_dmacopy_finish(OK);
      return;
    }

  ret = sf32lb52_dmacopy_start_row();
  if (ret < 0)
    {
      sf32lb52_dmacopy_finish(ret);
    }
}

static void sf32lb52_dmacopy_error(DMA_HandleTypeDef *dma)
{
  (void)dma;
  sf32lb52_dmacopy_finish(-EIO);
}

static void sf32lb52_extdma_complete(EXT_DMA_HandleTypeDef *dma)
{
  (void)dma;
  g_dmacopy.extdma_active = false;
  sf32lb52_dmacopy_finish(OK);
}

static void sf32lb52_extdma_error(EXT_DMA_HandleTypeDef *dma)
{
  (void)dma;
  g_dmacopy.extdma_active = false;
  sf32lb52_dmacopy_finish(-EIO);
}

static int sf32lb52_dmacopy_interrupt(int irq, void *context, void *arg)
{
  int active_irq;

  (void)context;
  (void)arg;
  if (!g_dmacopy.active)
    {
      return OK;
    }

  active_irq = DMAC2_CH1_IRQn + NVIC_IRQ_FIRST +
               (int)(g_dmacopy.dma.ChannelIndex >> 2);
  if (irq == active_irq)
    {
      HAL_DMA_IRQHandler(&g_dmacopy.dma);
    }

  return OK;
}

static int sf32lb52_extdma_interrupt(int irq, void *context, void *arg)
{
  (void)irq;
  (void)context;
  (void)arg;

  if (g_dmacopy.extdma_active)
    {
      HAL_EXT_DMA_IRQHandler(&g_dmacopy.extdma);
    }

  return OK;
}

int sf32lb52_dmacopy_initialize(void)
{
  int irq;
  int ret;
  HAL_StatusTypeDef status;

  if (g_dmacopy.initialized)
    {
      return OK;
    }

  memset(&g_dmacopy.dma, 0, sizeof(g_dmacopy.dma));
  g_dmacopy.dma.Instance = DMA2_Channel1; /* Dynamic allocator pool anchor. */
  g_dmacopy.dma.Init.Request = DMA_REQUEST_0;
  g_dmacopy.dma.Init.Direction = DMA_MEMORY_TO_MEMORY;
  g_dmacopy.dma.Init.PeriphInc = DMA_PINC_ENABLE;
  g_dmacopy.dma.Init.MemInc = DMA_MINC_ENABLE;
  g_dmacopy.dma.Init.Mode = DMA_NORMAL;
  g_dmacopy.dma.Init.Priority = DMA_PRIORITY_HIGH;
  g_dmacopy.dma.Init.BurstSize = 0;
  g_dmacopy.dma.Init.IrqPrio = 2;
  status = HAL_DMA_Init(&g_dmacopy.dma);
  if (status != HAL_OK)
    {
      return -EIO;
    }

  g_dmacopy.dma.XferCpltCallback = sf32lb52_dmacopy_complete;
  g_dmacopy.dma.XferErrorCallback = sf32lb52_dmacopy_error;

  memset(&g_dmacopy.extdma, 0, sizeof(g_dmacopy.extdma));
  g_dmacopy.extdma.Init.SrcInc = HAL_EXT_DMA_SRC_INC |
                                 HAL_EXT_DMA_SRC_BURST16;
  g_dmacopy.extdma.Init.DstInc = HAL_EXT_DMA_DST_INC |
                                 HAL_EXT_DMA_DST_BURST16;
  g_dmacopy.extdma.Init.cmpr_en = false;
  status = HAL_EXT_DMA_Init(&g_dmacopy.extdma);
  if (status != HAL_OK)
    {
      return -EIO;
    }

  g_dmacopy.extdma.XferCpltCallback = sf32lb52_extdma_complete;
  g_dmacopy.extdma.XferErrorCallback = sf32lb52_extdma_error;

  ret = irq_attach(SF32LB52_EXTDMA_IRQ, sf32lb52_extdma_interrupt, NULL);
  if (ret < 0)
    {
      return ret;
    }

  up_enable_irq(SF32LB52_EXTDMA_IRQ);

  /* The HAL may allocate any DMA2 channel.  This board has no DMA2 client
   * registered by UART/SPI/I2C, so install one dispatcher for the whole pool.
   * Do not replace these handlers on a board that assigns DMA2 to another
   * lower-half; that board needs a shared DMA dispatcher instead.
   */

  for (irq = SF32LB52_DMACOPY_IRQ_FIRST;
       irq <= SF32LB52_DMACOPY_IRQ_LAST; irq++)
    {
      ret = irq_attach(irq, sf32lb52_dmacopy_interrupt, NULL);
      if (ret < 0)
        {
          while (--irq >= SF32LB52_DMACOPY_IRQ_FIRST)
            {
              up_disable_irq(irq);
              irq_detach(irq);
            }

          return ret;
        }

      up_enable_irq(irq);
    }

  g_dmacopy.initialized = true;
  return OK;
}

static int sf32lb52_extdma_start(FAR const struct sf32lb52_dmacopy_job_s *job)
{
  size_t bytes;
  size_t words;
  HAL_StatusTypeDef status;

  if (job->rows != 1 || job->row_bytes > HAL_EXT_DMA_SINGLE_MAX * 4 ||
      (((uintptr_t)job->src | (uintptr_t)job->dst | job->row_bytes) & 3) != 0)
    {
      return -ENOTSUP;
    }

  bytes = job->row_bytes;
  words = bytes >> 2;
  up_clean_dcache((uintptr_t)job->src, (uintptr_t)job->src + bytes);
  up_flush_dcache((uintptr_t)job->dst, (uintptr_t)job->dst + bytes);

  g_dmacopy.extdma_active = true;
  status = HAL_EXT_DMA_Start_IT(&g_dmacopy.extdma,
                                (uint32_t)(uintptr_t)job->src,
                                (uint32_t)(uintptr_t)job->dst,
                                words);
  if (status != HAL_OK)
    {
      g_dmacopy.extdma_active = false;
      return status == HAL_BUSY ? -EBUSY : -EIO;
    }

  return OK;
}

int sf32lb52_dmacopy_start(FAR const struct sf32lb52_dmacopy_job_s *job)
{
  irqstate_t flags;
  int ret;

  if (job == NULL || job->src == NULL || job->dst == NULL ||
      job->row_bytes == 0 || job->rows == 0 ||
      job->src_stride < job->row_bytes || job->dst_stride < job->row_bytes)
    {
      return -EINVAL;
    }

  ret = sf32lb52_dmacopy_initialize();
  if (ret < 0)
    {
      return ret;
    }

  flags = up_irq_save();
  if (g_dmacopy.active)
    {
      up_irq_restore(flags);
      return -EBUSY;
    }

  while (nxsem_trywait(&g_dmacopy.done) == OK)
    {
    }

  g_dmacopy.job = *job;
  g_dmacopy.row = 0;
  g_dmacopy.result = -EINPROGRESS;
  g_dmacopy.active = true;
  up_irq_restore(flags);

#if SF32LB52_DMACOPY_USE_EXTDMA
  ret = sf32lb52_extdma_start(job);
  if (ret == -ENOTSUP)
#endif
    {
      ret = sf32lb52_dmacopy_start_row();
    }

  if (ret < 0)
    {
      sf32lb52_dmacopy_finish(ret);
    }

  return ret;
}

int sf32lb52_dmacopy_wait(uint32_t timeout_ms)
{
  int ret;

  if (!g_dmacopy.active)
    {
      return g_dmacopy.result;
    }

  ret = nxsem_tickwait_uninterruptible(&g_dmacopy.done,
                                       MSEC2TICK(timeout_ms));
  if (ret < 0)
    {
      if (g_dmacopy.active)
        {
          if (g_dmacopy.extdma_active)
            {
              HAL_EXT_DMA_Abort(&g_dmacopy.extdma);
              g_dmacopy.extdma_active = false;
            }
          else
            {
              HAL_DMA_Abort(&g_dmacopy.dma);
            }

          sf32lb52_dmacopy_finish(-ETIMEDOUT);
        }

      return ret;
    }

  return g_dmacopy.result;
}

bool sf32lb52_dmacopy_busy(void)
{
  return g_dmacopy.active;
}
