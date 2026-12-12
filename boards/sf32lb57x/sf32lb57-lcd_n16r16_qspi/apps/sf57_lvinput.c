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

static lv_indev_t *g_keypad;
static lv_group_t *g_group;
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
}

static void pointer_event(lv_event_t *e)
{
  if (lv_event_get_code(e) == LV_EVENT_PRESSED) g_presses++;
  else if (lv_event_get_code(e) == LV_EVENT_RELEASED) g_releases++;
  else if (lv_event_get_code(e) == LV_EVENT_DELETE) g_pointer_open = 0;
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
  lv_display_t *disp = lv_nuttx_lcd_create(dsc->fb_path);
  if (!disp) return;
  if (result) result->disp = disp;

  lv_indev_t *tp = dsc->input_path ?
                   lv_nuttx_touchscreen_create(dsc->input_path) : NULL;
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
  if (result->disp) lv_display_delete(result->disp);
  result->indev = NULL;
  result->disp = NULL;
}
