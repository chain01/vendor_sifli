/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the public NuttX LCD ioctls, including GRAM reads and stride. */

#include <nuttx/lcd/lcd_dev.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "co5300.h"

#define W 390
#define H 450

static uint16_t pattern(unsigned int x, unsigned int y)
{
  static const uint16_t bars[] =
    {
      0xf800, 0x07e0, 0x001f, 0x07ff, 0xf81f, 0xffe0, 0xffff, 0x2104
    };

  if (x < 3 || x >= W - 3 || y < 3 || y >= H - 3)
    {
      return 0xffff;
    }

  if (x >= 24 && x < W - 24 &&
      ((y >= 24 && y < 56) || (y >= H - 56 && y < H - 24)))
    {
      if (x < 56 || x >= W - 56)
        {
          return y < H / 2 ? (x < W / 2 ? 0xf800 : 0x07e0) :
                             (x < W / 2 ? 0x001f : 0xffe0);
        }
    }

  return y < 75 || y >= H - 75 ? 0x0000 : bars[x * 8 / W];
}

static int draw_pattern(int fd)
{
  uint16_t *pixels = malloc(W * H * sizeof(*pixels));
  struct lcddev_area_s area =
    {
      .row_end = H - 1, .col_end = W - 1, .data = (uint8_t *)pixels
    };
  int ret;

  if (!pixels)
    {
      errno = ENOMEM;
      return -1;
    }

  for (unsigned int y = 0; y < H; y++)
    {
      for (unsigned int x = 0; x < W; x++)
        {
          pixels[y * W + x] = pattern(x, y);
        }
    }

  ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area);
  free(pixels);
  return ret;
}

static int check_pixel(int fd, unsigned int x, unsigned int y, uint16_t want)
{
  uint16_t got = 0xa55a;
  struct lcddev_run_s run =
    {
      .row = y, .col = x, .data = (uint8_t *)&got, .npixels = 1
    };

  if (ioctl(fd, LCDDEVIO_GETRUN, (unsigned long)&run) < 0)
    {
      return -1;
    }

  if (got != want)
    {
      printf("pixel (%u,%u) expected=%04x read=%04x\n", x, y, want, got);
      errno = EIO;
      return -1;
    }

  return 0;
}

static int sample(int fd, unsigned int x, unsigned int y, uint16_t *value)
{
  struct co5300_sample_s s = { .x = x, .y = y };
  if (ioctl(fd, CO5300IOC_SAMPLE, (unsigned long)&s) < 0)
    {
      return -1;
    }

  /* Skip the leading dummy byte. The next two native RAMRD bytes
   * distinguish black and white on this module, independently of the
   * driver's RGB565 backing store.
   */

  *value = (uint16_t)(s.raw >> 8);
  return 0;
}

static int snapshot(int fd)
{
  unsigned int nonzero = 0;
  uint32_t hash = 2166136261u;
  for (unsigned int y = 25; y < H; y += 50)
    {
      for (unsigned int x = 15; x < W; x += 40)
        {
          uint16_t value;
          if (sample(fd, x, y, &value) < 0)
            {
              return -1;
            }

          nonzero += value != 0;
          hash = (hash ^ value) * 16777619u;
        }
    }

  printf("panel RAMRD 90-point signature=%08lx nonzero=%u/90\n",
         (unsigned long)hash, nonzero);
  return 0;
}

static int check_panel(int fd)
{
  /* Swap all 30 tiles, then change just one tile and sample its neighbors.
   * Every assertion below reads the panel over the QSPI data wire.
   */

  enum { TILE_W = W / 5, TILE_H = H / 5 }; /* 78x90: 2x2 aligned */
  uint16_t *tile = malloc(TILE_W * TILE_H * sizeof(*tile));
  struct lcddev_area_s area = { .data = (uint8_t *)tile };
  unsigned int checks = 0;
  int ret = -1;

  if (!tile)
    {
      errno = ENOMEM;
      return -1;
    }

  for (unsigned int pass = 0; pass < 3; pass++)
    {
      for (unsigned int row = 0; row < 5; row++)
        {
          for (unsigned int col = 0; col < 5; col++)
            {
              bool selected = row == 2 && col == 2;
              if (pass == 2 && !selected)
                {
                  continue;
                }

              memset(tile, (row + col + pass) % 2 ? 0xff : 0,
                     TILE_W * TILE_H * sizeof(*tile));
              area.row_start = row * TILE_H;
              area.row_end = area.row_start + TILE_H - 1;
              area.col_start = col * TILE_W;
              area.col_end = area.col_start + TILE_W - 1;
              if (ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area) < 0)
                {
                  goto out;
                }
            }
        }

      for (unsigned int row = 0; row < 5; row++)
        {
          for (unsigned int col = 0; col < 5; col++)
            {
              unsigned int phase = pass == 2 && !(row == 2 && col == 2) ?
                                   1 : pass;
              uint16_t want = (row + col + phase) % 2 ? 0xffff : 0;
              uint16_t got;
              if (sample(fd, col * TILE_W + TILE_W / 2,
                         row * TILE_H + TILE_H / 2, &got) < 0)
                {
                  goto out;
                }

              if (got != want)
                {
                  printf("panel tile row=%u col=%u pass=%u expected=%04x "
                         "read=%04x\n", row, col, pass, want, got);
                  errno = EIO;
                  goto out;
                }

              checks++;
            }
        }
    }

  printf("panel RAMRD black/white %u/%u passed\n", checks, 75u);
  ret = 0;
