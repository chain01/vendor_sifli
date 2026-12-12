/* SPDX-License-Identifier: Apache-2.0 */
/* QSPI ribbon wiring on the SF32LB57-LCD N16R16. */

#include <nuttx/arch.h>
#include <nuttx/board.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <arch/board/board.h>
#include <arch/chip/lcdc.h>
#include <arch/chip/peripherals.h>
#include <errno.h>
#include <syslog.h>
#include "aw9523.h"
#include "co5300.h"
#include "sf57_ribbon.h"

#define PANEL_PAD(p) (((p) >= 30 && (p) <= 33) || ((p) >= 37 && (p) <= 39))
#if defined(CONFIG_SF57_SPI1) && (PANEL_PAD(CONFIG_SF57_SPI1_CLK_PIN) || \
    PANEL_PAD(CONFIG_SF57_SPI1_DIO_PIN) || PANEL_PAD(CONFIG_SF57_SPI1_DI_PIN) || \
    PANEL_PAD(CONFIG_SF57_SPI1_CS_PIN))
#  error "Move the expansion SPI1 signals off the QSPI display pads"
#endif
#if defined(CONFIG_SF57_SPI2) && (PANEL_PAD(CONFIG_SF57_SPI2_CLK_PIN) || \
    PANEL_PAD(CONFIG_SF57_SPI2_DIO_PIN) || PANEL_PAD(CONFIG_SF57_SPI2_DI_PIN) || \
    PANEL_PAD(CONFIG_SF57_SPI2_CS_PIN))
#  error "Move the expansion SPI2 signals off the QSPI display pads"
#endif

#define LCD_RESET (1u << 7)   /* P1_7, active low */

static mutex_t g_initlock = NXMUTEX_INITIALIZER;
static struct lcd_dev_s *g_lcd;
static struct i2c_master_s *g_panel_bus;

int sf57_ribbon_reset(struct i2c_master_s *bus, uint8_t mask,
                      unsigned int settle_us)
{
  int ret = aw9523_lock();
  if (ret < 0)
    {
      return ret;
    }

  ret = aw9523_verify_id_locked(bus, SF57_AW9523_ADDR);
  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(bus, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                                      mask, 0);
    }

  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(bus, SF57_AW9523_ADDR, AW9523_REG_LEDMODE1,
                                      mask, mask);
    }

  if (ret == OK)
    {
      ret = aw9523_update_bits_locked(bus, SF57_AW9523_ADDR, AW9523_REG_CFG1,
                                      mask, 0);
    }

  aw9523_unlock();
  if (ret == OK)
    {
      nxsig_usleep(12000);
      ret = aw9523_update_bits(bus, SF57_AW9523_ADDR, AW9523_REG_OUT1,
                               mask, mask);
      if (ret == OK) nxsig_usleep(settle_us);
    }

  return ret;
}

static int panel_reset(struct i2c_master_s *bus)
{
  /* Allow at least 120 ms before Sleep Out, including on warm reboot. */

  return sf57_ribbon_reset(bus, LCD_RESET, 150000);
}

static int reset_panel_only(void)
{
  return g_panel_bus ? panel_reset(g_panel_bus) : -ENODEV;
}

int board_lcd_initialize(void)
{
  static const struct
    {
      uint8_t pin;
      uint8_t function;
      uint8_t drive_ma;
    } base_pins[] =
    {
      {30, SF57_FREEIO_LCDC1_TE,   2}, {31, SF57_FREEIO_LCDC1_CS,   2},
      {33, SF57_FREEIO_LCDC1_CLK, 12}, {39, SF57_FREEIO_LCDC1_D0,   8}
    };
  static const struct
    {
      uint8_t pin;
      uint8_t function;
      uint8_t drive_ma;
    } quad_pins[] =
    {
      {38, SF57_FREEIO_LCDC1_D1,   8}, {37, SF57_FREEIO_LCDC1_D2,   8},
      {32, SF57_FREEIO_LCDC1_D3,   8}
    };
  struct i2c_master_s *bus;
  bool single_data = false;
  int ret = nxmutex_lock(&g_initlock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_lcd != NULL)
    {
      nxmutex_unlock(&g_initlock);
      return OK;
    }

  /* Park D1-D3 safely as inputs while resetting the panel and probing. */
  sf57_pinmux_set_input(32);
  sf57_pinmux_set_input(37);
  sf57_pinmux_set_input(38);

  bus = sf57_i2c_initialize(1);
  ret = bus ? sf57_lcdc_initialize() : -ENODEV;
  for (unsigned int i = 0;
       ret == OK && i < sizeof(base_pins) / sizeof(base_pins[0]); i++)
    {
      ret = sf57_pinmux_set_freeio(base_pins[i].pin,
                                   base_pins[i].function, 0);
      if (ret == OK)
        {
          ret = sf57_pinmux_set_drive(base_pins[i].pin,
                                      base_pins[i].drive_ma);
        }
    }

  if (ret == OK)
    {
      ret = panel_reset(bus);
    }

  if (ret == OK)
    {
#ifdef CONFIG_SF57_LCD_SINGLE_DATA
      single_data = true;
#else
      if (sf57_pinmux_pins_shorted(37, 38))
        {
          syslog(LOG_WARNING,
                 "SF57 LCD: PA37/PA38 shorted (J3 21-22 jumper detected) "
                 "- using 1-line SPI; remove J3 21-22 for 4-line QSPI\n");
          single_data = true;
        }
#endif
      sf57_lcdc_set_single_data(single_data);
      if (!single_data)
        {
          for (unsigned int i = 0;
               ret == OK && i < sizeof(quad_pins) / sizeof(quad_pins[0]);
               i++)
            {
              ret = sf57_pinmux_set_freeio(quad_pins[i].pin,
                                           quad_pins[i].function, 0);
              if (ret == OK)
                {
                  ret = sf57_pinmux_set_drive(quad_pins[i].pin,
                                              quad_pins[i].drive_ma);
                }
            }
        }
    }

  if (ret == OK)
    {
      g_panel_bus = bus;
      ret = co5300_initialize(&g_lcd, reset_panel_only);
    }

  nxmutex_unlock(&g_initlock);
  return ret;
}

struct lcd_dev_s *board_lcd_getdev(int devno)
{
  return devno == 0 ? g_lcd : NULL;
}

void board_lcd_uninitialize(void)
{
  nxmutex_lock(&g_initlock);
  co5300_uninitialize();
  g_panel_bus = NULL;
  g_lcd = NULL;
  nxmutex_unlock(&g_initlock);
}
