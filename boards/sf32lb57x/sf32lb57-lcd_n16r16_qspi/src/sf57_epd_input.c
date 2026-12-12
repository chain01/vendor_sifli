/* SPDX-License-Identifier: Apache-2.0 */
/* DevKit-EPD V1.1 FPC2. The SiFli EPD platform's bsp_touch_ft5446.c
 * uses 0x38 on I2C2 despite the schematic's 0x07 annotation.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/signal.h>
#include <arch/board/sf57_epd_input.h>
#include <arch/chip/peripherals.h>
#include <errno.h>

#define CTP_RESET       1
#define CTP_POWER       5
#define FT_CHIP_ID      0xa3
#define FT5446_ID       0x54
#define FT_G_MODE       0xa4
#define FT_MODE_TRIGGER 1
#define FT_TD_STATUS    0x02

static int ft_delay(unsigned usec);

static int ft_read_block(struct i2c_master_s *bus, uint8_t reg,
                         uint8_t *data, int len)
{
  struct i2c_msg_s msgs[] =
  {
    {.frequency = CONFIG_SF57_I2C2_FREQ, .addr = SF57_CTP_ADDR,
     .flags = I2C_M_NOSTOP, .buffer = &reg, .length = 1},
    {.frequency = CONFIG_SF57_I2C2_FREQ, .addr = SF57_CTP_ADDR,
     .flags = I2C_M_READ, .buffer = data, .length = len}
  };

  return I2C_TRANSFER(bus, msgs, 2);
}

/* Read G_MODE directly, as in the SiFli BSP. Do not configure an
 * unrecognized IC on FPC2, or infer presence from the idle touch frame.
 */

static int ft_identify(struct i2c_master_s *bus, uint8_t *id, uint8_t *mode)
{
  int ret = ft_read_block(bus, FT_CHIP_ID, id, 1);
  if (ret < 0) return ret;
  if (*id != FT5446_ID) return -ENODEV;
  ret = ft_read_block(bus, FT_G_MODE, mode, 1);
  if (ret < 0) return ret;
  return *mode <= FT_MODE_TRIGGER ? OK : -EIO;
}

int sf57_epd_touch_configure(struct i2c_master_s *bus, uint16_t *chip)
{
  uint8_t id;
  uint8_t mode;
  if (!bus || !chip) return -EINVAL;
  int ret = ft_identify(bus, &id, &mode);
  if (ret < 0) return ret;

  if (mode != FT_MODE_TRIGGER)
    {
      uint8_t data[] = {FT_G_MODE, FT_MODE_TRIGGER};
      struct i2c_msg_s msg =
      {
        .frequency = CONFIG_SF57_I2C2_FREQ, .addr = SF57_CTP_ADDR,
        .buffer = data, .length = sizeof(data)
      };

      ret = I2C_TRANSFER(bus, &msg, 1);
      if (ret < 0) return ret;
      /* G_MODE may still report the power-on value just after the write. */
      for (unsigned int i = 0; i < 5 && mode != FT_MODE_TRIGGER; i++)
        {
          ret = ft_delay(5000);
          if (ret < 0) return ret;
          ret = ft_read_block(bus, FT_G_MODE, &mode, 1);
          if (ret < 0) return ret;
        }

      if (mode != FT_MODE_TRIGGER) return -EIO;
    }

  *chip = id;
  return OK;
}

int sf57_epd_touch_probe(uint8_t *id, uint8_t *mode, uint8_t *frame)
{
  if (!id || !mode || !frame) return -EINVAL;
  struct i2c_master_s *bus = sf57_i2c_initialize(2);
  if (!bus) return -ENODEV;
  int ret = ft_identify(bus, id, mode);
  if (ret < 0) return ret;
  ret = ft_read_block(bus, FT_TD_STATUS, frame, SF57_CTP_REPORT);
  if (ret < 0) return ret;
  return *mode == FT_MODE_TRIGGER ? OK : -EIO;
}

static int ft_delay(unsigned usec)
{
  int ret;
  do
    {
      ret = nxsig_usleep(usec);
    }
  while (ret == -EINTR);
  return ret;
}

int sf57_epd_touch_reset(bool startup)
{
  /* Assert reset before enabling the independent CTP supply. On recovery
   * PA05 remains high, and only PA01 pulses. Do not touch the EPD PMIC.
   */

  int ret;
  if (startup)
    {
      ret = sf57_pinmux_set_input(SF57_CTP_INT);
      if (ret < 0) return ret;
    }

  ret = sf57_pinmux_set_output(CTP_RESET, false);
  if (ret < 0) return ret;
  if (startup)
    {
      up_udelay(100);
      ret = sf57_pinmux_set_output(CTP_POWER, true);
      if (ret < 0) return ret;
    }

  ret = ft_delay(5000);
  if (ret < 0) return ret;
  ret = sf57_pinmux_set_output(CTP_RESET, true);
  if (ret < 0) return ret;
  return ft_delay(200000);
}
