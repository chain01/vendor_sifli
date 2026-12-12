/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __BOARD_SF57_EPD_H
#define __BOARD_SF57_EPD_H

#include <stdbool.h>
#include <stdint.h>

struct i2c_master_s;

struct sf57_epd_status_s
{
  unsigned int updates;
  unsigned int clears;
  unsigned int frames;
  unsigned int errors;
  int last_error;
  uint8_t pmic;
  uint8_t light;
  bool known;
};

int sf57_epd_initialize(struct i2c_master_s *i2c);
int sf57_epd_status(struct sf57_epd_status_s *status, bool probe);
int sf57_epd_light(unsigned int percent);

#endif
