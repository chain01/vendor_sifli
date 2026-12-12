/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_DRIVERS_DISPLAY_CO5300_H
#define __SF57_DRIVERS_DISPLAY_CO5300_H

#include <nuttx/lcd/lcd.h>
#include <nuttx/fs/ioctl.h>

/* Diagnostic access to the panel's native RAMRD response (dummy byte in
 * bits 31:24). The standard GETRUN interface returns logical RGB565 pixels.
 */
#define CO5300IOC_SAMPLE _LCDIOC(64)

struct co5300_sample_s
{
  fb_coord_t x;
  fb_coord_t y;
  uint32_t raw;
};

int co5300_initialize(struct lcd_dev_s **device);
void co5300_uninitialize(void);

#endif
