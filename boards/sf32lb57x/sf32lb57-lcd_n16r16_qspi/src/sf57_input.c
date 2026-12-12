/* SPDX-License-Identifier: Apache-2.0 */
/* Shared FocalTech pointer and PA34 key lower halves for the two DevKits. */

#include <nuttx/config.h>
#include <nuttx/compiler.h>
#include <stdint.h>
#include <sys/types.h>
#include <nuttx/clock.h>
#include <nuttx/input/keyboard.h>
#include <nuttx/input/touchscreen.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <nuttx/wqueue.h>
#include <arch/chip/peripherals.h>
#include <arch/board/sf57_input.h>
#include <errno.h>
#include <syslog.h>
#include "sf57_input_decode.h"
#ifdef CONFIG_SF57_EPD_INPUT
#include <arch/board/sf57_epd_input.h>
#  define FT_ADDR     SF57_CTP_ADDR
#  define FT_INT      SF57_CTP_INT
#  define FT_FREQ     CONFIG_SF57_I2C2_FREQ
#else
#include "sf57_ribbon.h"
#  define FT_ADDR     0x38
#  define FT_INT      20
#  define FT_FREQ     CONFIG_SF57_I2C1_FREQ
#endif

#define SCAN_MS       10
#define IDLE_SCANS    8
#define CONFIRM_SCANS 5
#define RETRY_SCANS   100

static const uint32_t g_codes[] = {XK_Left, XK_Return, XK_Right};
static struct touch_lowerhalf_s g_touch = {.maxpoint = 1};
static struct keyboard_lowerhalf_s g_kbd;
static struct sf57_pointer_s g_pointer;
static struct sf57_keys_s g_keys;
static struct sf57_input_status_s g_status;
static struct i2c_master_s *g_bus;
static mutex_t g_lock = NXMUTEX_INITIALIZER;
static struct work_s g_scan;
static struct work_s g_irqwork;
static struct work_s g_resetwork;
static unsigned g_misses;
static bool g_resetting;
static volatile uint32_t g_irqs;
static unsigned g_wait;
static unsigned g_failures;
static bool g_have_keys;
static mutex_t g_initlock = NXMUTEX_INITIALIZER;
static bool g_started;

static int ft_reset(struct i2c_master_s *bus)
{
#ifdef CONFIG_SF57_EPD_INPUT
  return sf57_epd_touch_reset(g_bus == NULL);
#else
  return sf57_ribbon_reset(bus, 1u << 6, 100000);
#endif
}

static int ft_read(uint8_t reg, uint8_t *data, int length)
{
  struct i2c_msg_s msgs[] =
  {
    {.frequency = FT_FREQ, .addr = FT_ADDR, .flags = I2C_M_NOSTOP,
     .buffer = &reg, .length = 1},
    {.frequency = FT_FREQ, .addr = FT_ADDR, .flags = I2C_M_READ,
     .buffer = data, .length = length}
  };

  return I2C_TRANSFER(g_bus, msgs, 2);
}

static int ft_probe(void)
{
#ifdef CONFIG_SF57_EPD_INPUT
  int ret = sf57_epd_touch_configure(g_bus, &g_status.chip);
  if (ret < 0) return ret;
#else
  uint8_t hi;
  uint8_t lo;
  int ret = ft_read(0xa3, &hi, 1);
  if (ret < 0) return ret;
  ret = ft_read(0x9f, &lo, 1);
  if (ret < 0) return ret;
  if (!hi || hi == 0xff) return -ENODEV;
  g_status.chip = (hi << 8) | lo;
#endif
  g_status.online = true;
  g_failures = 0;
  return OK;
}

static void report_touch(int action)
{
  struct touch_sample_s sample = {0};

  sample.npoints = 1;
  sample.point[0].x = g_status.x = g_pointer.x;
  sample.point[0].y = g_status.y = g_pointer.y;
  sample.point[0].id = g_pointer.id;
  sample.point[0].flags = TOUCH_ID_VALID | TOUCH_POS_VALID;
  g_status.pressed = g_pointer.pressed;
  if (action == SF57_DOWN)
    {
      g_status.start_x = g_pointer.x;
      g_status.start_y = g_pointer.y;
      g_status.downs++;
      sample.point[0].flags |= TOUCH_DOWN;
    }
  else if (action == SF57_MOVE)
    {
      g_status.moves++;
      sample.point[0].flags |= TOUCH_MOVE;
    }
  else
    {
      g_status.ups++;
      sample.point[0].flags |= TOUCH_UP;
    }

  touch_event(g_touch.priv, &sample);
}

