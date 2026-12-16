/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 EPD V1.1, I2C1 master. PA22/23 are the 32 kHz crystal.
 * Acquire PA20/21 and the controller only for a serialized transaction.
 * PCLK1 stays at 48 MHz while the PM_IDLE lock blocks clock switching.
 */

#include <nuttx/config.h>
#include <nuttx/i2c/i2c_master.h>
#include <nuttx/mutex.h>
#include <nuttx/power/pm.h>
#include <errno.h>
#include <arch/board/board.h>
#include "arm_internal.h"
#include "sf32_pinmux.h"
#include "include/sf32_gpio.h"
#include "include/sf32_i2c.h"
#include "sf32lb57x/sf32lb57_pm.h"

#define I2C_CLOCK          (1u << 27)
#define I2C_RST            HP_RCC
#define I2C_ESR1           (HP_RCC + 0x10u)
#define SCL                20
#define SDA                21
#define PAD_FLAGS          (SF32_PINMUX_IE | SF32_PINMUX_IS | SF32_PINMUX_DS1)
#define I2C_ENABLE         (1u << 2)
#define TB                 (1u << 0)
#define START              (1u << 1)
#define STOP               (1u << 2)
#define NACK               (1u << 3)
#define ABORT              (1u << 4)
#define BUSY               (1u << 2)
#define ARBLOST            (1u << 5)
#define TXEMPTY            (1u << 6)
#define RXFULL             (1u << 7)
#define ERRORS             (ARBLOST | (3u << 10) | (3u << 14))
#define REG(r)             (SF32_I2C1_BASE + SF32_I2C_##r)

static mutex_t g_lock = NXMUTEX_INITIALIZER;
static struct pm_wakelock_s g_bus;

/* Bound both bus stretching and a stalled GTIM. The 2 ms timeout is
 * per byte; the EPD devices use standard mode and short transactions.
 */

static int wait_status(uint32_t bit, bool set)
{
  uint32_t start = getreg32(HP_GTIM);
  unsigned int budget = 100000;

  do
    {
      uint32_t sr = getreg32(REG(SR));
      if (sr & ERRORS)
        {
          return (sr & ARBLOST) ? -EAGAIN :
                 (sr & SF32_I2C_SR_NACK) ? -ENXIO : -EIO;
        }

      if (((sr & bit) != 0) == set)
        {
          return OK;
        }
    }
  while (--budget && (uint32_t)(getreg32(HP_GTIM) - start) < 66);

  return -ETIMEDOUT;
}

static int transmit(uint8_t data, uint32_t flags)
{
  putreg32(TXEMPTY, REG(SR));
  putreg32(data, REG(DBR));
  putreg32(flags | TB, REG(TCR));
  return wait_status(TXEMPTY, true);
}

static int message(struct i2c_msg_s *msg)
{
  bool read = (msg->flags & I2C_M_READ) != 0;
  bool stop = (msg->flags & I2C_M_NOSTOP) == 0;
  int ret = transmit((msg->addr << 1) | read, START);

  for (ssize_t i = 0; ret == OK && i < msg->length; i++)
    {
      bool last = i + 1 == msg->length;
      uint32_t flags = last && stop ? STOP : 0;
      if (read)
        {
          putreg32(RXFULL, REG(SR));
          putreg32(TB | flags | (last ? NACK : 0), REG(TCR));
          ret = wait_status(RXFULL, true);
          if (ret == OK)
            {
              msg->buffer[i] = getreg32(REG(DBR));
            }
        }
      else
        {
          ret = transmit(msg->buffer[i], flags);
        }
    }

  return ret == OK && stop ? wait_status(BUSY, false) : ret;
}

