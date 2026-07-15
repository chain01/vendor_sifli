/****************************************************************************
 * SF32LB52 dynamic DMA copy self-test.
 ****************************************************************************/

#include <nuttx/config.h>
#include <nuttx/cache.h>

#include <errno.h>
#include <inttypes.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bf0_hal.h"
#include "sf32lb52_dmacopy.h"

#define DMACOPY_WORDS          1024
#define DMACOPY_STAGED_WORDS   (20 * 1024)
#define DMACOPY_PSRAM_BYTES    (384 * 1024)
#define DMACOPY_ROW_WORDS      96
#define DMACOPY_SRC_STRIDE     112
#define DMACOPY_DST_STRIDE     160
#define DMACOPY_ROWS           64
#define DMACOPY_FULL_WORDS     (390 * 100 / 2)

/* The display path copies from internal-SRAM LVGL draw buffers into a
 * PSRAM-resident retained framebuffer.  Keep the source static so the test
 * cannot accidentally become PSRAM-to-PSRAM when the heap policy changes.
 */

static uint32_t g_src[DMACOPY_STAGED_WORDS] __attribute__((aligned(64)));
static uint32_t g_dst[DMACOPY_WORDS] __attribute__((aligned(64)));

static int dmacopy_transfer(uint32_t *src, uint32_t *dst, size_t words,
                            const char *name)
{
  DMA_HandleTypeDef dma;
  HAL_StatusTypeDef status;

  memset(&dma, 0, sizeof(dma));
  dma.Instance = DMA2_Channel1; /* HAL dynamically reserves a free channel. */
  dma.Init.Request = DMA_REQUEST_0;
  dma.Init.Direction = DMA_MEMORY_TO_MEMORY;
  dma.Init.PeriphInc = DMA_PINC_ENABLE;
  dma.Init.MemInc = DMA_MINC_ENABLE;
  dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
  dma.Init.MemDataAlignment = DMA_MDATAALIGN_WORD;
  dma.Init.Mode = DMA_NORMAL;
  dma.Init.Priority = DMA_PRIORITY_HIGH;
  dma.Init.BurstSize = 0;
  dma.Init.IrqPrio = 2;

  status = HAL_DMA_Init(&dma);
  if (status != HAL_OK)
    {
      printf("dmacopy %s: init failed=%d\n", name, status);
      return -EIO;
    }

  /* A DMA destination must not retain dirty CPU cache lines while the
   * peripheral owns it.  The SiFli HAL cleans the source, but in this NuttX
   * configuration it does not maintain the destination.  Flushing before
   * submission prevents an old CPU line from being written back over the DMA
   * result; the invalidate below makes the completed result visible to CPU.
   */

  up_flush_dcache((uintptr_t)dst, (uintptr_t)dst + words * sizeof(*dst));
  status = HAL_DMA_Start(&dma, (uint32_t)(uintptr_t)src,
                         (uint32_t)(uintptr_t)dst, (uint32_t)words);
  if (status == HAL_OK)
    {
      status = HAL_DMA_PollForTransfer(&dma, HAL_DMA_FULL_TRANSFER, 1000);
    }

  up_invalidate_dcache((uintptr_t)dst, (uintptr_t)dst + words * sizeof(*dst));
  if (status != HAL_OK)
    {
      printf("dmacopy %s: transfer failed=%d error=%" PRIu32 "\n",
             name, status, HAL_DMA_GetError(&dma));
      return -EIO;
    }

  return OK;
}

static int dmacopy_run(uint32_t *src, uint32_t *dst, size_t words,
                       const char *name)
{
  size_t i;
  int ret;

  for (i = 0; i < words; i++)
    {
      src[i] = 0x5a000000u ^ (uint32_t)i * 0x1021u;
      dst[i] = 0;
    }

  ret = dmacopy_transfer(src, dst, words, name);
  if (ret < 0)
    {
      return ret;
    }

  for (i = 0; i < words; i++)
    {
      uint32_t expected = 0x5a000000u ^ (uint32_t)i * 0x1021u;
      if (dst[i] != expected)
        {
          printf("dmacopy %s: mismatch[%u]=%08" PRIx32 " expected=%08" PRIx32 "\n",
                 name, (unsigned int)i, dst[i], expected);
          return -EIO;
        }
    }

  printf("dmacopy %s: PASS src=%p dst=%p words=%u\n", name, src, dst,
         (unsigned int)words);
  return OK;
}

