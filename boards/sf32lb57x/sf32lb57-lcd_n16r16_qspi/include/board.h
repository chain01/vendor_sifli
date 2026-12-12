/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF32LB57_LCD_BOARD_H
#define __SF32LB57_LCD_BOARD_H
#include <nuttx/config.h>
#ifdef CONFIG_SF57_BOARD_EPD
#  if defined(CONFIG_USART1_IFLOWCONTROL) || defined(CONFIG_USART1_OFLOWCONTROL)
#    error "EPD uses PA41/PA42 for STV and WAKEUP; disable UART hardware flow control"
#  endif
#  if defined(CONFIG_SF57_WIFI) && !defined(__ASSEMBLY__)
#    include <stdbool.h>
int sf57_epd_wifi_power(bool on);
#  endif
#else
#  define SF57_AW9523_ADDR 0x59u
#  define SF57_TF_DETECT (1u << 1)
#endif
#ifdef CONFIG_SF57_BOARD_DISPLAY
/* The LVGL LCD task polls this between frames. A positive return requests
 * a full redraw following panel recovery.
 */
#  define BOARD_LCD_HEALTHCHECK _LCDIOC(66)
#endif
#define BOARD_SYSTICK_CLOCK 1000000u
#endif
