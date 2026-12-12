/* SPDX-License-Identifier: Apache-2.0 */
/* Active-low card detect: LCD J6 via AW9523 P0_1, EPD V1.1 J1 via PA51. */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/mmcsd.h>
#include <nuttx/mutex.h>
#include <nuttx/wqueue.h>
#include <arch/board/board.h>
#include <arch/board/sf57_tf.h>
#include <arch/chip/peripherals.h>
#include <errno.h>
#include <syslog.h>
#ifdef CONFIG_SF57_BOARD_EPD
#  include <nuttx/signal.h>
#  define TF_DETECT_PIN 51
#  define TF_POWER_PIN  52
#  define TF_SETTLE_US  10000
#else
#  include "aw9523.h"
#endif

#define TF_POLL_MS    200
#define TF_DEBOUNCE   3

static struct sdio_dev_s *g_slot;
static struct i2c_master_s *g_bus;
static bool g_started;
static struct work_s g_detect;
static struct sf57_tf_status_s g_tf;
static mutex_t g_lock = NXMUTEX_INITIALIZER;

void sf57_tf_status(struct sf57_tf_status_s *status)
{
  nxmutex_lock(&g_lock);
  *status = g_tf;
  status->width = sf57_sdio_buswidth();
  nxmutex_unlock(&g_lock);
}

static int tf_sample(bool *present)
{
#ifdef CONFIG_SF57_BOARD_EPD
  int level = sf57_pinmux_read(TF_DETECT_PIN);
  if (level < 0) return level;
  *present = level == 0;
  return OK;
#else
  uint8_t input;
  int ret = aw9523_lock();
  if (ret < 0) return ret;

  ret = aw9523_read_reg(g_bus, SF57_AW9523_ADDR, AW9523_REG_IN0, &input);
  aw9523_unlock();
  if (ret >= 0) *present = (input & SF57_TF_DETECT) == 0;
  return ret;
#endif
}

#ifdef CONFIG_SF57_BOARD_EPD
/* U14 supplies J1. Keep SDMMC2 and all pull-ups disconnected until VDD
 * settles. Recheck PA51 before publishing a card to the MMCSD layer.
 */

static int tf_power_on(void)
{
  bool present = false;
  int ret = sf57_pinmux_set_output(TF_POWER_PIN, true);
  if (ret < 0) return ret;
  ret = nxsig_usleep(TF_SETTLE_US);
  if (ret == OK) ret = tf_sample(&present);
  if (ret == OK && present) return OK;
  sf57_pinmux_set_output(TF_POWER_PIN, false);
  return ret < 0 ? ret : -ENODEV;
}
#endif

static void tf_detect(void *arg)
{
  static unsigned count;
  static bool candidate;
  bool sample = false;
  bool changed = false;
  int ret = tf_sample(&sample);

  nxmutex_lock(&g_lock);
  if (ret < 0)
    {
      count = 0;
      g_tf.errors++;
    }
  else
    {
      if (sample != candidate)
        {
          candidate = sample;
          count = 0;
        }

      if (count < TF_DEBOUNCE && ++count == TF_DEBOUNCE)
        {
          changed = g_tf.present != sample;
          g_tf.ready = true;
          g_tf.present = sample;
          g_tf.probing = changed;
          if (changed) g_tf.changes++;
        }
    }

  nxmutex_unlock(&g_lock);

  /* Probe can take longer than one poll period. Release both locks and
   * schedule the next poll only after the MMCSD callback has returned.
   */

  if (changed)
    {
#ifdef CONFIG_SF57_BOARD_EPD
      if (sample) ret = tf_power_on();
#endif
      if (ret >= 0)
        {
          syslog(LOG_INFO, "SF57 " SF57_TF_HOST ": TF %s\n",
                 sample ? "inserted" : "removed");
          sf57_sdio_mediachange(g_slot, sample);
#ifdef CONFIG_SF57_BOARD_EPD
          /* The removal callback has stopped the clock and released PA45..50. */
          if (!sample) ret = sf57_pinmux_set_output(TF_POWER_PIN, false);
#endif
        }

      nxmutex_lock(&g_lock);
      if (ret < 0)
        {
          g_tf.present = false;
          g_tf.ready = false;
          g_tf.errors++;
          count = 0;
        }
      g_tf.probing = false;
      nxmutex_unlock(&g_lock);
    }

  work_queue(LPWORK, &g_detect, tf_detect, NULL, MSEC2TICK(TF_POLL_MS));
}

int sf57_tf_initialize(struct i2c_master_s *bus)
{
  int ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  if (g_started)
    {
      ret = g_bus == bus ? OK : -EBUSY;
      goto out;
    }

  if (g_slot) goto start;

#ifdef CONFIG_SF57_BOARD_EPD
  /* The mechanical switch is pulled up by R56 on the unswitched rail. */

  ret = sf57_pinmux_set_input(TF_DETECT_PIN);
  if (ret < 0) goto out;
#else
  /* Keep other expander pins, including LCD, touch and Wi-Fi, intact. */

  if (!bus)
    {
      ret = -ENODEV;
      goto out;
    }

  ret = aw9523_update_bits(bus, SF57_AW9523_ADDR, AW9523_REG_CFG0,
                           SF57_TF_DETECT, SF57_TF_DETECT);
  if (ret < 0) goto out;
  ret = aw9523_update_bits(bus, SF57_AW9523_ADDR, AW9523_REG_LEDMODE0,
                           SF57_TF_DETECT, SF57_TF_DETECT);
  if (ret < 0) goto out;
#endif

  struct sdio_dev_s *slot = sf57_sdio_initialize(0);
#ifdef CONFIG_SF57_BOARD_EPD
  ret = sf57_pinmux_set_output(TF_POWER_PIN, false);
  if (ret < 0) goto out;
#endif
  ret = slot ? mmcsd_slotinitialize(0, slot) : -ENODEV;
  if (ret < 0) goto out;
  g_slot = slot;

start:
  g_bus = bus;
  ret = work_queue(LPWORK, &g_detect, tf_detect, NULL, 0);
  g_started = ret == OK;

out:
  nxmutex_unlock(&g_lock);
  return ret;
}
