/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_RIBBON_H
#define __SF57_RIBBON_H
#include <stdint.h>

struct i2c_master_s;
int sf57_ribbon_reset(struct i2c_master_s *bus, uint8_t mask,
                      unsigned int settle_us);
#endif
