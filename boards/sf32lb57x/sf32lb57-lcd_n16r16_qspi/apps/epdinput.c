/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <arch/board/sf57_epd_input.h>
#include <arch/board/sf57_input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_EPD_INPUT)
#  include <nuttx/video/fb.h>
#  include <arch/board/sf57_epd.h>
#  include <sys/ioctl.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <unistd.h>

static int coordinate(const char *text, unsigned int limit)
{
  unsigned int value = 0;

  if (!*text) return -EINVAL;
  while (*text)
    {
      if (*text < '0' || *text > '9') return -EINVAL;
      value = value * 10 + (*text++ - '0');
      if (value >= limit) return -EINVAL;
    }

  return value;
}

static int refresh(void)
{
  struct fb_videoinfo_s info;
  struct fb_area_s area = {0};
  int fd = open("/dev/fb0", O_RDWR);
  int ret = OK;

  if (fd < 0) return -errno;
  if (ioctl(fd, FBIOGET_VIDEOINFO, (unsigned long)&info) < 0)
    {
      ret = -errno;
    }
  else if (info.fmt != FB_FMT_Y8 || info.xres != 684 || info.yres != 1216)
    {
      ret = -EINVAL;
    }
  else if (!sf57_qa_canvas_ready())
    {
      ret = -EBUSY;
    }
  else
    {
      /* The UI owns the canvas. Only this explicit command asks the
       * EPD driver to stage it and run its normal waveform if dirty.
       */

      area.w = info.xres;
      area.h = info.yres;
      if (ioctl(fd, FBIO_UPDATE, (unsigned long)&area) < 0) ret = -errno;
    }

  close(fd);
  return ret;
}
#endif

int main(int argc, char **argv)
{
  struct sf57_input_status_s s;

#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_EPD_INPUT)
  if (argc == 4 && !strcmp(argv[1], "tap"))
    {
      int x = coordinate(argv[2], SF57_QA_WIDTH);
      int y = coordinate(argv[3], SF57_QA_HEIGHT);
      int ret = x < 0 || y < 0 ? -EINVAL : sf57_epd_input_tap(x, y);
      if (ret < 0)
        {
          printf("epdinput: tap error=%d\n", ret);
          return EXIT_FAILURE;
        }

      /* Give the UI time to consume the queued events before NSH returns. */

      usleep(350000);
      printf("epdinput: PASS tap %d %d\n", x, y);
      return EXIT_SUCCESS;
    }

  if (argc == 2 && !strcmp(argv[1], "refresh"))
    {
      struct sf57_epd_status_s status;
      int ret = refresh();
      if (ret == OK) ret = sf57_epd_status(&status, false);
      if (ret < 0)
        {
          printf("epdinput: refresh error=%d\n", ret);
          return EXIT_FAILURE;
        }

      printf("epdinput: PASS refresh updates=%u frames=%u\n",
             status.updates, status.frames);
      return EXIT_SUCCESS;
    }
#endif

  if (argc == 2 && !strcmp(argv[1], "probe"))
    {
      uint8_t id = 0;
      uint8_t mode = 0;
      uint8_t frame[SF57_CTP_REPORT] = {0};
      int ret = sf57_epd_touch_probe(&id, &mode, frame);
      printf("epdinput: I2C2 addr=0x%02x id=0x%02x mode=%u ret=%d\n",
             SF57_CTP_ADDR, id, mode, ret);
      if (ret == 0)
        {
          printf("FT5446U 02-06: %02x %02x %02x %02x %02x\n",
                 frame[0], frame[1], frame[2], frame[3], frame[4]);
        }

      return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    }

  if (argc > 2 || (argc == 2 && strcmp(argv[1], "status")))
    {
#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_EPD_INPUT)
      puts("usage: epdinput [status|probe|tap 0..389 0..449|refresh]");
#else
      puts("usage: epdinput [status|probe]");
#endif
      return EXIT_FAILURE;
    }

  sf57_input_status(&s);
  printf("touch: online=%u id=0x%02x irq=%u edges=%lu frames=%lu "
         "errors=%lu invalid=%lu last=%d recovered=%lu resets=%lu dropped=%lu\n",
         s.online, s.chip, s.irq_enabled, s.interrupts, s.frames, s.bus_errors,
         s.invalid, s.last_error, s.recovered, s.resets, s.dropped);
  printf("point: down=%lu move=%lu up=%lu pressed=%u x=%u y=%u start=%u,%u\n",
         s.downs, s.moves, s.ups, s.pressed, s.x, s.y, s.start_x, s.start_y);
  printf("adc: PA34 ch=6 samples=%lu errors=%lu raw=%u mv=%u key=%u zero=%u\n",
         s.samples, s.adc_errors, s.raw, s.mv, s.key, s.offset);
  for (unsigned i = 0; i < 3; i++)
    {
      printf("KEY%u: down=%lu up=%lu mv=%u\n", i + 1, s.presses[i],
             s.releases[i], s.press_mv[i]);
    }

  return EXIT_SUCCESS;
}
