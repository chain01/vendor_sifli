/* SPDX-FileCopyrightText: 2026 SiFli Technologies(Nanjing) Co., Ltd
 * SPDX-License-Identifier: Apache-2.0
 *
 * NuttX port of SiFli-EPD-Platform bb73797 project/dfu/dfu_display.c
 * and boards/sf32lb57-epd-gyd7n6. Native FB, GPIO and I2C interfaces.
 * The generated INIT/DU data in sf57_epd_waveform.h is unchanged.
 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <nuttx/video/fb.h>
#include <arch/board/sf57_epd.h>
#include <arch/chip/perf.h>
#include <arch/chip/peripherals.h>
#include <arch/chip/tcon.h>
#include <errno.h>
#include <string.h>
#include "sf57_epd_waveform.h"

#define WIDTH          SF57_TCON_ROWS
#define HEIGHT         SF57_TCON_COLS
#define PIXELS         (WIDTH * HEIGHT)
#define PANEL_OE       26
#define PANEL_GMODE    39
#define TPS_WAKEUP     42
#define TPS_PWRCOM     43
#define TPS_PWRUP      44
#define FL_ENABLE      53
#define TPS_ADDR       0x68
#define TPS_PG         0x0f
#define TPS_ALL        0xfa
#define TPS_REVID      0x10
#define FL_ADDR        0x36
#define REFRESH_LIMIT  24
#define VCOM_CODE      (CONFIG_SF57_EPD_VCOM_MV / 10)

_Static_assert(CONFIG_SF57_EPD_VCOM_MV % 10 == 0, "VCOM step is 10 mV");

/* SF32LB57 FreeIO LCDC1_TCON_* function numbers. PA34 is GPADC and
 * PA35/36 are USB. GMODE remains GPIO throughout the scan.
 */

static const uint8_t g_bus[][2] =
{
  {24, 123}, {25, 125}, {26, 126}, {27, 124}, /* CLK, LE, OE, SPH */
  {28, 127}, {29, 128}, {30, 129}, {31, 130},
  {32, 131}, {33, 132}, {37, 133}, {38, 134},
  {40, 122}, {41, 121}                        /* CPV, STV */
};

static mutex_t g_lock = NXMUTEX_INITIALIZER;
static struct i2c_master_s *g_bus1;
static struct sf57_epd_status_s g_status;
static uint8_t *g_canvas; /* Y8 portrait framebuffer owned by the client */
static uint8_t *g_scan;   /* LCDC L8 index = (old_white << 1) | new_white */
static unsigned int g_partials;

static void delay_ms(unsigned int ms)
{
  /* Preserve the rail sequencing delays even on an interrupted sleep. */

  clock_t start = clock_systime_ticks();
  clock_t ticks = MSEC2TICK(ms) + 1;
  clock_t elapsed;

  while ((elapsed = clock_systime_ticks() - start) < ticks)
    {
      nxsig_usleep(TICK2USEC(ticks - elapsed));
    }
}

static int write_reg(uint8_t addr, uint8_t reg, uint8_t value)
{
  uint8_t data[] = {reg, value};
  struct i2c_msg_s msg =
  {
    .frequency = CONFIG_SF57_I2C1_FREQ, .addr = addr,
    .buffer = data, .length = sizeof(data)
  };

  return I2C_TRANSFER(g_bus1, &msg, 1);
}

static int read_tps(uint8_t reg, uint8_t *value)
{
  struct i2c_msg_s msg[2] =
  {
    {.frequency = CONFIG_SF57_I2C1_FREQ, .addr = TPS_ADDR,
     .flags = I2C_M_NOSTOP, .buffer = &reg, .length = 1},
    {.frequency = CONFIG_SF57_I2C1_FREQ, .addr = TPS_ADDR,
     .flags = I2C_M_READ, .buffer = value, .length = 1}
  };

  return I2C_TRANSFER(g_bus1, msg, 2);
}

static void bus_idle(void)
{
  sf57_pinmux_set_output(PANEL_GMODE, false);
  for (unsigned int i = 0; i < sizeof(g_bus) / sizeof(g_bus[0]); i++)
    {
      sf57_pinmux_set_output(g_bus[i][0], false);
    }
}

static int tps_wake(void)
{
  uint8_t id;
  int ret;

  g_status.pmic = 0;
  delay_ms(10);
  sf57_pinmux_set_output(TPS_WAKEUP, true);
  delay_ms(10);
  ret = read_tps(TPS_REVID, &id);
  if (ret < 0)
    {
      return ret;
    }

  if ((id & 15) != 5 && (id & 15) != 6)
    {
      return -ENODEV;
    }

  g_status.pmic = id;
  return OK;
}

static int rails_good(void)
{
  uint8_t pg;
  int ret = read_tps(TPS_PG, &pg);

  if (ret < 0)
    {
      return ret;
    }

  return (pg & TPS_ALL) == TPS_ALL ? OK : -EHOSTDOWN;
}