static int dmacopy_run_stride(uint32_t *src, uint32_t *dst,
                              const char *name)
{
  size_t row;
  size_t col;
  int ret;

  if (DMACOPY_SRC_STRIDE * DMACOPY_ROWS > DMACOPY_STAGED_WORDS)
    {
      return -EINVAL;
    }

  for (row = 0; row < DMACOPY_ROWS; row++)
    {
      for (col = 0; col < DMACOPY_SRC_STRIDE; col++)
        {
          src[row * DMACOPY_SRC_STRIDE + col] =
            0x31000000u ^ ((uint32_t)row << 12) ^ (uint32_t)col;
        }

      for (col = 0; col < DMACOPY_DST_STRIDE; col++)
        {
          dst[row * DMACOPY_DST_STRIDE + col] = 0xa5a5a5a5u;
        }
    }

  /* DMA has no two-dimensional stride descriptor on this part.  This is the
   * exact sequencing the display backend must use for a partial dirty clip:
   * submit one tight source row per transfer and leave each destination row's
   * padding untouched.
   */

  for (row = 0; row < DMACOPY_ROWS; row++)
    {
      ret = dmacopy_transfer(src + row * DMACOPY_SRC_STRIDE,
                              dst + row * DMACOPY_DST_STRIDE,
                              DMACOPY_ROW_WORDS, name);
      if (ret < 0)
        {
          return ret;
        }
    }

  for (row = 0; row < DMACOPY_ROWS; row++)
    {
      for (col = 0; col < DMACOPY_DST_STRIDE; col++)
        {
          uint32_t expected = 0xa5a5a5a5u;

          if (col < DMACOPY_ROW_WORDS)
            {
              expected = 0x31000000u ^ ((uint32_t)row << 12) ^
                         (uint32_t)col;
            }

          if (dst[row * DMACOPY_DST_STRIDE + col] != expected)
            {
              printf("dmacopy %s stride: mismatch[%u][%u]=%08" PRIx32
                     " expected=%08" PRIx32 "\n", name,
                     (unsigned int)row, (unsigned int)col,
                     dst[row * DMACOPY_DST_STRIDE + col], expected);
              return -EIO;
            }
        }
    }

  printf("dmacopy %s stride: PASS rows=%u words=%u src_stride=%u"
         " dst_stride=%u\n", name, DMACOPY_ROWS, DMACOPY_ROW_WORDS,
         DMACOPY_SRC_STRIDE, DMACOPY_DST_STRIDE);
  return OK;
}

static int dmacopy_run_stride_async(uint32_t *src, uint32_t *dst,
                                    const char *name)
{
  struct sf32lb52_dmacopy_job_s job;
  size_t row;
  size_t col;
  int ret;

  for (row = 0; row < DMACOPY_ROWS; row++)
    {
      for (col = 0; col < DMACOPY_SRC_STRIDE; col++)
        {
          src[row * DMACOPY_SRC_STRIDE + col] =
            0x67000000u ^ ((uint32_t)row << 12) ^ (uint32_t)col;
        }

      for (col = 0; col < DMACOPY_DST_STRIDE; col++)
        {
          dst[row * DMACOPY_DST_STRIDE + col] = 0x5a5a5a5au;
        }
    }

  job.src = (const uint8_t *)src;
  job.dst = (uint8_t *)dst;
  job.row_bytes = DMACOPY_ROW_WORDS * sizeof(*src);
  job.src_stride = DMACOPY_SRC_STRIDE * sizeof(*src);
  job.dst_stride = DMACOPY_DST_STRIDE * sizeof(*dst);
  job.rows = DMACOPY_ROWS;
  ret = sf32lb52_dmacopy_start(&job);
  if (ret == OK)
    {
      ret = sf32lb52_dmacopy_wait(1000);
    }

  if (ret < 0)
    {
      printf("dmacopy %s async stride: transfer failed=%d\n", name, ret);
      return ret;
    }

  for (row = 0; row < DMACOPY_ROWS; row++)
    {
      up_invalidate_dcache((uintptr_t)(dst + row * DMACOPY_DST_STRIDE),
                           (uintptr_t)(dst + row * DMACOPY_DST_STRIDE +
                                       DMACOPY_DST_STRIDE));
      for (col = 0; col < DMACOPY_DST_STRIDE; col++)
        {
          uint32_t expected = 0x5a5a5a5au;

          if (col < DMACOPY_ROW_WORDS)
            {
              expected = 0x67000000u ^ ((uint32_t)row << 12) ^
                         (uint32_t)col;
            }

          if (dst[row * DMACOPY_DST_STRIDE + col] != expected)
            {
              printf("dmacopy %s async stride: mismatch[%u][%u]=%08" PRIx32
                     " expected=%08" PRIx32 "\n", name,
                     (unsigned int)row, (unsigned int)col,
                     dst[row * DMACOPY_DST_STRIDE + col], expected);
              return -EIO;
            }
        }
    }

  printf("dmacopy %s async stride: PASS rows=%u words=%u src_stride=%u"
         " dst_stride=%u\n", name, DMACOPY_ROWS, DMACOPY_ROW_WORDS,
         DMACOPY_SRC_STRIDE, DMACOPY_DST_STRIDE);
  return OK;
}

