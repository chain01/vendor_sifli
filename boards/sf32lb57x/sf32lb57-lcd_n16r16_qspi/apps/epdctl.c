/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/video/fb.h>
#include <arch/board/sf57_epd.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>

#include "epd_demo.h"

static int pattern(const char *name)
{
  struct fb_planeinfo_s plane = {0};
  struct fb_videoinfo_s info;
  int fd = open("/dev/fb0", O_RDWR);
  int ret = OK;

  if (fd < 0)
    {
      return -errno;
    }

  if (ioctl(fd, FBIOGET_VIDEOINFO, (unsigned long)&info) < 0 ||
      ioctl(fd, FBIOGET_PLANEINFO, (unsigned long)&plane) < 0)
    {
      ret = -errno;
      goto out;
    }

  if (info.fmt != FB_FMT_Y8 || info.xres != 684 || info.yres != 1216 ||
      !plane.fbmem || plane.bpp != 8 ||
      plane.stride < info.xres || plane.fblen < plane.stride * info.yres)
    {
      ret = -EINVAL;
      goto out;
    }

  struct fb_area_s area = {.w = info.xres, .h = info.yres};
  if (!strcmp(name, "demo"))
    {
      epd_demo(plane.fbmem, plane.stride);
    }
  else if (!strcmp(name, "checker"))
    {
      for (unsigned int y = 0; y < info.yres; y++)
        {
          uint8_t *row = (uint8_t *)plane.fbmem + y * plane.stride;
          for (unsigned int x = 0; x < info.xres; x++)
            {
              row[x] = ((x / 76 + y / 76) & 1) ? 255 : 0;
            }
        }
    }
  else
    {
      memset(plane.fbmem, !strcmp(name, "white") ? 255 : 0, plane.fblen);
    }

  if (ioctl(fd, FBIO_UPDATE, (unsigned long)&area) < 0)
    {
      ret = -errno;
    }

out:
  close(fd);
  return ret;
}

int main(int argc, char **argv)
{
  struct sf57_epd_status_s status;
  bool probe = false;
  int ret = OK;

  if (argc == 2 && (!strcmp(argv[1], "checker") || !strcmp(argv[1], "demo") ||
                    !strcmp(argv[1], "white") || !strcmp(argv[1], "black")))
    {
      ret = pattern(argv[1]);
    }
  else if (argc == 3 && !strcmp(argv[1], "light"))
    {
      char *end;
      long percent = strtol(argv[2], &end, 10);
      if (end == argv[2] || *end || percent < 0 || percent > 100)
        {
          return EXIT_FAILURE;
        }

      ret = sf57_epd_light(percent);
    }
  else if (argc == 2 && !strcmp(argv[1], "probe"))
    {
      probe = true;
    }
  else if (argc != 2 || strcmp(argv[1], "status"))
    {
      puts("usage: epdctl status|probe|demo|checker|black|white|light 0..100");
      return EXIT_FAILURE;
    }

  if (ret == OK)
    {
      ret = sf57_epd_status(&status, probe);
    }

  if (ret < 0)
    {
      printf("epdctl %s error=%d\n", argv[1], ret);
      return EXIT_FAILURE;
    }

  printf("E0470A03 684x1216 /dev/fb0 Y8 mono VCOM=-%dmV ambient=%dC "
         "pmic=0x%02x light=%u%%\n", CONFIG_SF57_EPD_VCOM_MV,
         CONFIG_SF57_EPD_TEMP_C, status.pmic, status.light);
  printf("known=%d updates=%u clears=%u frames=%u errors=%u last=%d\n",
         status.known, status.updates, status.clears, status.frames,
         status.errors, status.last_error);
  return EXIT_SUCCESS;
}
