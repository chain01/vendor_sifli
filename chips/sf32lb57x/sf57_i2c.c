/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/mutex.h>
#include <nuttx/i2c/i2c_master.h>
#include <errno.h>
#include <stdbool.h>
#include "sf57_iochip.h"

#ifdef CONFIG_SF57_I2C

#define I2C_CR_OFF       0x00u
#define I2C_TCR_OFF      0x04u
#define I2C_IER_OFF      0x08u
#define I2C_SR_OFF       0x0cu
#define I2C_DBR_OFF      0x10u
#define I2C_LCR_OFF      0x18u
#define I2C_WCR_OFF      0x1cu

#define I2C_TRANSFER     1u
#define I2C_START        2u
#define I2C_STOP         4u
#define I2C_NACK         8u
#define I2C_MASTER_ABORT 16u
#define I2C_BUSY         (1u << 2)
#define I2C_ARB_LOST     (1u << 5)
#define I2C_TX_DONE      (1u << 6)
#define I2C_RX_READY     (1u << 7)
#define I2C_ACK_ERROR    (1u << 10)
#define I2C_ERRORS       (I2C_ARB_LOST | I2C_ACK_ERROR | (1u << 11) | (3u << 14))
#define I2C_ENABLE       (1u | (1u << 2) | (1u << 3))
#define I2C_BUS_TIMEOUT  MSEC2TICK(30)

struct sf57_i2c_priv_s
{
  struct i2c_master_s dev;
  uintptr_t           base;
  uintptr_t           rcc_esr;
  uint32_t            rcc_bit;
  uint8_t             scl_func;
  uint8_t             sda_func;
  uint8_t             default_scl;
  uint8_t             default_sda;
  uint32_t            default_hz;
  mutex_t             lock;
  bool                initialized;
};

static inline uint32_t i2c_getreg(FAR struct sf57_i2c_priv_s *priv, uint32_t off)
{
  return getreg32(priv->base + off);
}

static inline void i2c_putreg(FAR struct sf57_i2c_priv_s *priv, uint32_t off,
                              uint32_t val)
{
  putreg32(val, priv->base + off);
}

static void i2c_speed(FAR struct sf57_i2c_priv_s *priv, uint32_t hz)
{
  uint32_t period = (SF57_XTAL_HZ + hz - 1u) / hz;
  uint32_t div = (period - 7u + 1u) / 2u;

  i2c_putreg(priv, I2C_CR_OFF, 0);
  i2c_putreg(priv, I2C_LCR_OFF, (div << 9) | 0x1ffu);
  i2c_putreg(priv, I2C_WCR_OFF, div / 2u > 3u ? div / 2u - 3u : 0u);
  i2c_putreg(priv, I2C_CR_OFF, I2C_ENABLE);
}

static int i2c_wait_status(FAR struct sf57_i2c_priv_s *priv, uint32_t flag,
                           bool set, bool address)
{
  clock_t start = clock_systime_ticks();

  do
    {
      uint32_t status = i2c_getreg(priv, I2C_SR_OFF);
      if (status & I2C_ARB_LOST)
        {
          return -EAGAIN;
        }

      if (status & I2C_ACK_ERROR)
        {
          return address ? -ENXIO : -EIO;
        }

      if (status & I2C_ERRORS)
        {
          return -EIO;
        }

      if (((status & flag) != 0) == set)
        {
          return OK;
        }
    }
  while (clock_systime_ticks() - start < I2C_BUS_TIMEOUT);

  return -ETIMEDOUT;
}

static int i2c_byte_transfer(FAR struct sf57_i2c_priv_s *priv,
                             FAR uint8_t *byte, uint32_t command,
                             bool read, bool address)
{
  int ret;

  i2c_putreg(priv, I2C_SR_OFF, I2C_TX_DONE | I2C_RX_READY | I2C_ERRORS);
  if (!read)
    {
      i2c_putreg(priv, I2C_DBR_OFF, *byte);
    }

  i2c_putreg(priv, I2C_TCR_OFF, command | I2C_TRANSFER);
  ret = i2c_wait_status(priv, read ? I2C_RX_READY : I2C_TX_DONE, true, address);
  if (ret == OK && read)
    {
      *byte = (uint8_t)i2c_getreg(priv, I2C_DBR_OFF);
    }

  return ret;
}