/* This is the geometry of the existing 390x100 RGB565 LVGL partial buffer.
 * Unlike a clipped rectangle, it is one contiguous 78,000-byte span.  The
 * SDK full-framebuffer path relies on this property to use one DMA request
 * instead of one request per destination row.
 */

static int dmacopy_run_full_async(uint32_t *src, uint32_t *dst,
                                  const char *name)
{
  struct sf32lb52_dmacopy_job_s job;
  size_t i;
  int ret;

  if (DMACOPY_FULL_WORDS > DMACOPY_STAGED_WORDS)
    {
      return -EINVAL;
    }

  for (i = 0; i < DMACOPY_FULL_WORDS; i++)
    {
      src[i] = 0x4d000000u ^ (uint32_t)i * 0x9e37u;
      dst[i] = 0;
    }

  job.src = (const uint8_t *)src;
  job.dst = (uint8_t *)dst;
  job.row_bytes = DMACOPY_FULL_WORDS * sizeof(*src);
  job.src_stride = job.row_bytes;
  job.dst_stride = job.row_bytes;
  job.rows = 1;
  ret = sf32lb52_dmacopy_start(&job);
  if (ret == OK)
    {
      ret = sf32lb52_dmacopy_wait(1000);
    }

  if (ret < 0)
    {
      printf("dmacopy %s full async: transfer failed=%d\n", name, ret);
      return ret;
    }

  up_invalidate_dcache((uintptr_t)dst,
                       (uintptr_t)dst + DMACOPY_FULL_WORDS * sizeof(*dst));
  for (i = 0; i < DMACOPY_FULL_WORDS; i++)
    {
      uint32_t expected = 0x4d000000u ^ (uint32_t)i * 0x9e37u;
      if (dst[i] != expected)
        {
          printf("dmacopy %s full async: mismatch[%u]=%08" PRIx32
                 " expected=%08" PRIx32 "\n", name, (unsigned int)i,
                 dst[i], expected);
          return -EIO;
        }
    }

  printf("dmacopy %s full async: PASS words=%u bytes=%u\n", name,
         DMACOPY_FULL_WORDS,
         (unsigned int)(DMACOPY_FULL_WORDS * sizeof(*src)));
  return OK;
}

int main(int argc, FAR char *argv[])
{
  uint32_t *psram_src;
  uint32_t *psram_dst;
  int ret;

  (void)argc;
  (void)argv;
  ret = dmacopy_run(g_src, g_dst, DMACOPY_WORDS, "sram");
  if (ret < 0)
    {
      return EXIT_FAILURE;
    }

  /* The normal allocator serves small blocks from SRAM first.  Allocate a
   * block larger than the remaining SRAM heap so this test has a real PSRAM
   * destination, matching the retained shadow framebuffer.  The source is
   * g_src in SRAM above, deliberately not a second PSRAM allocation.
   */

  psram_dst = memalign(64, DMACOPY_PSRAM_BYTES);
  if (psram_dst == NULL)
    {
      free(psram_dst);
      return EXIT_FAILURE;
    }

  if ((uintptr_t)psram_dst < 0x60000000u)
    {
      printf("dmacopy psram: large heap block is not PSRAM (%p), skipped\n",
             psram_dst);
      ret = OK;
    }
  else
    {
      printf("dmacopy psram: destination=%p bytes=%u\n", psram_dst,
             DMACOPY_PSRAM_BYTES);
      ret = dmacopy_run(g_src, psram_dst, DMACOPY_WORDS, "sram-to-psram");
      if (ret == OK)
        {
          ret = dmacopy_run_stride(g_src, psram_dst, "sram-to-psram");
        }
      if (ret == OK)
        {
          ret = dmacopy_run_stride_async(g_src, psram_dst,
                                         "sram-to-psram");
        }
      if (ret == OK)
        {
          ret = dmacopy_run_full_async(g_src, psram_dst,
                                       "sram-to-psram");
        }

      /* The four-framebuffer SDK-compatible display manager copies an LVGL
       * render framebuffer in PSRAM into an independent PSRAM scanout
       * framebuffer.  Exercise both the narrow, stride-preserving form and
       * the complete contiguous form here before that path can use DMA.
       */

      psram_src = memalign(64, DMACOPY_PSRAM_BYTES);
      if (psram_src == NULL)
        {
          printf("dmacopy psram-to-psram: source allocation failed\n");
          ret = -ENOMEM;
        }
      else if ((uintptr_t)psram_src < 0x60000000u)
        {
          printf("dmacopy psram-to-psram: source is not PSRAM (%p), skipped\n",
                 psram_src);
          ret = OK;
        }
      else if (ret == OK)
        {
          ret = dmacopy_run_stride_async(psram_src, psram_dst,
                                         "psram-to-psram");
          if (ret == OK)
            {
              ret = dmacopy_run_full_async(psram_src, psram_dst,
                                           "psram-to-psram");
            }
        }

      free(psram_src);
    }

  free(psram_dst);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
