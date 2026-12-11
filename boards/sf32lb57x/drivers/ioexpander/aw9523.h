/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_IOEXPANDER_AW9523_H
#define __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_IOEXPANDER_AW9523_H

#include <nuttx/i2c/i2c_master.h>
#include <stdbool.h>
#include <stdint.h>

#define AW9523_REG_IN0       0x00u
#define AW9523_REG_IN1       0x01u
#define AW9523_REG_OUT0      0x02u
#define AW9523_REG_OUT1      0x03u
#define AW9523_REG_CFG0      0x04u  /* 1 = input, 0 = output */
#define AW9523_REG_CFG1      0x05u
#define AW9523_REG_ID        0x10u
#define AW9523_REG_LEDMODE0  0x12u  /* 1 = GPIO mode, 0 = LED mode */
#define AW9523_REG_LEDMODE1  0x13u

#define AW9523_CHIP_ID       0x23u

int aw9523_lock(void);
void aw9523_unlock(void);

int aw9523_read_reg(FAR struct i2c_master_s *i2c, uint8_t addr,
                    uint8_t reg, FAR uint8_t *value);
int aw9523_write_reg(FAR struct i2c_master_s *i2c, uint8_t addr,
                     uint8_t reg, uint8_t value);
int aw9523_update_bits_locked(FAR struct i2c_master_s *i2c, uint8_t addr,
                              uint8_t reg, uint8_t mask, uint8_t value);
int aw9523_update_bits(FAR struct i2c_master_s *i2c, uint8_t addr,
                       uint8_t reg, uint8_t mask, uint8_t value);
int aw9523_verify_id_locked(FAR struct i2c_master_s *i2c, uint8_t addr);

#endif /* __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_IOEXPANDER_AW9523_H */