static int i2c_validate(FAR struct i2c_msg_s *m, int count)
{
  if (!m || count < 1)
    {
      return -EINVAL;
    }

  for (int i = 0; i < count; i++)
    {
      if (m[i].length < 0 || (m[i].length && !m[i].buffer) ||
          m[i].frequency < 50000 || m[i].frequency > 400000)
        {
          return -EINVAL;
        }

      if (m[i].flags & ~(I2C_M_READ | I2C_M_NOSTART | I2C_M_NOSTOP))
        {
          return -ENOTSUP;
        }

      if (m[i].addr > 127)
        {
          return -EINVAL;
        }

      if ((m[i].flags & I2C_M_NOSTART) &&
          (!i || !m[i].length || m[i].addr != m[i - 1].addr ||
           ((m[i].flags ^ m[i - 1].flags) & I2C_M_READ)))
        {
          return -EINVAL;
        }

      if (i && ((m[i - 1].flags & I2C_M_NOSTOP) ||
                (m[i].flags & I2C_M_NOSTART)) &&
          m[i].frequency != m[i - 1].frequency)
        {
          return -EINVAL;
        }
    }

  return (m[count - 1].flags & I2C_M_NOSTOP) ? -ENOTSUP : OK;
}

static int sf57_i2c_transfer(FAR struct i2c_master_s *dev,
                             FAR struct i2c_msg_s *m, int count)
{
  FAR struct sf57_i2c_priv_s *priv = (FAR struct sf57_i2c_priv_s *)dev;
  bool active = false;
  int ret;

  ret = i2c_validate(m, count);
  if (ret < 0)
    {
      return ret;
    }

  ret = nxmutex_lock(&priv->lock);
  if (ret < 0)
    {
      return ret;
    }

  for (int i = 0; i < count && ret == OK; i++)
    {
      bool read = (m[i].flags & I2C_M_READ) != 0;
      bool continuation = i + 1 < count && (m[i + 1].flags & I2C_M_NOSTART);
      bool stop = !(m[i].flags & I2C_M_NOSTOP) && !continuation;

      if (!active)
        {
          i2c_putreg(priv, I2C_SR_OFF, I2C_ERRORS | I2C_TX_DONE | I2C_RX_READY);
          ret = i2c_wait_status(priv, I2C_BUSY, false, false);
          if (ret < 0)
            {
              break;
            }

          i2c_speed(priv, m[i].frequency);
        }

      if (!(m[i].flags & I2C_M_NOSTART))
        {
          uint8_t addr = (uint8_t)((m[i].addr << 1) | read);
          ret = i2c_byte_transfer(priv, &addr,
                                  I2C_START | (!m[i].length && stop ? I2C_STOP : 0),
                                  false, true);
        }

      for (ssize_t j = 0; j < m[i].length && ret == OK; j++)
        {
          bool last = j + 1 == m[i].length;
          uint32_t cmd = last && stop ? I2C_STOP : 0;
          if (read && last && !continuation)
            {
              cmd |= I2C_NACK;
            }

          ret = i2c_byte_transfer(priv, &m[i].buffer[j], cmd, read, false);
        }

      if (ret == OK && stop)
        {
          ret = i2c_wait_status(priv, I2C_BUSY, false, false);
        }

      active = !stop;
    }

  if (ret < 0)
    {
      i2c_putreg(priv, I2C_SR_OFF, I2C_ERRORS | I2C_TX_DONE | I2C_RX_READY);
      if (ret != -EAGAIN && (i2c_getreg(priv, I2C_SR_OFF) & I2C_BUSY))
        {
          i2c_putreg(priv, I2C_TCR_OFF, I2C_MASTER_ABORT);
          i2c_wait_status(priv, I2C_BUSY, false, false);
        }

      i2c_putreg(priv, I2C_CR_OFF, 0);
      i2c_putreg(priv, I2C_SR_OFF, I2C_ERRORS | I2C_TX_DONE | I2C_RX_READY);
      i2c_putreg(priv, I2C_CR_OFF, I2C_ENABLE);
    }

  nxmutex_unlock(&priv->lock);
  return ret;
}

static const struct i2c_ops_s g_i2c_ops =
{
  .transfer = sf57_i2c_transfer
};

#ifdef CONFIG_SF57_I2C1
static struct sf57_i2c_priv_s g_i2c1 =
{
  .dev         = { .ops = &g_i2c_ops },
  .base        = SF57_I2C1_BASE,
  .rcc_esr     = SF57_RCC_ESR1,
  .rcc_bit     = SF57_RCC_I2C1,
  .scl_func    = SF57_FREEIO_I2C1_SCL,
  .sda_func    = SF57_FREEIO_I2C1_SDA,
  .default_scl = CONFIG_SF57_I2C1_SCL_PIN,
  .default_sda = CONFIG_SF57_I2C1_SDA_PIN,
  .default_hz  = CONFIG_SF57_I2C1_FREQ,
  .lock        = NXMUTEX_INITIALIZER,
};
#endif

