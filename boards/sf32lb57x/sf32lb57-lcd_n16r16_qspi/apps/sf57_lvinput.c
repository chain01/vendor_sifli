/* SPDX-License-Identifier: Apache-2.0 */
/* LVGL NuttX custom-init hook for the single SF57 LCD and its input devices. */

#include <nuttx/config.h>
#include <nuttx/compiler.h>
#include <stdint.h>
#include <sys/types.h>
#include <nuttx/input/keyboard.h>
#include <arch/board/sf57_input.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#include <lvgl/lvgl.h>
#include "sf57_lvinput.h"

#ifdef CONFIG_QUICKAPP
#include <uv.h>
#include <nuttx/clock.h>
static atomic_uint g_release_ms;

/* QuickApp can detach the outgoing page one refresh before it attaches
 * the new one. Leave the LCD's GRAM alone during that gap. No extra
 * framebuffer is needed. Run only on the LVGL thread of this display.
 */

#define PAGE_WAIT_MS  1500

static struct page_refresh_s
{
  lv_display_t *disp;
  uint32_t since;
  bool waiting;
  bool expired;
  bool suspended;
} g_page;

static bool has_content(lv_obj_t *root)
{
  uint32_t count = lv_obj_get_child_count(root);
  for (uint32_t i = 0; i < count; i++)
    {
      if (!lv_obj_has_flag(lv_obj_get_child(root, i), LV_OBJ_FLAG_HIDDEN))
        return true;
    }

  return false;
}

static void page_refresh_start(lv_display_t *disp)
{
  lv_obj_t *screen = lv_display_get_screen_active(disp);
  if (!screen || !lv_display_is_invalidation_enabled(disp)) return;

  if (has_content(screen) || lv_display_get_screen_prev(disp) ||
      has_content(lv_display_get_layer_top(disp)) ||
      has_content(lv_display_get_layer_sys(disp)) ||
      has_content(lv_display_get_layer_bottom(disp)))
    {
      g_page.expired = false;
      if (!g_page.waiting) return;
    }
  else
    {
      /* Let an intentionally empty page through after a bounded wait. */
      if (g_page.expired) return;
      if (!g_page.waiting)
        {
          g_page.since = lv_tick_get();
          g_page.waiting = true;
        }

      if (lv_tick_elaps(g_page.since) < PAGE_WAIT_MS)
        {
          _lv_inv_area(disp, NULL);
          lv_display_enable_invalidation(disp, false);
          g_page.suspended = true;
          return;
        }

      g_page.expired = true;
    }

  /* Restore all the damage discarded while the page was absent. */
  g_page.waiting = false;
  lv_obj_invalidate(screen);
}

/* UIKit attaches views from dynamically registered REFR_START callbacks.
 * Inspect the tree after those callbacks, before LVGL starts layout. Always
 * deliver both refresh events, including during a deferred frame.
 */

lv_result_t __real_lv_display_send_event(lv_display_t *disp,
                                         lv_event_code_t code, void *param);

lv_result_t __wrap_lv_display_send_event(lv_display_t *disp,
                                         lv_event_code_t code, void *param)
{
  if (disp && disp == g_page.disp)
    {
      if (code == LV_EVENT_REFR_START)
        {
          lv_result_t ret = __real_lv_display_send_event(disp, code, param);
          if (ret == LV_RESULT_OK) page_refresh_start(disp);
          return ret;
        }

      if (code == LV_EVENT_REFR_READY && g_page.suspended)
        {
          g_page.suspended = false;
          lv_display_enable_invalidation(disp, true);
          lv_timer_t *timer = lv_display_get_refr_timer(disp);
          if (timer) lv_timer_resume(timer);
        }
    }

  return __real_lv_display_send_event(disp, code, param);
}

/* Imported archives use the SF52 NuttX/libuv ABI. Fail early if a
 * configuration change alters the sizes of shared objects.
 */

_Static_assert(sizeof(uv_loop_t) == 504 && sizeof(uv_async_t) == 68,
               "Check QuickApp libuv backend and version");
_Static_assert(sizeof(pthread_mutex_t) == 28 && sizeof(pthread_cond_t) == 24 &&
               sizeof(sem_t) == 16 && sizeof(off_t) == 8,
               "Check QuickApp pthread, semaphore and file ABI");

/* The first registered indev can be the keypad, which has no touch fd.
 * Use the actual touchscreen in libuv event mode, and leave keypad and
 * display refresh on LVGL timers. /dev/lcd0 has no framebuffer vsync fd.
 */

static lv_indev_t *g_touchscreen;

void *__wrap_lv_nuttx_uv_init(lv_nuttx_uv_t *info)
{
  if (!info) return NULL;
  lv_nuttx_uv_t lcd = *info;
  lcd.indev = g_touchscreen;
  return lv_nuttx_uv_init_partial(&lcd, LV_NUTTX_UV_INIT_TIMER |
                                       LV_NUTTX_UV_INIT_INPUT);
}
#endif

static lv_indev_t *g_keypad;
static lv_group_t *g_group;
#ifdef CONFIG_QUICKAPP
/* Auto-focusing the very first native control can run layout in its
 * constructor, before the QuickApp widget has attached its native handle.
 * Keep keypad membership, but let the first navigation key choose focus.
 */
void __real_lv_group_add_obj(lv_group_t *group, lv_obj_t *obj);

