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

struct sf32lb_lcd_async_area_s
{
  fb_coord_t row_start;
  fb_coord_t row_end;
  fb_coord_t col_start;
  fb_coord_t col_end;
  fb_coord_t stride;
  FAR uint8_t *data;
};

#endif /* __BOARDS_SF32LB52_DRIVERS_LCD_SF32LB_LCD_IOCTL_H */