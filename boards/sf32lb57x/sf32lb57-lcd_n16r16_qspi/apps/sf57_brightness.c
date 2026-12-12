/* SPDX-License-Identifier: Apache-2.0 */
/* system.brightness backend for the SF57 LCD QuickApp profile. */

#include <nuttx/config.h>
#include <nuttx/lcd/lcd_dev.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <uv_ext.h>

/* The CO5300 exposes its 8-bit brightness register as contrast. Power
 * controls display blanking and must remain independent of brightness.
 * Keep the previous setting per app, not in the system property store.
 */

struct sf57_brightness_s
{
  int saved;
};

static int lcd_level(int fd)
{
  int level;
  int power;

  /* The LCD upper half returns driver read errors in the output value. */

  if (ioctl(fd, LCDDEVIO_GETPOWER, (unsigned long)&power) < 0) return -errno;
  if (power <= 0) return power < 0 ? power : -ENODEV;
  if (ioctl(fd, LCDDEVIO_GETCONTRAST, (unsigned long)&level) < 0) return -errno;
  return level > CONFIG_LCD_MAXCONTRAST ? -EIO : level;
}

static int brightness_init(uv_loop_t *loop, uv_brightness_handle_t *handle)
{
  struct sf57_brightness_s *state = malloc(sizeof(*state));
  if (!state) return -ENOMEM;
  state->saved = -1;
  *handle = state;
  return 0;
}

static int brightness_get(uv_brightness_handle_t handle, uv_brightness_cb_t cb,
                          void *data)
{
  int fd = open("/dev/lcd0", O_RDWR | O_CLOEXEC);
  if (fd < 0) return -errno;
  int level = lcd_level(fd);
  close(fd);
  if (level < 0) return level;
  cb(0, level, data);
  return 0;
}

static int wait_for_level(int fd, int level)
{
  /* The panel latches a write on a scan boundary. The JS success handler
   * can immediately request another change, including restoration.
   */

  for (unsigned int i = 0; i < 12; i++)
    {
      usleep(4000);
      int actual = lcd_level(fd);
      if (actual < 0) return actual;
      if (actual == level) return 0;
    }

  return -ETIMEDOUT;
}

static int brightness_set(uv_brightness_handle_t handle, int level,
                          uv_brightness_cb_t cb, void *data)
{
  struct sf57_brightness_s *state = handle;
  int ret = 0;
  if (level < 0 || level > CONFIG_LCD_MAXCONTRAST) return -EINVAL;

  int fd = open("/dev/lcd0", O_RDWR | O_CLOEXEC);
  if (fd < 0) return -errno;
  int old = lcd_level(fd);
  if (old < 0)
    {
      ret = old;
    }
  else if (old != level || state->saved == level)
    {
      if (ioctl(fd, LCDDEVIO_SETCONTRAST, (unsigned long)level) < 0)
        {
          ret = -errno;
        }
      else
        {
          if (state->saved < 0) state->saved = old;
          ret = wait_for_level(fd, level);
        }
    }

  close(fd);
  if (ret < 0) return ret;
  if (level == state->saved) state->saved = -1;

  /* The caller already runs on the JS loop. Complete after releasing the
   * LCD so that a success callback can read back or restore immediately.
   */

  if (cb) cb(0, level, data);
  return 0;
}

static int brightness_restore(uv_brightness_handle_t handle,
                              uv_brightness_cb_t cb, void *data)
{
  struct sf57_brightness_s *state = handle;
  if (state->saved >= 0)
    return brightness_set(handle, state->saved, cb, data);
  if (cb) cb(0, 0, data);
  return 0;
}

static int brightness_close(uv_brightness_handle_t handle)
{
  int ret = brightness_restore(handle, NULL, NULL);
  free(handle);
  return ret;
}

/* This board has manual brightness only. It has no automatic dimming
 * policy or ambient-light input to control from the app.
 */

static int brightness_mode(uv_brightness_handle_t handle, uv_brightness_cb_t cb,
                           void *data)
{
  cb(0, 0, data);
  return 0;
}

static int brightness_setmode(uv_brightness_handle_t handle, int mode,
                              uv_brightness_cb_t cb, void *data)
{
  if (mode != 0) return mode == 1 ? -ENOTSUP : -EINVAL;
  return brightness_mode(handle, cb, data);
}

static int brightness_keep(uv_brightness_handle_t handle, bool keep,
                           uv_brightness_cb_t cb, void *data)
{
  return -ENOTSUP;
}

static int brightness_turnon(uv_brightness_handle_t handle,
                             uv_brightness_cb_t cb, void *data)
{
  return -ENOTSUP;
}

void sf57_brightness_register(void)
{
  static uv_sysbrightness_ops_t ops =
    {
      .init = brightness_init,
      .close = brightness_close,
      .setval = brightness_set,
      .getval = brightness_get,
      .setmode = brightness_setmode,
      .getmode = brightness_mode,
      .keepscreenon = brightness_keep,
      .recovery = brightness_restore,
      .turnon = brightness_turnon
    };

  uv_sysbrightness_register(&ops);
}
