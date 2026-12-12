/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_TF_H
#define __SF57_TF_H

#include <nuttx/config.h>
#include <stdbool.h>
#include <stdint.h>

#define SF57_TF_DEV  "/dev/mmcsd0"
#define SF57_TF_DIR  "/mnt/tf"
#ifdef CONFIG_SF57_BOARD_EPD
#  define SF57_TF_SOCKET "J1"
#  define SF57_TF_HOST   "SDMMC2"
#else
#  define SF57_TF_SOCKET "J6"
#  define SF57_TF_HOST   "SDMMC1"
#endif

struct i2c_master_s;

struct sf57_tf_status_s
{
  uint32_t changes;
  uint32_t errors;
  unsigned int width;
  bool ready;
  bool present;
  bool probing;
};

int sf57_tf_initialize(struct i2c_master_s *bus);
void sf57_tf_status(struct sf57_tf_status_s *status);

#endif
