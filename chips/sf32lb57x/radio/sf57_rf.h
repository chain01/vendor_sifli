/* SPDX-License-Identifier: Apache-2.0 */
/* Local register and timing bindings for the SiFli SF32LB57 calibration. */
#ifndef __SF57_RF_H
#define __SF57_RF_H
#include <nuttx/config.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#define __IO volatile
#define __WEAK weak_function
#include "bt_mac.h"
#include "bt_phy.h"
#include "bt_rfc.h"
#include "dmac.h"
#include "gpadc.h"
#include "hpsys_cfg.h"
#include "lpsys_rcc.h"
#include "pmuc.h"
#define hwp_bt_mac      ((BT_MAC_TypeDef *)0x40090000u)
#define hwp_bt_phy      ((BT_PHY_TypeDef *)0x40084000u)
#define hwp_bt_rfc      ((BT_RFC_TypeDef *)0x40082800u)
#define hwp_dmac2       ((DMAC_TypeDef *)0x40001000u)
#define hwp_gpadc       ((GPADC_TypeDef *)0x500b2000u)
#define hwp_hpsys_cfg   ((HPSYS_CFG_TypeDef *)0x5000b000u)
#define hwp_lpsys_rcc   ((LPSYS_RCC_TypeDef *)0x40000000u)
#define hwp_pmuc        ((PMUC_TypeDef *)0x500ca000u)
#define BT_RFC_MEM_BASE 0x40082000u
#define LCPU_RF_CONFIG_START_ADDR 0x20413900u
#define HAL_ASSERT(c) DEBUGASSERT(c)
#define READ_REG(r) (r)
#define WRITE_REG(r,v) ((r) = (v))
#define MODIFY_REG(r,mask,v) ((r) = ((r) & ~(mask)) | (v))
#define SET_BIT(r,m) ((r) |= (m))
#define CLEAR_BIT(r,m) ((r) &= ~(m))
void sf57_radio_delay(unsigned int us);
void sf57_radio_div(unsigned int div);
void sf57_radio_rf_reset(void);
bool sf57_radio_wait(volatile uint32_t *reg, uint32_t mask);
int sf57_radio_calibrate(void);
#endif
