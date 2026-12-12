/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __BOARD_SF57_EPD_INPUT_H
#define __BOARD_SF57_EPD_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#define SF57_CTP_INT     2
#define SF57_CTP_ADDR    0x38
#define SF57_CTP_REPORT  5

struct i2c_master_s;

int sf57_epd_input_initialize(void);
int sf57_epd_touch_reset(bool startup);
int sf57_epd_touch_configure(struct i2c_master_s *bus, uint16_t *chip);
int sf57_epd_touch_probe(uint8_t *id, uint8_t *mode, uint8_t *frame);

#endif