void __wrap_lv_group_add_obj(lv_group_t *group, lv_obj_t *obj)
{
  bool first = group && group == g_group && lv_group_get_obj_count(group) == 0;
  if (first) lv_group_focus_freeze(group, true);
  __real_lv_group_add_obj(group, obj);
  if (first) lv_group_focus_freeze(group, false);
}
#endif
static lv_group_t *g_previous;
static int g_fd = -1;
static uint32_t g_key;
static lv_indev_state_t g_state;
static atomic_uint g_pointer_open;
static atomic_uint g_keyboard_open;
static atomic_uint g_objects;
static atomic_uint g_focuses;
static atomic_uint g_presses;
static atomic_uint g_releases;
static atomic_uint g_events;

/* NSH can inspect counters without ever calling LVGL from a second task. */

void sf57_lvinput_status(struct sf57_lvinput_s *out)
{
  out->pointer = g_pointer_open;
  out->keypad = g_keyboard_open;
  out->objects = g_objects;
  out->focused = g_focuses;
  out->pressed = g_presses;
  out->released = g_releases;
  out->keys = g_events;
#ifdef CONFIG_QUICKAPP
  out->release_ms = g_release_ms;
#endif
}

static void pointer_event(lv_event_t *e)
{
  if (lv_event_get_code(e) == LV_EVENT_PRESSED) g_presses++;
  else if (lv_event_get_code(e) == LV_EVENT_RELEASED)
    {
#ifdef CONFIG_QUICKAPP
      g_release_ms = TICK2MSEC(clock_systime_ticks());
#endif
      g_releases++;
    }
  else if (lv_event_get_code(e) == LV_EVENT_DELETE)
    {
      g_pointer_open = 0;
#ifdef CONFIG_QUICKAPP
      g_touchscreen = NULL;
#endif
    }
}

static void focus_changed(lv_group_t *group)
{
  g_focuses++;
}

static void keypad_read(lv_indev_t *dev, lv_indev_data_t *data)
{
  struct keyboard_event_s event;
  unsigned count = lv_group_get_obj_count(g_group);
  if (count != g_objects) g_objects = count;

  if (read(g_fd, &event, sizeof(event)) == sizeof(event))
    {
      uint32_t key = event.code == XK_Left ? LV_KEY_PREV :
                     event.code == XK_Right ? LV_KEY_NEXT :
                     event.code == XK_Return ? LV_KEY_ENTER : 0;
      if (key)
        {
          g_key = key;
          g_state = event.type == KEYBOARD_PRESS ? LV_INDEV_STATE_PRESSED :
                                                   LV_INDEV_STATE_RELEASED;
          g_events++;
        }

      data->continue_reading = true;
    }

  data->key = g_key;
  data->state = g_state;
}

static void keypad_delete(lv_event_t *e)
{
  g_keyboard_open = 0;
  g_objects = 0;
  g_keypad = NULL;
  if (g_fd >= 0) close(g_fd);
  g_fd = -1;
  lv_group_set_default(g_previous);
  lv_group_delete(g_group);
  g_group = NULL;
}

void lv_nuttx_init_custom(const lv_nuttx_dsc_t *dsc, lv_nuttx_result_t *result)
{
  if (!dsc || !dsc->fb_path) return;
#ifdef CONFIG_QUICKAPP
  /* vapp supplies LVGL's default /dev/fb0. This board uses LCDIOC_PUTAREA. */
  lv_display_t *disp = lv_nuttx_lcd_create("/dev/lcd0");
#else
  lv_display_t *disp = lv_nuttx_lcd_create(dsc->fb_path);
#endif
  if (!disp) return;
#ifdef CONFIG_QUICKAPP
  g_page = (struct page_refresh_s){ .disp = disp };
#endif
  if (result) result->disp = disp;
#if defined(CONFIG_QUICKAPP) && defined(CONFIG_FEATURE_SYSTEM_BRIGHTNESS)
  extern void sf57_brightness_register(void);
  sf57_brightness_register();
#endif

  lv_indev_t *tp = dsc->input_path ?
                   lv_nuttx_touchscreen_create(dsc->input_path) : NULL;
#ifdef CONFIG_QUICKAPP
  g_touchscreen = tp;
#endif
  if (tp)
    {
      lv_indev_add_event_cb(tp, pointer_event, LV_EVENT_ALL, NULL);
      g_pointer_open = 1;
      if (result) result->indev = tp;
    }

  if (g_keypad) return;
  g_fd = open(SF57_KEY_DEV, O_RDONLY | O_NONBLOCK);
  if (g_fd < 0) return;
  g_group = lv_group_create();
  if (g_group) g_keypad = lv_indev_create();
  if (!g_keypad)
    {
      if (g_group) lv_group_delete(g_group);
      g_group = NULL;
      close(g_fd);
      g_fd = -1;
      return;
    }

  g_key = 0;
  g_state = LV_INDEV_STATE_RELEASED;
  g_previous = lv_group_get_default();
  lv_group_set_default(g_group);
  lv_group_set_focus_cb(g_group, focus_changed);
  lv_indev_set_type(g_keypad, LV_INDEV_TYPE_KEYPAD);
  lv_indev_set_group(g_keypad, g_group);
  lv_indev_set_read_cb(g_keypad, keypad_read);
  lv_indev_add_event_cb(g_keypad, keypad_delete, LV_EVENT_DELETE, NULL);
  g_keyboard_open = 1;
}

void lv_nuttx_deinit_custom(lv_nuttx_result_t *result)
{
  if (g_keypad) lv_indev_delete(g_keypad);
  if (!result) return;
  if (result->indev) lv_indev_delete(result->indev);
#ifdef CONFIG_QUICKAPP
  if (g_page.disp == result->disp) g_page.disp = NULL;
#endif
  if (result->disp) lv_display_delete(result->disp);
  result->indev = NULL;
  result->disp = NULL;
}