static int transfer(struct i2c_master_s *dev, struct i2c_msg_s *msgs, int n)
{
  uint32_t scl;
  uint32_t sda;
  uint32_t flv;
  int ret;

  if (msgs == NULL || n < 1)
    {
      return -EINVAL;
    }

  for (int i = 0; i < n; i++)
    {
      struct i2c_msg_s *m = msgs + i;

      if (m->length <= 0 || m->buffer == NULL || m->addr > 127 ||
          (i == n - 1 && (m->flags & I2C_M_NOSTOP)))
        {
          return -EINVAL;
        }

      if (m->frequency != 100000 ||
          (m->flags & ~(I2C_M_READ | I2C_M_NOSTOP)))
        {
          return -ENOTSUP;
        }
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  pm_wakelock_stay(&g_bus);
  scl = sf32_pinmux_pad_read(SCL);
  sda = sf32_pinmux_pad_read(SDA);
  if ((getreg32(HP_ENR1) & I2C_CLOCK) ||
      (sf32_gpio_output_mask() & ((1u << SCL) | (1u << SDA))) ||
      ((scl | sda) & (SF32_PINMUX_FSEL_MASK | SF32_PINMUX_POE)))
    {
      ret = -EBUSY;
      goto out;
    }

  /* The V1.1 external pull-ups are sufficient. Never enable the internal
   * bias while a supply is switched off. Do not disturb PA22 or PA23.
   */

  modifyreg32(I2C_RST, 0, I2C_CLOCK);
  modifyreg32(I2C_RST, I2C_CLOCK, 0);
  putreg32(I2C_CLOCK, I2C_ESR1);
  sf32_pinmux_pad_config(SCL, SF32_PA_FUNC_I2C1_SCL | PAD_FLAGS,
                         SF32_PINMUX_FIELD_MASK);
  sf32_pinmux_pad_config(SDA, SF32_PA_FUNC_I2C1_SDA | PAD_FLAGS,
                         SF32_PINMUX_FIELD_MASK);
  flv = (SF32_I2C_KERNEL_CLOCK / 100000u - 6) / 2;
  putreg32((flv << SF32_I2C_LCR_FLV_POS) | SF32_I2C_LCR_SLV, REG(LCR));
  putreg32(flv / 2 - 3, REG(WCR));
  putreg32(0, REG(IER));
  putreg32(0, REG(SAR));
  putreg32(SF32_I2C_CR_MODE_FS | SF32_I2C_CR_SCLE | I2C_ENABLE, REG(CR));
  putreg32(getreg32(REG(SR)), REG(SR));
  ret = wait_status(BUSY, false);
  if (ret == OK && ((getreg32(REG(BMR)) & 3) != 3 ||
                    !(getreg32(HP_ENR1) & I2C_CLOCK)))
    {
      ret = -EBUSY;
    }

  for (int i = 0; i < n && ret == OK; i++)
    {
      ret = message(msgs + i);
    }

  if (ret < 0 && ret != -EAGAIN && (getreg32(REG(SR)) & BUSY))
    {
      putreg32(getreg32(REG(SR)), REG(SR));
      putreg32(ABORT, REG(TCR));
      wait_status(BUSY, false);
    }

  putreg32(0, REG(CR));
  sf32_pinmux_pad_config(SDA, sda, SF32_PINMUX_FIELD_MASK);
  sf32_pinmux_pad_config(SCL, scl, SF32_PINMUX_FIELD_MASK);
  putreg32(I2C_CLOCK, HP_ECR1);
  if ((getreg32(HP_ENR1) & I2C_CLOCK) ||
      sf32_pinmux_pad_read(SCL) != scl || sf32_pinmux_pad_read(SDA) != sda)
    {
      ret = -EIO;
    }

out:
  pm_wakelock_relax(&g_bus);
  nxmutex_unlock(&g_lock);
  return ret;
}

static const struct i2c_ops_s g_ops =
{
  .transfer = transfer
};

static struct i2c_master_s g_i2c =
{
  .ops = &g_ops
};

int sf32_epd_i2c_initialize(void)
{
  pm_wakelock_init(&g_bus, "epd-i2c1", PM_IDLE_DOMAIN, PM_IDLE);
  return i2c_register(&g_i2c, 1);
}

int sf32_epd_i2c_read(uint8_t addr, uint8_t reg, uint8_t *value)
{
  struct i2c_msg_s msg[2] =
    {
      {100000, addr, I2C_M_NOSTOP, &reg, 1},
      {100000, addr, I2C_M_READ, value, 1}
    };

  return I2C_TRANSFER(&g_i2c, msg, 2);
}
