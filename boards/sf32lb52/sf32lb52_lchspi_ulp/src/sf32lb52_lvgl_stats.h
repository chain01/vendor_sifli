/****************************************************************************
 * boards/sf32lb52/sf32lb52_lchspi_ulp/src/sf32lb52_lvgl_stats.h
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#ifndef __BOARDS_SF32LB52_SF32LB52_LCHSPI_ULP_SRC_SF32LB52_LVGL_STATS_H
#define __BOARDS_SF32LB52_SF32LB52_LCHSPI_ULP_SRC_SF32LB52_LVGL_STATS_H

#include <stdint.h>

/* Upper-half display statistics.  Durations use NuttX system ticks. */

struct sf32lb52_lvgl_display_stats_s
{
  uint32_t copy_count;
  uint32_t copy_complete_count;
  uint32_t copy_bytes;
  uint32_t copy_ticks_total;
  uint32_t copy_ticks_max;
  uint32_t frame_ready_count;
  uint32_t clip_join_count;
  uint32_t full_frame_clip_count;
  uint32_t deferred_submit_count;
  uint32_t early_submit_count;
  uint32_t submit_count;
  uint32_t pending_wait_count;
  uint32_t state_error_count;
  uint32_t scanout_ready_count;
  uint32_t scanout_queued_count;
  uint32_t scanout_flush_complete_count;
  uint32_t scanout_backpressure_wait_count;
  uint32_t scanout_stale_join_count;
};

int sf32lb52_lvgl_get_display_stats(
  struct sf32lb52_lvgl_display_stats_s *stats);
int sf32lb52_lvgl_reset_display_stats(void);

#endif
