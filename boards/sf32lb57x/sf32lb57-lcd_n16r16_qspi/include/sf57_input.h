/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __BOARD_SF57_INPUT_H
#define __BOARD_SF57_INPUT_H
#include <stdbool.h>
#include <stdint.h>

#define SF57_TOUCH_DEV  "/dev/input0"
#define SF57_KEY_DEV    "/dev/kbd0"

struct i2c_master_s;
struct sf57_input_status_s
{
  uint32_t frames;
  uint32_t interrupts;
  uint32_t bus_errors;
  uint32_t invalid;
  uint32_t recovered;
  uint32_t resets;
  uint32_t dropped;
  uint32_t downs;
  uint32_t moves;
  uint32_t ups;
  uint32_t samples;
  uint32_t adc_errors;
  uint32_t presses[3];
  uint32_t releases[3];
  uint16_t press_mv[3];
  int last_error;
  uint16_t start_x;
  uint16_t start_y;
  uint16_t offset;
  uint16_t raw;
  uint16_t mv;
  uint16_t chip;
  uint16_t x;
  uint16_t y;
  uint8_t key;
  bool pressed;
  bool online;
  bool irq_enabled;
};

#ifndef CONFIG_SF57_EPD_INPUT
int sf57_input_initialize(struct i2c_master_s *bus);
#endif
void sf57_input_status(struct sf57_input_status_s *out);
#ifdef CONFIG_SF57_EPIC_DIAG
int sf57_input_replay(void);
#endif
#endif
