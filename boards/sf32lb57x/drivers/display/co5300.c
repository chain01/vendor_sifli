/* SPDX-License-Identifier: Apache-2.0 */
/* CO5300 390x450 portrait module on a SiFli LCDC QSPI bus. */

#include <nuttx/arch.h>
#include <nuttx/kmalloc.h>
#include <nuttx/lcd/lcd.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <arch/chip/lcdc.h>
#include <errno.h>
#include <string.h>
#include <syslog.h>
#include "co5300.h"

#define XRES         390
#define YRES         450
#define WRITE_REG(r) (0x02000000u | ((r) << 8))
#define READ_REG(r)  (0x03000000u | ((r) << 8))
#define WRITE_RAM_1LANE 0x02002c00u
#define WRITE_RAM_4LANE 0x32002c00u
#define CASET        0x2a
#define RASET        0x2b
#define READ_RAM     0x2e
#define READ_POWER   0x0a
#define DISP_ON      0x29
#define DISP_OFF     0x28
#define BRIGHTNESS   0x51
#define READ_BRIGHT  0x52

static mutex_t g_lock = NXMUTEX_INITIALIZER;
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
static uint16_t *g_frame;
static bool g_resync;
#else
static bool g_ready;
#endif
static uint16_t g_run[XRES];

static inline uint32_t write_ram_cmd(void)
{
  return sf57_lcdc_is_single_data() ? WRITE_RAM_1LANE : WRITE_RAM_4LANE;
}

static int window(unsigned int x0, unsigned int y0,
                  unsigned int x1, unsigned int y1)
{
  int ret = sf57_lcdc_write(WRITE_REG(CASET), (x0 << 16) | x1, 4);
  if (ret == OK)
    {
      ret = sf57_lcdc_write(WRITE_REG(RASET), (y0 << 16) | y1, 4);
    }

  return ret;
}

#ifdef CONFIG_SF57_CO5300_SHADOW_FB
static int flush(unsigned int x0, unsigned int y0,
                 unsigned int x1, unsigned int y1)
{
  /* This module accepts 2x2-aligned writes. Keep the other pixels in an
   * edge pair intact when a client updates a single pixel or odd rectangle.
   */

  x0 &= ~1u;
  y0 &= ~1u;
  x1 |= 1u;
  y1 |= 1u;
  int ret = window(x0, y0, x1, y1);
  if (ret == OK)
    {
      ret = sf57_lcdc_blit(write_ram_cmd(), &g_frame[y0 * XRES + x0],
                           x1 - x0 + 1, y1 - y0 + 1, XRES * 2);
    }

  return ret;
}
#endif

static int putarea(struct lcd_dev_s *dev, fb_coord_t y0, fb_coord_t y1,
                   fb_coord_t x0, fb_coord_t x1, const uint8_t *data,
                   fb_coord_t stride)
{
  unsigned int w;
  unsigned int h;
  size_t bytes;
  int ret;

  if (!data || x0 > x1 || y0 > y1 || (unsigned int)x1 >= XRES ||
      (unsigned int)y1 >= YRES || (unsigned int)x0 >= XRES ||
      (unsigned int)y0 >= YRES)
    {
      return -EINVAL;
    }

  w = x1 - x0 + 1;
  h = y1 - y0 + 1;
  bytes = w * sizeof(uint16_t);
  if ((size_t)stride < bytes)
    {
      return -EINVAL;
    }

#ifndef CONFIG_SF57_CO5300_SHADOW_FB
  if ((((unsigned int)x0 | (unsigned int)y0 | w | h) & 1u) != 0 ||
      (((uintptr_t)data | (uintptr_t)stride) & 3u) != 0)
    {
      return -EINVAL;
    }
#endif

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

#ifdef CONFIG_SF57_CO5300_SHADOW_FB
  if (g_frame == NULL)
    {
      nxmutex_unlock(&g_lock);
      return -ENODEV;
    }

  for (unsigned int y = y0; y <= (unsigned int)y1; y++)
    {
      memcpy(&g_frame[y * XRES + x0], data, bytes);
      if (y != (unsigned int)y1)
        {
          data += stride;
        }
    }

  ret = g_resync ? flush(0, 0, XRES - 1, YRES - 1) : flush(x0, y0, x1, y1);
  g_resync = ret < 0;
#else
  if (!g_ready)
    {
      nxmutex_unlock(&g_lock);
      return -ENODEV;
    }

  ret = window(x0, y0, x1, y1);
  if (ret == OK)
    {
      ret = sf57_lcdc_blit(write_ram_cmd(), (const uint16_t *)data,
                           w, h, stride);
    }
#endif

  nxmutex_unlock(&g_lock);
  return ret;
}

