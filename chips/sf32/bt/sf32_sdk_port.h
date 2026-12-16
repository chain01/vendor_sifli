/* SPDX-License-Identifier: Apache-2.0 */
/* Private includes for the 57x controller patch and RF translation units.
 * Never include a full HAL configuration from the NuttX architecture.
 */
#pragma once
#include <sys/types.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#undef UNUSED
#define ERROR SF_SDK_ERROR
#define __BF0_CP_HAL_H
#define HAL_LCPU_PATCH_MODULE
#define HAL_EFUSE_MODULE_ENABLED
#include "register.h"
#undef ERROR
#include "bf0_hal_rcc.h"
#include "bf0_hal_efuse.h"
#include "bf0_hal_lcpu_config.h"
#include "bf0_hal_patch.h"
void HAL_Delay_us(uint32_t us);
void sf32_cal_fault(int line);
#define HAL_ASSERT(expr) do { if (!(expr)) sf32_cal_fault(__LINE__); } while (0)
