/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_LVINPUT_H
#define __SF57_LVINPUT_H

#include <stdint.h>
#if defined(CONFIG_LV_USE_NUTTX_CUSTOM_INIT) && \
    defined(CONFIG_LV_USE_NUTTX_TOUCHSCREEN) && defined(CONFIG_LV_USE_NUTTX_LCD)
#  define SF57_LVINPUT 1
struct sf57_lvinput_s
{
  uint32_t pointer;
  uint32_t keypad;
  uint32_t objects;
  uint32_t focused;
  uint32_t pressed;
  uint32_t released;
  uint32_t keys;
#ifdef CONFIG_QUICKAPP
  uint32_t release_ms;
#endif
};

void sf57_lvinput_status(struct sf57_lvinput_s *out);
#endif
#endif
