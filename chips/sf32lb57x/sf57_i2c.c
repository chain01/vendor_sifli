/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/mutex.h>
#include <nuttx/i2c/i2c_master.h>
#include <errno.h>
#include "sf57_iochip.h"

#define I2C1        0x5009c000u
#define CR          (I2C1 + 0x00)
#define TCR         (I2C1 + 0x04)
#define IER         (I2C1 + 0x08)
#define SR          (I2C1 + 0x0c)
#define DBR         (I2C1 + 0x10)
#define LCR         (I2C1 + 0x18)
#define WCR         (I2C1 + 0x1c)
#define TRANSFER    1u
#define START       2u
#define STOP        4u
#define NACK        8u
#define MASTER_ABORT 16u
#define BUSY        (1u << 2)
#define ARB_LOST    (1u << 5)
#define TX_DONE     (1u << 6)
#define RX_READY    (1u << 7)
#define ACK_ERROR   (1u << 10)
#define ERRORS      (ARB_LOST | ACK_ERROR | (1u << 11) | (3u << 14))
#define BUS_CLOCK   (1u << 27)
#define ENABLE      (1u | (1u << 2) | (1u << 3))
#define BUS_TIMEOUT MSEC2TICK(30)

static mutex_t g_lock = NXMUTEX_INITIALIZER;

static void speed(uint32_t hz)
{
  uint32_t period = (SF57_XTAL_HZ + hz - 1) / hz;
  uint32_t div = (period - 7 + 1) / 2;
  putreg32(0, CR);
  putreg32((div << 9) | 0x1ffu, LCR);
  putreg32(div / 2 > 3 ? div / 2 - 3 : 0, WCR);
  putreg32(ENABLE, CR);
}

static int wait_status(uint32_t flag, bool set, bool address)
{
  clock_t start = clock_systime_ticks();
  do
    {
      uint32_t status = getreg32(SR);
      if (status & ARB_LOST) return -EAGAIN;
      if (status & ACK_ERROR) return address ? -ENXIO : -EIO;
      if (status & ERRORS) return -EIO;
      if (((status & flag) != 0) == set) return 0;
    }
  while (clock_systime_ticks() - start < BUS_TIMEOUT);
  return -ETIMEDOUT;
}

static int byte_transfer(uint8_t *byte, uint32_t command, bool read,
                         bool address)
{
  putreg32(TX_DONE | RX_READY | ERRORS, SR);
  if (!read) putreg32(*byte, DBR);
  putreg32(command | TRANSFER, TCR);
  int ret = wait_status(read ? RX_READY : TX_DONE, true, address);
  if (ret == 0 && read) *byte = getreg32(DBR);
  return ret;
}

static int validate(struct i2c_msg_s *m, int count)
{
  if (!m || count < 1) return -EINVAL;
  for (int i = 0; i < count; i++)
    {
      if (m[i].length < 0 || (m[i].length && !m[i].buffer) ||
          m[i].frequency < 50000 || m[i].frequency > 400000)
        return -EINVAL;
      if (m[i].flags & ~(I2C_M_READ | I2C_M_NOSTART | I2C_M_NOSTOP))
        return -ENOTSUP;
      if (m[i].addr > 127) return -EINVAL;
      if ((m[i].flags & I2C_M_NOSTART) &&
          (!i || !m[i].length || m[i].addr != m[i-1].addr ||
           ((m[i].flags ^ m[i-1].flags) & I2C_M_READ))) return -EINVAL;
      if (i && ((m[i-1].flags & I2C_M_NOSTOP) ||
                (m[i].flags & I2C_M_NOSTART)) &&
          m[i].frequency != m[i-1].frequency) return -EINVAL;
    }
  /* A standalone transaction must release the bus before unlocking. */
  return m[count-1].flags & I2C_M_NOSTOP ? -ENOTSUP : 0;
}

static int transfer(struct i2c_master_s *dev, struct i2c_msg_s *m, int count)
{
  int ret = validate(m, count);
  if (ret < 0) return ret;
  ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  bool active = false;
  for (int i = 0; i < count && ret == 0; i++)
    {
      bool read = (m[i].flags & I2C_M_READ) != 0;
      bool continuation = i + 1 < count && (m[i+1].flags & I2C_M_NOSTART);
      bool stop = !(m[i].flags & I2C_M_NOSTOP) && !continuation;
      if (!active)
        {
          putreg32(ERRORS | TX_DONE | RX_READY, SR);
          ret = wait_status(BUSY, false, false);
          if (ret < 0) break;
          speed(m[i].frequency);
        }
      if (!(m[i].flags & I2C_M_NOSTART))
        {
          uint8_t addr = (m[i].addr << 1) | read;
          ret = byte_transfer(&addr, START | (!m[i].length && stop ? STOP : 0),
                              false, true);
        }
      for (ssize_t j = 0; j < m[i].length && ret == 0; j++)
        {
          bool last = j + 1 == m[i].length;
          uint32_t cmd = last && stop ? STOP : 0;
          if (read && last && !continuation) cmd |= NACK;
          ret = byte_transfer(&m[i].buffer[j], cmd, read, false);
        }
      if (ret == 0 && stop) ret = wait_status(BUSY, false, false);
      active = !stop;
    }

  if (ret < 0)
    {
      /* Release an interrupted transaction. After arbitration loss the
       * other master owns the bus, so never force a STOP in that case. */
      putreg32(ERRORS | TX_DONE | RX_READY, SR);
      if (ret != -EAGAIN && (getreg32(SR) & BUSY))
        {
          putreg32(MASTER_ABORT, TCR);
          wait_status(BUSY, false, false);
        }
      putreg32(0, CR);
      putreg32(ERRORS | TX_DONE | RX_READY, SR);
      putreg32(ENABLE, CR);
    }
  nxmutex_unlock(&g_lock);
  return ret;
}

static const struct i2c_ops_s g_ops = { .transfer = transfer };
static struct i2c_master_s g_i2c = { .ops = &g_ops };

struct i2c_master_s *sf57_i2c1_initialize(unsigned scl, unsigned sda)
{
  if (scl >= SF57_GPIO_COUNT || sda >= SF57_GPIO_COUNT || scl == sda)
    return NULL;
  putreg32(SF57_RCC_PINMUX | BUS_CLOCK, SF57_RCC_ESR1);
  if (sf57_pinmux_set_freeio(scl, SF57_FREEIO_I2C1_SCL, SF57_PULLUP) < 0 ||
      sf57_pinmux_set_freeio(sda, SF57_FREEIO_I2C1_SDA, SF57_PULLUP) < 0)
    {
      return NULL;
    }
  putreg32(0, IER);
  speed(I2C_SPEED_STANDARD);
  return &g_i2c;
}
