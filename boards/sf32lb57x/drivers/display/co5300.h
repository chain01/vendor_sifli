/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_DRIVERS_DISPLAY_CO5300_H
#define __SF57_DRIVERS_DISPLAY_CO5300_H

#include <nuttx/lcd/lcd.h>
#include <nuttx/fs/ioctl.h>

/* Diagnostic access to the panel's native RAMRD response (dummy byte in
 * bits 31:24). The standard GETRUN interface returns logical RGB565 pixels.
 */
#define CO5300IOC_SAMPLE _LCDIOC(64)
#define CO5300IOC_STATUS _LCDIOC(65)
#define CO5300_PANEL_ID  0x331100u

struct co5300_status_s
{
  uint32_t id;
  uint32_t power;
  uint32_t brightness;
  uint32_t recoveries;
  uint32_t failed;
#ifdef CONFIG_QUICKAPP
  uint32_t updates;
  uint32_t sram_updates;
  uint32_t pixels;
  uint32_t last_ms;
#endif
};

struct co5300_sample_s
{
  fb_coord_t x;
  fb_coord_t y;
  uint32_t raw;
};

int co5300_initialize(struct lcd_dev_s **device, int (*reset)(void));
void co5300_uninitialize(void);

#endif