static int read_report(bool idle)
{
  uint8_t frame[SF57_FRAME_BYTES];
  int ret;

#ifdef CONFIG_SF57_EPD_INPUT
  /* FT5446U: read TD_STATUS and P1 together, as in the DevKit-EPD BSP.
   * The shared decoder indexes TD_STATUS at frame[1].
   */

  ret = ft_read(0x02, frame + 1, SF57_CTP_REPORT);
#else
  /* FT6146: check only the contact count during idle watchdog scans. */

  if (idle)
    {
      uint8_t count;
      ret = ft_read(0x02, &count, 1);
      if (ret < 0) goto fail;
      if ((count & 15) == 0) return SF57_NONE;
    }

  ret = ft_read(0x01, frame, sizeof(frame));
#endif
  if (ret >= 0)
    {
      int action = sf57_decode_touch(&g_pointer, frame);
      if (action == SF57_INVALID)
        {
          g_status.invalid++;
          g_status.last_error = -EBADMSG;
        }
      return action;
    }

#ifndef CONFIG_SF57_EPD_INPUT
fail:
#endif
  g_status.bus_errors++;
  g_status.last_error = ret;
  return SF57_INVALID;
}

/* LPWORK only. Keep the last coordinate on a transient fault. End an
 * outstanding press after three lost reports, then back off and re-probe.
 * Count every error even if the bounded second attempt succeeds.
 */

static void read_touch(bool watchdog)
{
  bool idle = watchdog && !g_pointer.pressed;
  int action = read_report(idle);
  if (action == SF57_INVALID && g_status.last_error != -ETIMEDOUT)
    {
      nxsig_usleep(1000);
      action = read_report(idle);
      if (action != SF57_INVALID) g_status.recovered++;
    }

  if (action == SF57_INVALID)
    {
      g_status.dropped++;
      g_wait = 1;
      if (++g_failures >= 3)
        {
          if (g_pointer.pressed)
            {
              g_pointer.pressed = false;
              report_touch(SF57_UP);
            }

          g_status.online = false;
          g_wait = CONFIRM_SCANS;
        }

      return;
    }

  g_status.frames++;
  g_failures = 0;
  if (action != SF57_NONE) report_touch(action);
  g_wait = g_pointer.pressed || !g_status.irq_enabled ? 1 : IDLE_SCANS;
}

static void read_keys(void)
{
  int raw = sf57_gpadc_key_read();
  unsigned candidate = 0;
  unsigned old = g_keys.key;

  if (raw < 0)
    {
      g_status.adc_errors++;
      g_keys.idle_count = 0;
    }
  else
    {
      g_status.samples++;
      g_status.raw = raw;
      g_status.mv = sf57_key_mv(&g_keys, raw);
      g_status.offset = g_keys.offset;
      candidate = sf57_decode_key(g_status.mv, old);
    }

  /* Failed conversions also debounce to released, never a stuck key. */

  unsigned key = sf57_debounce(&g_keys, candidate);
  if (key == old) return;
  g_status.key = key;
  if (old)
    {
      g_status.releases[old - 1]++;
      keyboard_event(&g_kbd, g_codes[old - 1], KEYBOARD_RELEASE);
    }

  if (key)
    {
      g_status.presses[key - 1]++;
      g_status.press_mv[key - 1] = g_status.mv;
      keyboard_event(&g_kbd, g_codes[key - 1], KEYBOARD_PRESS);
    }
}

/* Confirm a sustained fault before resetting the controller. Do not hold the
 * input mutex during the reset pulse or the panel settling time.
 */

static void reset_touch_worker(void *arg)
{
  int ret = ft_reset(g_bus);
  nxmutex_lock(&g_lock);
  if (ret >= 0) ret = ft_probe();
  if (ret < 0)
    {
      g_status.last_error = ret;
      g_status.bus_errors++;
    }

  g_status.resets++;
  g_resetting = false;
  g_wait = ret < 0 ? RETRY_SCANS : 1;
  nxmutex_unlock(&g_lock);
}