static int putrun(struct lcd_dev_s *dev, fb_coord_t row, fb_coord_t col,
                  const uint8_t *data, size_t count)
{
  if ((unsigned int)col >= XRES || count == 0 || count > XRES - col)
    {
      return -EINVAL;
    }

  return putarea(dev, row, row, col, col + count - 1, data, count * 2);
}

static int getrun(struct lcd_dev_s *dev, fb_coord_t row, fb_coord_t col,
                  uint8_t *out, size_t count)
{
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
  int ret;

  if (!out || (unsigned int)row >= YRES || (unsigned int)col >= XRES ||
      count == 0 || count > XRES - col)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      return ret;
    }

  /* GRAM is compressed internally. Its RAMRD response cannot reproduce
   * every logical RGB565 color. Keep the standard API lossless.
   */

  if (g_frame == NULL)
    {
      ret = -ENODEV;
    }
  else if (g_resync)
    {
      ret = flush(0, 0, XRES - 1, YRES - 1);
      g_resync = ret < 0;
    }

  if (ret == OK)
    {
      memcpy(out, &g_frame[row * XRES + col], count * sizeof(uint16_t));
    }

  nxmutex_unlock(&g_lock);
  return ret;
#else
  (void)dev;
  (void)row;
  (void)col;
  (void)out;
  (void)count;
  return -ENOTSUP;
#endif
}

static int getvideo(struct lcd_dev_s *dev, struct fb_videoinfo_s *info)
{
  if (!info)
    {
      return -EINVAL;
    }

  *info = (struct fb_videoinfo_s)
    {
      .fmt = FB_FMT_RGB16_565, .xres = XRES, .yres = YRES, .nplanes = 1
    };
  return OK;
}

static int getplane(struct lcd_dev_s *dev, unsigned int plane,
                    struct lcd_planeinfo_s *info)
{
  if (plane != 0 || !info)
    {
      return -EINVAL;
    }

  *info = (struct lcd_planeinfo_s)
    {
      .putrun = putrun, .putarea = putarea, .getrun = getrun,
      .buffer = (uint8_t *)g_run, .bpp = 16, .dev = dev
    };
  return OK;
}

static int read_byte(unsigned int reg)
{
  uint32_t val;
  int ret = nxmutex_lock(&g_lock);
  if (ret == OK)
    {
      ret = sf57_lcdc_read(READ_REG(reg), 1, &val);
      nxmutex_unlock(&g_lock);
    }

  return ret < 0 ? ret : (int)(val & 0xff);
}

static int getpower(struct lcd_dev_s *dev)
{
  int val = read_byte(READ_POWER);
  return val < 0 ? val : ((val & 4) ? CONFIG_LCD_MAXPOWER : 0);
}

static int setpower(struct lcd_dev_s *dev, int power)
{
  int ret;
  if (power < 0 || power > CONFIG_LCD_MAXPOWER)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret == OK)
    {
      ret = sf57_lcdc_write(WRITE_REG(power ? DISP_ON : DISP_OFF), 0, 0);
      nxmutex_unlock(&g_lock);
    }

  return ret;
}

static int getcontrast(struct lcd_dev_s *dev)
{
  int val = read_byte(READ_BRIGHT);
  return val < 0 ? val : (val * CONFIG_LCD_MAXCONTRAST + 127) / 255;
}

static int setcontrast(struct lcd_dev_s *dev, unsigned int val)
{
  int ret;
  if (val > CONFIG_LCD_MAXCONTRAST)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret == OK)
    {
      ret = sf57_lcdc_write(WRITE_REG(BRIGHTNESS),
                            val * 255 / CONFIG_LCD_MAXCONTRAST, 1);
      nxmutex_unlock(&g_lock);
    }

  return ret;
}

static int panel_ioctl(struct lcd_dev_s *dev, int cmd, unsigned long arg)
{
  struct co5300_sample_s *sample = (struct co5300_sample_s *)arg;
  int ret;

  if (cmd != CO5300IOC_SAMPLE)
    {
      return -ENOTTY;
    }

  if (sample == NULL || (unsigned int)sample->x >= XRES ||
      (unsigned int)sample->y >= YRES)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_lock);
  if (ret == OK)
    {
      ret = window(sample->x, sample->y, sample->x, sample->y);
      if (ret == OK)
        {
          ret = sf57_lcdc_read(READ_REG(READ_RAM), 4, &sample->raw);
        }

      nxmutex_unlock(&g_lock);
    }

  return ret;
}

static int getrate(struct lcd_dev_s *dev)
{
  return -ENOTSUP;
}

static int setrate(struct lcd_dev_s *dev, int rate)
{
  return -ENOTSUP;
}

