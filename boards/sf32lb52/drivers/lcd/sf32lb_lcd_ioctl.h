/****************************************************************************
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

#ifndef __BOARDS_SF32LB52_DRIVERS_LCD_SF32LB_LCD_IOCTL_H
#define __BOARDS_SF32LB52_DRIVERS_LCD_SF32LB_LCD_IOCTL_H

#include <stdint.h>
#include <nuttx/fs/ioctl.h>
#include <nuttx/video/fb.h>

/* These commands are private to the SiFli LCD lower-half.  NuttX lcd_dev
 * forwards unknown commands to lcd_dev_s::ioctl, so no public LCD ABI change
 * is needed.
 */

#define SF32LB_LCDIOC_PUTAREA_ASYNC _LCDIOC(18)
#define SF32LB_LCDIOC_WAITAREA      _LCDIOC(19)
#define SF32LB_LCDIOC_WAITWRITE     _LCDIOC(20)
#define SF32LB_LCDIOC_GETSTATS      _LCDIOC(21)
#define SF32LB_LCDIOC_RESETSTATS    _LCDIOC(22)

struct sf32lb_lcd_async_area_s
{
  fb_coord_t row_start;
  fb_coord_t row_end;
  fb_coord_t col_start;
  fb_coord_t col_end;
  fb_coord_t stride;
  FAR uint8_t *data;
};

/* All durations are NuttX system ticks.  This board uses a 1 ms tick, but
 * callers must keep the unit explicit so this private ABI stays valid if the
 * board tick configuration changes.  GETSTATS returns an IRQ-consistent
 * snapshot; the counters themselves never affect the LCDC transfer path.
 */

struct sf32lb_lcd_stats_s
{
  uint32_t submit_count;
  uint32_t complete_count;
  uint32_t error_count;
  uint32_t timeout_count;
  uint32_t line_irq_count;
  uint32_t transfer_pixels;
  uint32_t xfer_ticks_total;
  uint32_t xfer_ticks_max;
  uint32_t waitarea_count;
  uint32_t waitarea_ticks_total;
  uint32_t waitarea_ticks_max;
  uint32_t waitwrite_count;
  uint32_t waitwrite_ticks_total;
  uint32_t waitwrite_ticks_max;
  fb_coord_t last_row_start;
  fb_coord_t last_row_end;
  fb_coord_t last_col_start;
  fb_coord_t last_col_end;
};

#endif /* __BOARDS_SF32LB52_DRIVERS_LCD_SF32LB_LCD_IOCTL_H */