static int power_up(void)
{
  /* WAKEUP resets volatile registers. Never set VCOM2.PROG or write
   * EEPROM. VGL, VNEG, VGH, VPOS up, reverse down.
   */

  static const uint8_t sequence[][2] =
  {
    {0x09, 0xb1}, {0x0a, 0x00}, {0x0b, 0x4e}, {0x0c, 0x84},
    {0x02, 0x03}, {0x03, VCOM_CODE & 255}, {0x04, VCOM_CODE >> 8}
  };

  uint8_t value;
  int ret = tps_wake();

  if (ret < 0)
    {
      return ret;
    }

  for (unsigned int i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++)
    {
      uint8_t reg = sequence[i][0];
      ret = write_reg(TPS_ADDR, reg, sequence[i][1]);
      if (ret < 0)
        {
          return ret;
        }

      ret = read_tps(reg, &value);
      if (ret < 0 || value != sequence[i][1])
        {
          return ret < 0 ? ret : -EIO;
        }
    }

  /* On MainBoard V1.1 PA52 is TF_PWR_EN. Read power-good over I2C. */

  sf57_pinmux_set_output(TPS_PWRUP, true);
  clock_t start = clock_systime_ticks();
  do
    {
      ret = rails_good();
      if (ret == OK)
        {
          sf57_pinmux_set_output(TPS_PWRCOM, true);
          delay_ms(10);
          return OK;
        }

      if (ret != -EHOSTDOWN)
        {
          return ret;
        }

      delay_ms(2);
    }
  while (clock_systime_ticks() - start < MSEC2TICK(120));

  return -ETIMEDOUT;
}

static void power_down(void)
{
  sf57_pinmux_set_output(PANEL_OE, false);
  sf57_pinmux_set_output(PANEL_GMODE, false);
  sf57_tcon_end();
  up_udelay(20);
  sf57_pinmux_set_output(TPS_PWRCOM, false);
  delay_ms(10);
  sf57_pinmux_set_output(TPS_PWRUP, false);
  delay_ms(150);
  sf57_pinmux_set_output(TPS_WAKEUP, false);
  bus_idle();
}

static int scan_wave(const dfu_wave_zone_t *zones, unsigned int count)
{
  const dfu_wave_zone_t *zone = zones;
  int ret;

  /* R42 is fixed on V1.1. Select the configured ambient band instead of
   * treating the voltage at the TS pin as a measured panel temperature.
   */

  for (unsigned int i = 1; i < count &&
       CONFIG_SF57_EPD_TEMP_C >= zones[i].minimum; i++)
    {
      zone = &zones[i];
    }

  sf57_tcon_clean(g_scan);
  for (unsigned int i = 0; i < zone->count; i++)
    {
      const dfu_wave_run_t *run = &dfu_wave_runs[zone->offset + i];
      for (unsigned int j = 0; j < run->frames; j++)
        {
          ret = rails_good();
          if (ret < 0)
            {
              return ret;
            }

          sf57_pinmux_set_output(PANEL_GMODE, false);
          up_udelay(1);
          sf57_pinmux_set_output(PANEL_GMODE, true);
          ret = sf57_tcon_frame(run->codes);
          if (ret < 0)
            {
              return ret;
            }

          g_status.frames++;
        }
    }

  return OK;
}

static bool stage_pixels(const struct fb_area_s *area)
{
  bool dirty = false;

  /* Portrait (x,y) maps to panel (y,683-x). Preserve all pixels outside
   * the requested region, even if the user has drawn more into fbmem.
   */

  for (unsigned int x = area->x; x < area->x + area->w; x++)
    {
      uint8_t *row = g_scan + (WIDTH - 1 - x) * HEIGHT;
      for (unsigned int y = area->y; y < area->y + area->h; y++)
        {
          uint8_t white = g_canvas[y * WIDTH + x] >= 128;
          row[y] = (row[y] & 2) | white;
          dirty |= (row[y] >> 1) != white;
        }
    }

  return dirty;
}

static int refresh(bool clear)
{
  int ret = sf57_tcon_begin(g_scan);

  if (ret < 0)
    {
      return ret;
    }

  for (unsigned int i = 0; i < sizeof(g_bus) / sizeof(g_bus[0]); i++)
    {
      unsigned int pin = g_bus[i][0];
      sf57_pinmux_set_input(pin);
      ret = sf57_pinmux_set_freeio(pin, g_bus[i][1], 0);
      if (ret < 0)
        {
          goto out;
        }
    }

  ret = power_up();
  if (ret < 0)
    {
      goto out;
    }

  if (clear)
    {
      bool black = false;
      ret = scan_wave(dfu_wave_init, sizeof(dfu_wave_init) /
                                     sizeof(dfu_wave_init[0]));
      if (ret < 0)
        {
          goto out;
        }

      g_status.clears++;
      for (unsigned int i = 0; i < PIXELS; i++)
        {
          g_scan[i] |= 2;
          black |= g_scan[i] == 2;
        }

      if (!black)
        {
          goto out;
        }
    }

  ret = scan_wave(dfu_wave_du, sizeof(dfu_wave_du) / sizeof(dfu_wave_du[0]));

out:
  power_down();
  return ret;
}

