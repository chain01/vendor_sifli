/* SPDX-License-Identifier: Apache-2.0 */
/* Boot-time QuickApp chooser. Use the LCD and input drivers directly so
 * that vapp remains the only task which initializes LVGL and libuv.
 */

#include <nuttx/config.h>
#include <nuttx/input/touchscreen.h>
#include <nuttx/lcd/lcd_dev.h>
#include <arch/board/sf57_input.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define PICKER_ROWS   7
#define PICKER_WIDTH  390
#define PICKER_HEIGHT 450
#define PICKER_BYTES  (PICKER_WIDTH * PICKER_HEIGHT * 2)
#define PICKER_IMAGE  "/etc/data/picker.rgb565.z"
#define PICKER_INDEX  "/etc/data/picker.txt"

struct picker_row_s
{
  int top;
  int bottom;
  char uri[144];
};

static atomic_bool g_active;

/* Accept only complete, ordered, non-overlapping ROMFS records. */

static int load_rows(struct picker_row_s *rows)
{
  FILE *fp = fopen(PICKER_INDEX, "r");
  char line[128];
  int n = 0;
  if (!fp) return -errno;

  while (fgets(line, sizeof(line), fp))
    {
      char *end;
      char *name;
      long top = strtol(line, &end, 10);
      if (n == PICKER_ROWS || end == line || *end != ' ' ||
          top < 0 || (n && top <= rows[n - 1].bottom)) goto invalid;
      char *second = end + 1;
      long bottom = strtol(second, &end, 10);
      if (end == second || *end != ' ' || bottom < top ||
          bottom >= PICKER_HEIGHT) goto invalid;
      name = end + 1;
      end = strchr(name, '\n');
      if (!end) goto invalid;
      *end = '\0';
      if (!strchr(name, '.')) goto invalid;
      for (char *p = name; ; p++)
        {
          if (p == name || p[-1] == '.')
            {
              if (!isalpha((unsigned char)*p)) goto invalid;
            }
          else if (!*p) break;
          else if (!isalnum((unsigned char)*p) && *p != '_' && *p != '.')
            goto invalid;
        }

      rows[n].top = top;
      rows[n].bottom = bottom;
      snprintf(rows[n].uri, sizeof(rows[n].uri), "hap://app/%s", name);
      n++;
    }

  if (ferror(fp) || !n) goto invalid;
  fclose(fp);
  return n;

invalid:
  fclose(fp);
  return -EINVAL;
}

static int draw_menu(void)
{
  struct stat st;
  uLongf size = PICKER_BYTES;
  int ret = -ENOMEM;

  if (stat(PICKER_IMAGE, &st) < 0) return -errno;
  if (st.st_size <= 0 || st.st_size > PICKER_BYTES + 1024) return -EINVAL;
  FILE *fp = fopen(PICKER_IMAGE, "rb");
  if (!fp) return -errno;
  uint8_t *data = malloc(st.st_size);
  uint8_t *pixels = malloc(PICKER_BYTES);
  if (data && pixels)
    {
      ret = -EIO;
      if (fread(data, 1, st.st_size, fp) == (size_t)st.st_size &&
          uncompress(pixels, &size, data, st.st_size) == Z_OK &&
          size == PICKER_BYTES)
        {
          struct lcddev_area_s area =
            {
              .row_start = 0, .row_end = PICKER_HEIGHT - 1,
              .col_start = 0, .col_end = PICKER_WIDTH - 1,
              .stride = PICKER_WIDTH * 2, .data = pixels
            };
          int lcd = open("/dev/lcd0", O_RDWR);
          if (lcd < 0) ret = -errno;
          else
            {
              /* CO5300 waits for DMA completion and stays on after close. */
              ret = ioctl(lcd, LCDDEVIO_PUTAREA, (unsigned long)&area);
              if (ret < 0) ret = -errno;
              close(lcd);
            }
        }
    }

  free(pixels);
  free(data);
  fclose(fp);
  return ret;
}

static int wait_for_tap(int fd, const struct picker_row_s *rows, int count)
{
  struct touch_sample_s sample;
  int pressed = -1;

  for (;;)
    {
      ssize_t len = read(fd, &sample, sizeof(sample));
      if (len < 0 && errno == EINTR) continue;
      if (len != sizeof(sample)) return len < 0 ? -errno : -EIO;
      int flags = sample.point[0].flags;
      int x = sample.point[0].x;
      int y = sample.point[0].y;
      int hit = -1;
      if (sample.npoints == 1 && (flags & TOUCH_POS_VALID) &&
          x >= 16 && x <= 373)
        {
          for (int i = 0; i < count; i++)
            if (y >= rows[i].top && y <= rows[i].bottom) hit = i;
        }

      if (flags & TOUCH_DOWN) pressed = hit;
      else if (hit != pressed) pressed = -1;
      else if ((flags & TOUCH_UP) && pressed >= 0) return pressed;
    }
}

int __real_vapp_main(int argc, char **argv);

int __wrap_vapp_main(int argc, char **argv)
{
  struct picker_row_s rows[PICKER_ROWS];
  if (argc < 2) return __real_vapp_main(argc, argv);
  if (atomic_exchange(&g_active, true))
    {
      puts("SF57PICK vapp already active");
      return EXIT_FAILURE;
    }

  int count = load_rows(rows);
  int choice = count < 0 ? count : draw_menu();
  if (choice >= 0)
    {
      int fd = open(SF57_TOUCH_DEV, O_RDONLY);
      if (fd < 0) choice = -errno;
      else
        {
          printf("SF57PICK ready %d\n", count);
          choice = wait_for_tap(fd, rows, count);
          /* Each open has its own input queue. Drop the menu's queue
           * before vapp opens the device to avoid replaying a tap.
           */
          close(fd);
        }
    }

  int result;
  if (choice < 0)
    {
      printf("SF57PICK error %d, default %s\n", choice, argv[1]);
      result = __real_vapp_main(argc, argv);
    }
  else
    {
      char *args[] = {argv[0], rows[choice].uri, NULL};
      printf("SF57PICK launch %s\n", args[1]);
      result = __real_vapp_main(2, args);
    }

  atomic_store(&g_active, false);
  return result;
}