#ifdef CONFIG_SF57_I2C2
static struct sf57_i2c_priv_s g_i2c2 =
{
  .dev         = { .ops = &g_i2c_ops },
  .base        = SF57_I2C2_BASE,
  .rcc_esr     = SF57_RCC_ESR1,
  .rcc_bit     = SF57_RCC_I2C2,
  .scl_func    = SF57_FREEIO_I2C2_SCL,
  .sda_func    = SF57_FREEIO_I2C2_SDA,
  .default_scl = CONFIG_SF57_I2C2_SCL_PIN,
  .default_sda = CONFIG_SF57_I2C2_SDA_PIN,
  .default_hz  = CONFIG_SF57_I2C2_FREQ,
  .lock        = NXMUTEX_INITIALIZER,
};
#endif

#ifdef CONFIG_SF57_I2C3
static struct sf57_i2c_priv_s g_i2c3 =
{
  .dev         = { .ops = &g_i2c_ops },
  .base        = SF57_I2C3_BASE,
  .rcc_esr     = SF57_RCC_ESR2,
  .rcc_bit     = SF57_RCC_I2C3,
  .scl_func    = SF57_FREEIO_I2C3_SCL,
  .sda_func    = SF57_FREEIO_I2C3_SDA,
  .default_scl = CONFIG_SF57_I2C3_SCL_PIN,
  .default_sda = CONFIG_SF57_I2C3_SDA_PIN,
  .default_hz  = CONFIG_SF57_I2C3_FREQ,
  .lock        = NXMUTEX_INITIALIZER,
};
#endif

#ifdef CONFIG_SF57_I2C4
static struct sf57_i2c_priv_s g_i2c4 =
{
  .dev         = { .ops = &g_i2c_ops },
  .base        = SF57_I2C4_BASE,
  .rcc_esr     = SF57_RCC_ESR2,
  .rcc_bit     = SF57_RCC_I2C4,
  .scl_func    = SF57_FREEIO_I2C4_SCL,
  .sda_func    = SF57_FREEIO_I2C4_SDA,
  .default_scl = CONFIG_SF57_I2C4_SCL_PIN,
  .default_sda = CONFIG_SF57_I2C4_SDA_PIN,
  .default_hz  = CONFIG_SF57_I2C4_FREQ,
  .lock        = NXMUTEX_INITIALIZER,
};
#endif

static FAR struct sf57_i2c_priv_s *sf57_i2c_lookup(int bus)
{
  switch (bus)
    {
#ifdef CONFIG_SF57_I2C1
      case 1: return &g_i2c1;
#endif
#ifdef CONFIG_SF57_I2C2
      case 2: return &g_i2c2;
#endif
#ifdef CONFIG_SF57_I2C3
      case 3: return &g_i2c3;
#endif
#ifdef CONFIG_SF57_I2C4
      case 4: return &g_i2c4;
#endif
      default: return NULL;
    }
}

FAR struct i2c_master_s *sf57_i2c_initialize_pins(int bus, unsigned scl,
                                                  unsigned sda,
                                                  uint32_t default_hz)
{
  FAR struct sf57_i2c_priv_s *priv = sf57_i2c_lookup(bus);

  if (priv == NULL || scl >= SF57_GPIO_COUNT || sda >= SF57_GPIO_COUNT ||
      scl == sda)
    {
      return NULL;
    }

  if (priv->initialized)
    {
      return &priv->dev;
    }

  putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
  putreg32(priv->rcc_bit, priv->rcc_esr);

  if (sf57_pinmux_set_freeio(scl, priv->scl_func, SF57_PULLUP) < 0 ||
      sf57_pinmux_set_freeio(sda, priv->sda_func, SF57_PULLUP) < 0)
    {
      return NULL;
    }

  i2c_putreg(priv, I2C_IER_OFF, 0);
  i2c_speed(priv, default_hz ? default_hz : I2C_SPEED_STANDARD);
  priv->initialized = true;
  return &priv->dev;
}

FAR struct i2c_master_s *sf57_i2c_initialize(int bus)
{
  FAR struct sf57_i2c_priv_s *priv = sf57_i2c_lookup(bus);
  if (priv == NULL)
    {
      return NULL;
    }

  return sf57_i2c_initialize_pins(bus, priv->default_scl, priv->default_sda,
                                   priv->default_hz);
}

#ifdef CONFIG_SF57_I2C1
FAR struct i2c_master_s *sf57_i2c1_initialize(unsigned scl, unsigned sda)
{
  return sf57_i2c_initialize_pins(1, scl, sda, CONFIG_SF57_I2C1_FREQ);
}
#endif

#endif /* CONFIG_SF57_I2C */