static void scan_worker(void *arg)
{
  nxmutex_lock(&g_lock);
  if (g_have_keys) read_keys();
  if (g_bus && !g_resetting && (!g_wait || --g_wait == 0))
    {
      int ret = g_status.online ? OK : ft_probe();
      if (ret < 0)
        {
          g_status.last_error = ret;
          g_status.bus_errors++;
          g_misses++;
          g_wait = g_misses == 1 ? CONFIRM_SCANS : RETRY_SCANS;
          if (g_misses == 2 || g_misses >= 32)
            {
              g_resetting = work_queue(LPWORK, &g_resetwork,
                                       reset_touch_worker, NULL, 0) == OK;
              g_misses = g_resetting ? 2 : 1;
            }
        }
      else
        {
          g_misses = 0;
          read_touch(true);
        }
    }

  nxmutex_unlock(&g_lock);
  work_queue(LPWORK, &g_scan, scan_worker, NULL, MSEC2TICK(SCAN_MS));
}

static void touch_worker(void *arg)
{
  nxmutex_lock(&g_lock);
  if (g_status.online) read_touch(false);
  nxmutex_unlock(&g_lock);
}

static int touch_irq(struct gpio_dev_s *dev, uint8_t pin)
{
  g_irqs++;
  if (work_available(&g_irqwork))
    work_queue(LPWORK, &g_irqwork, touch_worker, NULL, 0);
  return OK;
}

void sf57_input_status(struct sf57_input_status_s *out)
{
  nxmutex_lock(&g_lock);
  *out = g_status;
  out->interrupts = g_irqs;
  nxmutex_unlock(&g_lock);
}

#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_EPD_INPUT)
/* Pick the first physical pixel mapped to the requested logical pixel. */

static uint16_t qa_scale(uint16_t value)
{
  return (value * SF57_QA_SCALE_NUM + SF57_QA_SCALE_DEN - 1) /
         SF57_QA_SCALE_DEN;
}

int sf57_epd_input_tap(uint16_t x, uint16_t y)
{
  struct sf57_pointer_s contact = {0};
  struct touch_sample_s sample = {0};
  uint8_t frame[SF57_FRAME_BYTES] = {0};
  uint32_t irqs;
  int ret;

  if (x >= SF57_QA_WIDTH || y >= SF57_QA_HEIGHT) return -EINVAL;
  ret = nxmutex_lock(&g_lock);
  if (ret < 0) return ret;
  if (!g_bus || !g_status.online || g_resetting)
    {
      ret = -ENODEV;
      goto out;
    }

  if (g_status.pressed || g_status.key)
    {
      ret = -EBUSY;
      goto out;
    }

  /* An interrupt may still be queued on LPWORK. Check the controller
   * without consuming the driver's pointer state or physical counters.
   */

  irqs = g_irqs;
  ret = ft_read(0x02, frame + 1, SF57_CTP_REPORT);
  if (ret < 0) goto out;
  /* Only P1 is present in the report. With multiple contacts, P1 may
   * already be lifting while another finger remains on the panel.
   */

  if ((frame[1] > 1 && frame[1] < 16) ||
      sf57_decode_touch(&contact, frame) != SF57_NONE || irqs != g_irqs)
    {
      ret = -EBUSY;
      goto out;
    }

  /* Queue both records in the touchscreen FIFO before letting the
   * worker report another physical event. Never sleep with g_lock held.
   */

  sample.npoints = 1;
  sample.point[0].x = SF57_QA_OFFSET_X + qa_scale(x);
  sample.point[0].y = SF57_QA_OFFSET_Y + qa_scale(y);
  sample.point[0].flags = TOUCH_POS_VALID | TOUCH_ID_VALID | TOUCH_DOWN;
  touch_event(g_touch.priv, &sample);
  sample.point[0].flags = TOUCH_POS_VALID | TOUCH_ID_VALID | TOUCH_UP;
  g_status.tap_up_ms = TICK2MSEC(clock_systime_ticks());
  touch_event(g_touch.priv, &sample);
  ret = OK;

out:
  nxmutex_unlock(&g_lock);
  return ret;
}
#endif

#if defined(CONFIG_SF57_EPIC_DIAG) || \
    (defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_BOARD_INPUT))
/* Explicit NSH test only. Go through the real upper halves, without
 * incrementing any hardware counters or taking the working bus offline.
 * An interrupted wait still sends the corresponding release.
 */

