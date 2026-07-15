/****************************************************************************
 * Asynchronous DMA copy backend for the SF32LB52 retained framebuffer.
 ****************************************************************************/

#ifndef __BOARDS_SF32LB52_SF32LB52_LCHSPI_ULP_SRC_SF32LB52_DMACOPY_H
#define __BOARDS_SF32LB52_SF32LB52_LCHSPI_ULP_SRC_SF32LB52_DMACOPY_H

#include <nuttx/compiler.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sf32lb52_dmacopy_job_s
{
  FAR const uint8_t *src;
  FAR uint8_t *dst;
  size_t row_bytes;
  size_t src_stride;
  size_t dst_stride;
  uint16_t rows;
};

/* One backend is shared by the one LVGL display.  start() returns as soon as
 * the first row owns the source buffer.  wait() is called only by the LVGL
 * flush-wait callback, i.e. from LVGL's own render task, before publishing
 * lv_display_flush_ready().
 */

int sf32lb52_dmacopy_initialize(void);
int sf32lb52_dmacopy_start(FAR const struct sf32lb52_dmacopy_job_s *job);
int sf32lb52_dmacopy_wait(uint32_t timeout_ms);
bool sf32lb52_dmacopy_busy(void);

#endif