out:
  free(tile);
  return ret;
}

/* The first two RAMRD bytes after the dummy below were measured at the
 * same position with RGB565 written serially on D0.  Walking a single bit
 * through a pixel catches swapped or bridged quad lanes, including on a
 * panel that displays the black/white checkerboard correctly.
 */

static int check_color_bits(int fd)
{
  static const uint16_t reference[] =
    {
      0x0008, 0x0010, 0x0021, 0x0042, 0x0084, 0x0400, 0x0800, 0x1000,
      0x2000, 0x4100, 0x8200, 0x0800, 0x1000, 0x2100, 0x4200, 0x8400
    };
  uint16_t pixels[16 * 32] __attribute__((aligned(4)));
  struct lcddev_area_s area =
    {
      .row_start = 192, .row_end = 207, .col_start = 160, .col_end = 191,
      .data = (uint8_t *)pixels
    };

  for (unsigned int bit = 0; bit < 16; bit++)
    {
      uint16_t color = 1u << bit;
      uint16_t got;
      for (size_t i = 0; i < sizeof(pixels) / sizeof(pixels[0]); i++)
        {
          pixels[i] = color;
        }

      if (ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area) < 0 ||
          sample(fd, 176, 200, &got) < 0)
        {
          return -1;
        }

      if (got != reference[bit])
        {
          printf("panel RGB565 bit %u expected=%04x read=%04x\n",
                 bit, reference[bit], got);
          errno = EIO;
          return -1;
        }
    }

  printf("panel RGB565 color bits 16/16 passed\n");
  return 0;
}

static int verify(int fd)
{
  static const uint16_t points[][2] =
    {
      {0,0}, {W-1,0}, {0,H-1}, {W-1,H-1},
      {40,40}, {W-40,40}, {40,H-40}, {W-40,H-40},
      {24,220}, {73,220}, {122,220}, {170,220},
      {219,220}, {268,220}, {317,220}, {366,220}
    };
  uint16_t padded[5][11];
  const uint16_t single = 0xad35;
  struct lcddev_area_s area =
    {
      .row_start = 207, .row_end = 211, .col_start = 153, .col_end = 159,
      .stride = sizeof(padded[0]), .data = (uint8_t *)padded
    };
  struct lcddev_run_s run =
    {
      .row = H - 1, .col = W - 1, .npixels = 1, .data = (uint8_t *)&single
    };
  int saved;
  int readval;
  int ret;

  if (ioctl(fd, LCDDEVIO_GETCONTRAST, (unsigned long)&saved) < 0 ||
      ioctl(fd, LCDDEVIO_SETCONTRAST, 63) < 0)
    {
      return -1;
    }

  /* The panel latches brightness on a scan boundary. */
  usleep(40000);
  if (ioctl(fd, LCDDEVIO_GETCONTRAST, (unsigned long)&readval) < 0)
    {
      return -1;
    }

  printf("brightness initial=%d requested=63 read=%d\n", saved, readval);
  if (ioctl(fd, LCDDEVIO_SETCONTRAST, saved) < 0 || readval != 63)
    {
      errno = EIO;
      return -1;
    }

  if (ioctl(fd, LCDDEVIO_SETPOWER, 0) < 0)
    {
      return -1;
    }

  usleep(30000);
  ret = ioctl(fd, LCDDEVIO_GETPOWER, (unsigned long)&readval);
  if (ret == 0)
    {
      printf("display off read=%d\n", readval);
    }
  if (ioctl(fd, LCDDEVIO_SETPOWER, 1) < 0 || ret < 0 || readval != 0)
    {
      errno = EIO;
      return -1;
    }

  usleep(30000);
  if (ioctl(fd, LCDDEVIO_GETPOWER, (unsigned long)&readval) < 0 || readval != 1)
    {
      errno = EIO;
      return -1;
    }

  printf("display on read=%d\n", readval);
  if (check_pixel(fd, points[0][0], points[0][1],
                  pattern(points[0][0], points[0][1])) < 0)
    {
      if (errno == ENOTSUP)
        {
          printf("RGB565 shadow readback skipped (direct DMA mode)\n");
        }
      else
        {
          return -1;
        }
    }
  else
    {
      for (size_t i = 1; i < sizeof(points) / sizeof(points[0]); i++)
        {
          unsigned int x = points[i][0];
          unsigned int y = points[i][1];
          if (check_pixel(fd, x, y, pattern(x, y)) < 0)
            {
              return -1;
            }
        }

      for (unsigned int y = 0; y < 5; y++)
        {
          for (unsigned int x = 0; x < 11; x++)
            {
              padded[y][x] = (0x1327u * (y + 1) + 0x0249u * x) & 0xffff;
            }
        }

      if (ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)&area) < 0 ||
          ioctl(fd, LCDDEVIO_PUTRUN, (unsigned long)&run) < 0)
        {
          return -1;
        }

      for (unsigned int y = 206; y <= 212; y++)
        {
          for (unsigned int x = 152; x <= 160; x++)
            {
              uint16_t want = x >= 153 && x <= 159 && y >= 207 && y <= 211 ?
                              padded[y - 207][x - 153] : pattern(x, y);
              if (check_pixel(fd, x, y, want) < 0)
                {
                  return -1;
                }
            }
        }

      if (check_pixel(fd, W - 1, H - 1, single) < 0 ||
          check_pixel(fd, W - 2, H - 1, pattern(W - 2, H - 1)) < 0)
        {
          return -1;
        }

      /* A rejected update must leave the device usable. */

      run.col = W;
      if (ioctl(fd, LCDDEVIO_PUTRUN, (unsigned long)&run) >= 0 || errno != EINVAL)
        {
          errno = EIO;
          return -1;
        }

      printf("RGB565 81 samples passed (corners, padded stride, neighbors)\n");
    }
  if (check_panel(fd) < 0 || check_color_bits(fd) < 0)
    {
      return -1;
    }

  return draw_pattern(fd);
}

