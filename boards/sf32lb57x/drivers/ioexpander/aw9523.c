/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include <errno.h>
#include <nuttx/i2c/i2c_master.h>
#include <nuttx/mutex.h>

#include "aw9523.h"

#define AW9523_I2C_FREQ 100000u

static mutex_t g_aw9523_lock = NXMUTEX_INITIALIZER;

int aw9523_lock(void)
{
  return nxmutex_lock(&g_aw9523_lock);
}

void aw9523_unlock(void)
{
  nxmutex_unlock(&g_aw9523_lock);
}

int aw9523_read_reg(FAR struct i2c_master_s *i2c, uint8_t addr,
                    uint8_t reg, FAR uint8_t *value)
{
  struct i2c_msg_s msgs[2];

  if (i2c == NULL || value == NULL)
    {
      return -EINVAL;
    }

  msgs[0].frequency = AW9523_I2C_FREQ;
  msgs[0].addr      = addr;
  msgs[0].flags     = I2C_M_NOSTOP;
  msgs[0].buffer    = &reg;
  msgs[0].length    = 1;

  msgs[1].frequency = AW9523_I2C_FREQ;
  msgs[1].addr      = addr;
  msgs[1].flags     = I2C_M_READ;
  msgs[1].buffer    = value;
  msgs[1].length    = 1;

  return I2C_TRANSFER(i2c, msgs, 2);
}

int aw9523_write_reg(FAR struct i2c_master_s *i2c, uint8_t addr,
                     uint8_t reg, uint8_t value)
{
  uint8_t buf[2];
  struct i2c_msg_s msg;

  if (i2c == NULL)
    {
      return -EINVAL;
    }

  buf[0]        = reg;
  buf[1]        = value;
  msg.frequency = AW9523_I2C_FREQ;
  msg.addr      = addr;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 2;

  return I2C_TRANSFER(i2c, &msg, 1);
}

int aw9523_update_bits_locked(FAR struct i2c_master_s *i2c, uint8_t addr,
                              uint8_t reg, uint8_t mask, uint8_t value)
{
  uint8_t original;
  uint8_t updated;
  uint8_t check;
  int ret;

  ret = aw9523_read_reg(i2c, addr, reg, &original);
  if (ret < 0)
    {
      return ret;
    }

  updated = (original & ~mask) | (value & mask);
  ret = aw9523_write_reg(i2c, addr, reg, updated);
  if (ret < 0)
    {
      return ret;
    }

  ret = aw9523_read_reg(i2c, addr, reg, &check);
  if (ret < 0)
    {
      return ret;
    }

  return check == updated ? OK : -EIO;
}

int aw9523_update_bits(FAR struct i2c_master_s *i2c, uint8_t addr,
                       uint8_t reg, uint8_t mask, uint8_t value)
{
  int ret = aw9523_lock();
  if (ret < 0)
    {
      return ret;
    }

  ret = aw9523_update_bits_locked(i2c, addr, reg, mask, value);
  aw9523_unlock();
  return ret;
}

int aw9523_verify_id_locked(FAR struct i2c_master_s *i2c, uint8_t addr)
{
  uint8_t id = 0;
  int ret = aw9523_read_reg(i2c, addr, AW9523_REG_ID, &id);
  if (ret < 0)
    {
      return ret;
    }

  return id == AW9523_CHIP_ID ? OK : -ENODEV;
}