static int getareaalign(struct lcd_dev_s *dev,
                        struct lcddev_area_align_s *align)
{
  if (!align)
    {
      return -EINVAL;
    }

  align->row_start_align = 2;
  align->height_align    = 2;
  align->col_start_align = 2;
  align->width_align     = 2;
  align->buf_align       = 4;
  return OK;
}

static struct lcd_dev_s g_panel =
{
  .getvideoinfo = getvideo,
  .getplaneinfo = getplane,
  .getpower = getpower,
  .setpower = setpower,
  .getcontrast = getcontrast,
  .setcontrast = setcontrast,
  .ioctl = panel_ioctl,
  .getframerate = getrate,
  .setframerate = setrate,
  .getareaalign = getareaalign,
};

int co5300_initialize(struct lcd_dev_s **device)
{
  static const uint8_t setup[][2] =
    {
      {0xfe, 0x20}, {0xf4, 0x5a}, {0xf5, 0x59}, /* vendor access */
      {0xfe, 0x20}, {0xf4, 0xa5}, {0xf5, 0xa5},
      {0xfe, 0x00}, {0xc4, 0x80}, {0x3a, 0x55}, /* QSPI, RGB565 */
      {0x35, 0x00}, {0x53, 0x20}, {0x63, 0xff}
    };
  uint32_t id;
  int ret = sf57_lcdc_read(READ_REG(0x04), 3, &id);
  if (ret < 0)
    {
      return ret;
    }

  syslog(LOG_INFO, "CO5300: RDDID=%06lx (%s, %s)\n",
         (unsigned long)id,
         sf57_lcdc_is_single_data() ? "1-line SPI" : "4-line QSPI",
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
         "shadow FB"
#else
         "direct DMA"
#endif
        );
  if (id != 0x331100)
    {
      return -ENODEV;
    }

#ifdef CONFIG_SF57_CO5300_SHADOW_FB
  g_frame = kmm_memalign(32, XRES * YRES * sizeof(uint16_t));
  if (g_frame == NULL)
    {
      return -ENOMEM;
    }

  g_resync = false;
  memset(g_frame, 0, XRES * YRES * sizeof(uint16_t));
#else
  g_ready = true;
#endif
  for (unsigned int i = 0; i < sizeof(setup) / sizeof(setup[0]); i++)
    {
      ret = sf57_lcdc_write(WRITE_REG(setup[i][0]), setup[i][1], 1);
      if (ret < 0)
        {
          goto failed;
        }
    }

  ret = window(0, 0, XRES - 1, YRES - 1);
  if (ret == OK)
    {
      ret = sf57_lcdc_write(WRITE_REG(0x11), 0, 0); /* Leave sleep. */
    }

  if (ret == OK)
    {
      nxsig_usleep(120000);
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
      ret = flush(0, 0, XRES - 1, YRES - 1);
#else
      uint16_t *strip = kmm_memalign(32, XRES * 10 * sizeof(uint16_t));
      if (strip == NULL)
        {
          ret = -ENOMEM;
        }
      else
        {
          memset(strip, 0, XRES * 10 * sizeof(uint16_t));
          for (unsigned int y = 0; ret == OK && y < YRES; y += 10)
            {
              ret = window(0, y, XRES - 1, y + 9);
              if (ret == OK)
                {
                  ret = sf57_lcdc_blit(write_ram_cmd(), strip,
                                       XRES, 10, XRES * 2);
                }
            }

          kmm_free(strip);
        }
#endif
    }

  if (ret == OK)
    {
      ret = sf57_lcdc_write(WRITE_REG(DISP_ON), 0, 0);
    }

  if (ret == OK)
    {
      nxsig_usleep(70000);
      ret = sf57_lcdc_write(WRITE_REG(BRIGHTNESS), 0xff, 1);
    }

  if (ret == OK)
    {
      ret = read_byte(READ_POWER);
      if (ret >= 0)
        {
          ret = (ret & 4) ? OK : -EIO;
        }
    }

  if (ret == OK)
    {
      *device = &g_panel;
      return OK;
    }

failed:
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
  kmm_free(g_frame);
  g_frame = NULL;
#else
  g_ready = false;
#endif
  return ret;
}

void co5300_uninitialize(void)
{
  nxmutex_lock(&g_lock);
#ifdef CONFIG_SF57_CO5300_SHADOW_FB
  if (g_frame)
    {
      sf57_lcdc_write(WRITE_REG(DISP_OFF), 0, 0);
      kmm_free(g_frame);
      g_frame = NULL;
    }
#else
  if (g_ready)
    {
      sf57_lcdc_write(WRITE_REG(DISP_OFF), 0, 0);
      g_ready = false;
    }
#endif

  nxmutex_unlock(&g_lock);
}
