/****************************************************************************
 * vendor/sifli/chips/sf32/include/sf32_i2c.h
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* Minimal I2C1 master for M2-A2, step 1: clock, pin routing and timing.
 *
 * Scope, stated so nothing is over-claimed:
 *   - this file brings the controller up and proves the programming reads
 *     back; it does NOT transfer yet
 *   - the master transaction state machine (START, address, DNR, FIFO, SR
 *     flags) is the next step and is required before anything can claim that
 *     I2C works
 *
 * Register facts (SiFli-SDK drivers/cmsis/sf32lb57x, commit d0a932f8):
 *
 *   I2C1 base              0x5009c000        register.h:460
 *   I2C register order     CR TCR IER SR DBR SAR LCR WCR RCCR BMR DNR ATR
 *                          FIFO DBG           i2c.h I2C_TypeDef (4 bytes each)
 *   HPSYS_RCC base         0x50000000        register.h:416
 *   RSTR1 +0x00, ENR1 +0x08                   hpsys_rcc.h struct
 *   I2C1 clock/reset bit   bit 27 of ENR1 / RSTR1   hpsys_rcc.h:257
 *   CR.MODE  [1:0], IUE [2], SCLE [3], DNF [14:12]  i2c.h
 *   LCR.SLV  [8:0], FLV [17:9]                     i2c.h
 *
 * Pin routing: this SoC has no PINR block (HPSYS_CFG_PINR_SIZE is 0), so the
 * pad's function-select field *is* the routing.  bf0_pin_const.h maps
 * PIN_MATRIX_FUNC_LIST entries to the pad FSEL value directly; I2C1_SCL is 16
 * and I2C1_SDA is 17.
 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_I2C_H
#define __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_I2C_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF32_I2C1_BASE            0x5009c000

#define SF32_I2C_CR               0x00
#define SF32_I2C_TCR              0x04
#define SF32_I2C_IER              0x08
#define SF32_I2C_SR               0x0c
#define SF32_I2C_DBR              0x10
#define SF32_I2C_SAR              0x14
#define SF32_I2C_LCR              0x18
#define SF32_I2C_WCR              0x1c
#define SF32_I2C_RCCR             0x20
#define SF32_I2C_BMR              0x24
#define SF32_I2C_DNR              0x28
#define SF32_I2C_ATR              0x2c
#define SF32_I2C_FIFO             0x30
#define SF32_I2C_DBG              0x34

#define SF32_I2C_CR_MODE_FS       (1u << 0)      /* MODE[1:0] = 1          */
#define SF32_I2C_CR_SCLE          (1u << 3)      /* SCL enable             */
#define SF32_I2C_LCR_SLV          (0x1ffu << 0)
#define SF32_I2C_LCR_FLV_POS      9
#define SF32_I2C_LCR_FLV          (0x1ffu << SF32_I2C_LCR_FLV_POS)

#define SF32_I2C_SR_NACK          (1u << 1)

/* Pad function-select values for the matrix list (bf0_pin_const.h). */

#define SF32_PA_FUNC_I2C1_SCL     16
#define SF32_PA_FUNC_I2C1_SDA     17

/* Controller clock is fixed at 48 MHz in the SDK per-family HAL
 * (bf0_hal_i2c.c: "always 48MHz"), independent of PCLK.
 */

#define SF32_I2C_KERNEL_CLOCK     48000000u

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct sf32_i2c_state_s
{
  uint32_t cr;          /* CR after init                                  */
  uint32_t lcr;         /* LCR after init                                 */
  uint32_t sr;          /* SR sampled after init                          */
  uint32_t enr1;        /* RCC ENR1 (I2C1 clock gate)                     */
  uint32_t pad22;       /* PA22 pad register readback                     */
  uint32_t pad23;       /* PA23 pad register readback                     */
  uint32_t flv;         /* FLV actually programmed                        */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* Bring I2C1 up: clock gate, controller reset, PA22/PA23 routing, 100 kHz
 * timing.  Returns OK only when every programmed value reads back as
 * expected; the readbacks are stored in *state for the caller to log.
 */

#ifdef CONFIG_SF32LB57_EPD
int sf32_epd_i2c_initialize(void);
int sf32_epd_i2c_read(uint8_t addr, uint8_t reg, uint8_t *value);
#else
int sf32_i2c1_init(uint32_t baud, struct sf32_i2c_state_s *state);
#endif

#ifdef __cplusplus
}
#endif

#endif /* __VENDOR_SIFLI_CHIPS_SF32_INCLUDE_SF32_I2C_H */