static int replay_touch(uint16_t x, uint16_t y)
{
  struct sf57_input_status_s s;
  struct touch_sample_s t = {0};
  sf57_input_status(&s);
  if (!g_bus) return -ENODEV;
  if (s.pressed || s.key) return -EBUSY;

  t.npoints = 1;
  t.point[0].x = x;
  t.point[0].y = y;
  t.point[0].flags = TOUCH_POS_VALID | TOUCH_ID_VALID | TOUCH_DOWN;
  touch_event(g_touch.priv, &t);
  nxsig_usleep(90000);
  t.point[0].flags = TOUCH_POS_VALID | TOUCH_ID_VALID | TOUCH_UP;
#ifdef CONFIG_QUICKAPP
  nxmutex_lock(&g_lock);
  g_status.tap_up_ms = TICK2MSEC(clock_systime_ticks());
  nxmutex_unlock(&g_lock);
#endif
  touch_event(g_touch.priv, &t);
  nxsig_usleep(350000);
  return OK;
}
#endif

#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_BOARD_INPUT)
int sf57_input_tap(void)
{
  return replay_touch(SF57_TOUCH_WIDTH / 2, SF57_TOUCH_HEIGHT / 2);
}

int sf57_input_tap_at(uint16_t x, uint16_t y)
{
  if (x >= SF57_TOUCH_WIDTH || y >= SF57_TOUCH_HEIGHT) return -EINVAL;
  return replay_touch(x, y);
}
#endif

#ifdef CONFIG_SF57_EPIC_DIAG
int sf57_input_replay(void)
{
  struct sf57_input_status_s s;
  int ret;
  if (!g_have_keys) return -ENODEV;
  ret = replay_touch(195, 22); /* Widgets Analytics tab */
  if (ret < 0) return ret;

  for (unsigned i = 0; i < 3; i++)
    {
      sf57_input_status(&s);
      if (s.pressed || s.key) return -EBUSY;
      keyboard_event(&g_kbd, g_codes[i], KEYBOARD_PRESS);
      nxsig_usleep(90000);
      keyboard_event(&g_kbd, g_codes[i], KEYBOARD_RELEASE);
      nxsig_usleep(150000);
    }

  return OK;
}
#endif

static int start_input(struct i2c_master_s *bus)
{
  int kret = keyboard_register(&g_kbd, SF57_KEY_DEV, 16);
  int tret = -ENODEV;

  if (kret >= 0)
    {
      sf57_gpadc_key_init();
      g_have_keys = true;
    }

#ifdef CONFIG_SF57_EPD_INPUT
  /* V1.1 powers the external SDA/SCL pull-ups through PA05. Enable
   * I2C2 only after the supply and the reset sequence have settled.
   */

  tret = ft_reset(NULL);
  if (tret >= 0)
    {
      bus = sf57_i2c_initialize(2);
      if (!bus) tret = -ENODEV;
    }
#else
  if (bus) tret = ft_reset(bus);
#endif

  if (tret >= 0)
    {
      tret = touch_register(&g_touch, SF57_TOUCH_DEV, 32);
      if (tret >= 0)
        {
          g_bus = bus;
          tret = ft_probe();
#ifdef CONFIG_SF57_EPD_INPUT
          /* A cold FT5446U can acknowledge its ID before G_MODE is
           * writable. Retry the whole transaction only at startup,
           * before enabling the IRQ or queuing either input worker.
           */

          for (unsigned retry = 0; tret < 0 && retry < 3; retry++)
            {
              nxsig_usleep(100000);
              tret = ft_probe();
              if (tret == OK) g_status.recovered++;
            }
#endif
          if (tret < 0)
            {
              g_status.last_error = tret;
              g_wait = RETRY_SCANS;
            }
          g_status.irq_enabled = sf57_gpio_falling(FT_INT, touch_irq) >= 0;
          if (!g_status.irq_enabled)
            syslog(LOG_WARNING, "SF57 touch: PA%02d IRQ unavailable\n", FT_INT);
        }
    }

  if (g_have_keys || g_bus)
    {
      int ret = work_queue(LPWORK, &g_scan, scan_worker, NULL, 0);
      if (ret < 0) return ret;
    }

  return kret < 0 ? kret : tret;
}

/* A second registration would overwrite the lower halves' priv pointers
 * even when register_driver returns -EEXIST. Board init may be repeated.
 */

#ifdef CONFIG_SF57_EPD_INPUT
int sf57_epd_input_initialize(void)
#else
int sf57_input_initialize(struct i2c_master_s *bus)
#endif
{
#ifdef CONFIG_SF57_EPD_INPUT
  struct i2c_master_s *bus = NULL;
#endif
  int ret = nxmutex_lock(&g_initlock);
  if (ret < 0) return ret;
  if (!g_started)
    {
      ret = start_input(bus);
      g_started = g_have_keys || g_bus != NULL;
    }

  nxmutex_unlock(&g_initlock);
  return ret;
}