static int show_status(int fd)
{
  struct co5300_status_s raw;
  int power;
  int brightness;
  int ret;
  if (ioctl(fd, LCDDEVIO_GETPOWER, (unsigned long)&power) < 0 ||
      ioctl(fd, LCDDEVIO_GETCONTRAST, (unsigned long)&brightness) < 0)
    {
      return -1;
    }

  if (power < 0 || brightness < 0)
    {
      errno = power < 0 ? -power : -brightness;
      return -1;
    }

  printf("panel power=%d brightness=%d\n", power, brightness);
  if (ioctl(fd, CO5300IOC_STATUS, (unsigned long)&raw) < 0)
    {
      return -1;
    }

  printf("panel RDDID=%06lx RDDPM=%02lx RDBRIGHT=%02lx\n",
         (unsigned long)raw.id, (unsigned long)raw.power,
         (unsigned long)raw.brightness);
  printf("panel recoveries=%lu failed=%lu\n",
         (unsigned long)raw.recoveries, (unsigned long)raw.failed);
  ret = snapshot(fd);
  if (ret == 0 && (raw.id != CO5300_PANEL_ID ||
                   power == 0 || brightness == 0))
    {
      puts(raw.id != CO5300_PANEL_ID ? "panel ID readback failed" :
                                       "panel not lit");
      errno = EIO;
      return -1;
    }

  return ret;
}

int main(int argc, char **argv)
{
  struct fb_videoinfo_s video;
  int fd;
  int ret;

  if (argc != 2 || (strcmp(argv[1], "pattern") && strcmp(argv[1], "verify") &&
                    strcmp(argv[1], "sample") && strcmp(argv[1], "status")))
    {
      fprintf(stderr, "Usage: lcdtest pattern|verify|sample|status\n");
      return EXIT_FAILURE;
    }

  fd = open("/dev/lcd0", O_RDWR);
  if (fd < 0)
    {
      perror("/dev/lcd0");
      return EXIT_FAILURE;
    }

  ret = ioctl(fd, LCDDEVIO_GETVIDEOINFO, (unsigned long)&video);
  if (ret == 0)
    {
      printf("/dev/lcd0 %ux%u format=%u\n", video.xres, video.yres, video.fmt);
      if (video.xres != W || video.yres != H || video.fmt != FB_FMT_RGB16_565)
        {
          errno = EINVAL;
          ret = -1;
        }
    }

  if (ret == 0)
    {
      if (!strcmp(argv[1], "status"))
        {
          ret = show_status(fd);
        }
      else
        {
          ret = !strcmp(argv[1], "sample") ? snapshot(fd) : draw_pattern(fd);
        }
    }

  if (ret == 0 && !strcmp(argv[1], "verify"))
    {
      ret = verify(fd);
    }

  if (ret < 0)
    {
      perror("lcdtest");
    }

  printf("lcdtest %s %s\n", argv[1], ret == 0 ? "PASS" : "FAIL");
  close(fd);
  return ret == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