static int update(struct fb_vtable_s *fb, const struct fb_area_s *area)
{
  int ret;

  if (!area || !area->w || !area->h || area->x + area->w > WIDTH ||
      area->y + area->h > HEIGHT)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  bool dirty = stage_pixels(area);
  if (dirty || !g_status.known)
    {
      bool clear = !g_status.known || g_partials >= REFRESH_LIMIT;
      ret = sf57_perf_lock();
      if (ret == OK)
        {
          ret = refresh(clear);
          sf57_perf_unlock();
        }

      g_status.last_error = ret;
      g_status.known = ret == OK;
      if (ret == OK)
        {
          g_status.updates++;
          g_partials = clear ? 0 : g_partials + 1;
          for (unsigned int i = 0; i < PIXELS; i++)
            {
              g_scan[i] = (g_scan[i] & 1) * 3;
            }
        }
      else
        {
          /* Retain desired pixels. Next update must start from INIT. */

          g_status.errors++;
        }
    }

  nxmutex_unlock(&g_lock);
  return ret;
}

static int video_info(struct fb_vtable_s *fb, struct fb_videoinfo_s *v)
{
  *v = (struct fb_videoinfo_s)
    {
      .fmt = FB_FMT_Y8, .xres = WIDTH, .yres = HEIGHT, .nplanes = 1
    };
  return OK;
}

static int plane_info(struct fb_vtable_s *fb, int plane,
                      struct fb_planeinfo_s *p)
{
  if (plane != 0)
    {
      return -EINVAL;
    }

  *p = (struct fb_planeinfo_s)
    {
      .fbmem = g_canvas, .fblen = PIXELS, .stride = WIDTH, .bpp = 8,
      .xres_virtual = WIDTH, .yres_virtual = HEIGHT
    };
  return OK;
}

static struct fb_vtable_s g_fb =
{
  .getvideoinfo = video_info,
  .getplaneinfo = plane_info,
  .updatearea = update
};

int sf57_epd_initialize(struct i2c_master_s *i2c)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_bus1)
    {
      ret = g_bus1 == i2c ? OK : -EBUSY;
      goto out;
    }

  sf57_pinmux_set_output(FL_ENABLE, false);
  sf57_pinmux_set_output(TPS_PWRCOM, false);
  sf57_pinmux_set_output(TPS_PWRUP, false);
  sf57_pinmux_set_output(TPS_WAKEUP, false);
  bus_idle();
  if (!i2c)
    {
      ret = -ENODEV;
      goto out;
    }

  g_canvas = kmm_memalign(32, PIXELS * 2);
  if (!g_canvas)
    {
      ret = -ENOMEM;
      goto out;
    }

  g_scan = g_canvas + PIXELS;
  ret = fb_register_device(0, 0, &g_fb);
  if (ret < 0)
    {
      kmm_free(g_canvas);
      g_scan = g_canvas = NULL;
      goto out;
    }

  memset(g_canvas, 255, PIXELS);
  memset(g_scan, 3, PIXELS);
  g_bus1 = i2c;

out:
  nxmutex_unlock(&g_lock);
  return ret;
}

int sf57_epd_status(struct sf57_epd_status_s *status, bool probe)
{
  int ret;

  if (!status || !g_bus1)
    {
      return !status ? -EINVAL : -ENODEV;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (probe)
    {
      /* Read REVID without ever enabling PWRUP or VCOM. */

      ret = tps_wake();
      sf57_pinmux_set_output(TPS_WAKEUP, false);
    }

  *status = g_status;
  nxmutex_unlock(&g_lock);
  return ret;
}

int sf57_epd_light(unsigned int percent)
{
  unsigned int level;
  int ret;

  if (percent > 100 || !g_bus1)
    {
      return percent > 100 ? -EINVAL : -ENODEV;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (percent)
    {
      /* Mixed warm/cool, limited to the platform's 54% of 1024.
       * The high byte latches the complete 11-bit brightness.
       */

      level = (percent * percent * 553u + 9999u) / 10000u;
      if (!g_status.light)
        {
          sf57_pinmux_set_output(FL_ENABLE, true);
          delay_ms(1);
          ret = write_reg(FL_ADDR, 0x02, 0x14);
          if (ret == OK) ret = write_reg(FL_ADDR, 0x03, (19 << 3) | 6);
          if (ret == OK) ret = write_reg(FL_ADDR, 0x05, 0x40);
        }

      if (ret == OK) ret = write_reg(FL_ADDR, 0x06, level & 7);
      if (ret == OK) ret = write_reg(FL_ADDR, 0x07, level >> 3);
      if (ret == OK) ret = write_reg(FL_ADDR, 0x02, 0x15);
    }

  if (!percent || ret < 0)
    {
      sf57_pinmux_set_output(FL_ENABLE, false);
      percent = 0;
    }

  g_status.light = percent;
  nxmutex_unlock(&g_lock);
  return ret;
}
