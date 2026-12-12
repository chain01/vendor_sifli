/* SPDX-License-Identifier: Apache-2.0 */
/* Standard LVGL v9 Draw Unit for SiFli SF32LB57x EPIC 2.5D GPU. */

#include "lv_draw_epic.h"

#if LV_USE_DRAW_EPIC

#include <arch/chip/epic.h>
#include <arch/board/sf57_layout.h>
#include <lvgl/src/core/lv_refr.h>
#include <lvgl/src/display/lv_display_private.h>
#include <lvgl/src/draw/lv_draw_image.h>
#include <lvgl/src/draw/lv_draw_label.h>
#include <lvgl/src/draw/lv_draw_rect.h>
#include <lvgl/src/misc/lv_area.h>
#include <stdint.h>

#define DRAW_UNIT_ID_EPIC          5

/* Cost thresholds tuned for 240 MHz Cortex-M33 vs EPIC bus/IRQ latency. */
#define EPIC_MIN_OPA_FILL_PIXELS   192
#define EPIC_MIN_SOLID_FILL_PIXELS 96
#define EPIC_MIN_BLEND_IMG_PIXELS  128
#define EPIC_MIN_COPY_IMG_PIXELS   512
#define EPIC_MIN_LABEL_LINE_HEIGHT 26

static int32_t epic_evaluate(lv_draw_unit_t *draw_unit, lv_draw_task_t *task);
static int32_t epic_dispatch(lv_draw_unit_t *draw_unit, lv_layer_t *layer);
static void epic_execute_drawing(lv_draw_epic_unit_t *u);
#if LV_USE_OS
static void epic_render_thread_cb(void *ptr);
static int32_t epic_delete(lv_draw_unit_t *draw_unit);
#endif

static bool cf_supported_normal(lv_color_format_t cf)
{
  switch (cf)
    {
      case LV_COLOR_FORMAT_RGB565:
      case LV_COLOR_FORMAT_RGB888:
      case LV_COLOR_FORMAT_XRGB8888:
      case LV_COLOR_FORMAT_ARGB8888:
      case LV_COLOR_FORMAT_A8:
      case LV_COLOR_FORMAT_RGB565A8:
      case LV_COLOR_FORMAT_I8:       /* Decoded to ARGB8888 by bin_decoder */
        return true;
      default:
        return false;
    }
}

static bool cf_supported_transform(lv_color_format_t cf)
{
  switch (cf)
    {
      case LV_COLOR_FORMAT_RGB565:
      case LV_COLOR_FORMAT_RGB888:
      case LV_COLOR_FORMAT_XRGB8888:
      case LV_COLOR_FORMAT_ARGB8888:
      case LV_COLOR_FORMAT_RGB565A8:
      case LV_COLOR_FORMAT_A8:
      case LV_COLOR_FORMAT_I8:
        return true;
      default:
        return false;
    }
}

void lv_draw_epic_init(void)
{
  lv_draw_epic_unit_t *u = lv_draw_create_unit(sizeof(lv_draw_epic_unit_t));
  if (u == NULL)
    {
      return;
    }

  u->base_unit.dispatch_cb = epic_dispatch;
  u->base_unit.evaluate_cb = epic_evaluate;
  u->base_unit.name = "EPIC";
#if LV_USE_OS
  u->base_unit.delete_cb = epic_delete;
  lv_thread_init(&u->thread, LV_THREAD_PRIO_HIGH, epic_render_thread_cb,
                 LV_DRAW_THREAD_STACKSIZE, u);
#endif
}

void lv_draw_epic_deinit(void)
{
}

static int32_t epic_evaluate(lv_draw_unit_t *draw_unit, lv_draw_task_t *t)
{
  enum sf57_epic_mode_e mode = sf57_epic_getmode();
  lv_draw_dsc_base_t *base = (lv_draw_dsc_base_t *)t->draw_dsc;
  lv_area_t clipped;

  LV_UNUSED(draw_unit);

  if (mode == SF57_EPIC_SW || base == NULL || base->layer == NULL ||
      base->layer->color_format != LV_COLOR_FORMAT_RGB565)
    {
      return 0;
    }

  if (!_lv_area_intersect(&clipped, &t->_real_area, &t->clip_area))
    {
      return 0;
    }

  int32_t pixels = lv_area_get_width(&clipped) * lv_area_get_height(&clipped);

  switch (t->type)
    {
      case LV_DRAW_TASK_TYPE_FILL:
        {
          const lv_draw_fill_dsc_t *dsc = (const lv_draw_fill_dsc_t *)t->draw_dsc;
          if (dsc->radius != 0 || dsc->grad.dir != LV_GRAD_DIR_NONE ||
              dsc->opa <= LV_OPA_MIN)
            {
              return 0;
            }

          if (dsc->opa >= LV_OPA_MAX)
            {
              /* On 240 MHz Cortex-M33, 32-bit SW fill beats EPIC for opaque
               * SRAM rectangles; only route opaque fills in FILL_ONLY A/B mode.
               */
              if (mode != SF57_EPIC_FILL_ONLY ||
                  pixels < EPIC_MIN_SOLID_FILL_PIXELS)
                {
                  return 0;
                }
            }
          else
            {
              if (mode != SF57_EPIC_FULL || pixels < EPIC_MIN_OPA_FILL_PIXELS)
                {
                  return 0;
                }
            }

          if (t->preference_score > 70)
            {
              t->preference_score = 70;
              t->preferred_draw_unit_id = DRAW_UNIT_ID_EPIC;
            }
          return 1;
        }

      case LV_DRAW_TASK_TYPE_IMAGE:
      case LV_DRAW_TASK_TYPE_LAYER:
        {
          if (mode != SF57_EPIC_FULL)
            {
              return 0;
            }

          const lv_draw_image_dsc_t *dsc = (const lv_draw_image_dsc_t *)t->draw_dsc;
          if (dsc->opa <= LV_OPA_MIN || dsc->blend_mode != LV_BLEND_MODE_NORMAL ||
              dsc->skew_x != 0 || dsc->skew_y != 0 ||
              dsc->colorkey != NULL || dsc->clip_radius != 0)
            {
              return 0;
            }

          lv_color_format_t cf;
          if (t->type == LV_DRAW_TASK_TYPE_LAYER)
            {
              const lv_layer_t *src_layer = (const lv_layer_t *)dsc->src;
              if (src_layer == NULL)
                {
                  return 0;
                }
              cf = src_layer->color_format;
            }
          else
            {
              cf = dsc->header.cf;
            }

          if (dsc->recolor_opa > LV_OPA_MIN && cf != LV_COLOR_FORMAT_A8)
            {
              return 0;
            }

          bool transformed = dsc->rotation != 0 ||
                             dsc->scale_x != LV_SCALE_NONE ||
                             dsc->scale_y != LV_SCALE_NONE;
          bool masked = dsc->bitmap_mask_src != NULL;

          if (transformed)
            {
              if (masked || dsc->tile || !cf_supported_transform(cf))
                {
                  return 0;
                }

              if (t->preference_score > 60)
                {
                  t->preference_score = 60;
                  t->preferred_draw_unit_id = DRAW_UNIT_ID_EPIC;
                }
              return 1;
            }

          if (!cf_supported_normal(cf))
            {
              return 0;
            }

          if (masked && cf != LV_COLOR_FORMAT_RGB565)
            {
              return 0;
            }

          bool plain_copy = (cf == LV_COLOR_FORMAT_RGB565 &&
                             dsc->opa >= LV_OPA_MAX && !masked);
          if (plain_copy)
            {
              /* Cached external-memory opaque RGB565 copies are faster via
               * ARMV8M_MEMCPY on M33 than uncached EPIC reads. */
              if (t->type == LV_DRAW_TASK_TYPE_IMAGE &&
                  lv_image_src_get_type(dsc->src) == LV_IMAGE_SRC_VARIABLE)
                {
                  const lv_image_dsc_t *img = (const lv_image_dsc_t *)dsc->src;
                  if ((uintptr_t)img->data - SF57_SRAM_BASE >= SF57_SRAM_SIZE)
                    {
                      return 0;
                    }
                }
              if (pixels < EPIC_MIN_COPY_IMG_PIXELS)
                {
                  return 0;
                }
            }
          else if (pixels < EPIC_MIN_BLEND_IMG_PIXELS)
            {
              return 0;
            }

          if (t->preference_score > 70)
            {
              t->preference_score = 70;
              t->preferred_draw_unit_id = DRAW_UNIT_ID_EPIC;
            }
          return 1;
        }

      case LV_DRAW_TASK_TYPE_LABEL:
        {
          if (mode != SF57_EPIC_FULL)
            {
              return 0;
            }

          const lv_draw_label_dsc_t *dsc = (const lv_draw_label_dsc_t *)t->draw_dsc;
          if (dsc->opa <= LV_OPA_MIN || dsc->blend_mode != LV_BLEND_MODE_NORMAL ||
              dsc->rotation != 0 || dsc->font == NULL ||
              dsc->font->line_height < EPIC_MIN_LABEL_LINE_HEIGHT)
            {
              return 0;
            }

          if (t->preference_score > 80)
            {
              t->preference_score = 80;
              t->preferred_draw_unit_id = DRAW_UNIT_ID_EPIC;
            }
          return 1;
        }

      default:
        return 0;
    }
}

static int32_t epic_dispatch(lv_draw_unit_t *draw_unit, lv_layer_t *layer)
{
  lv_draw_epic_unit_t *u = (lv_draw_epic_unit_t *)draw_unit;

  if (u->task_act != NULL)
    {
      return 0;
    }

  lv_draw_task_t *t = lv_draw_get_next_available_task(layer, NULL,
                                                      DRAW_UNIT_ID_EPIC);
  if (t == NULL)
    {
      return -1;
    }

  if (t->preferred_draw_unit_id != DRAW_UNIT_ID_EPIC)
    {
      return 0;
    }

  void *buf = lv_draw_layer_alloc_buf(layer);
  if (buf == NULL)
    {
      return -1;
    }

  t->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
  u->base_unit.target_layer = layer;
  u->base_unit.clip_area = &t->clip_area;
  u->task_act = t;

#if LV_USE_OS
  if (u->inited)
    {
      lv_thread_sync_signal(&u->sync);
    }
#else
  epic_execute_drawing(u);
  u->task_act->state = LV_DRAW_TASK_STATE_READY;
  u->task_act = NULL;
  lv_draw_dispatch_request();
#endif

  return 1;
}

static void epic_execute_drawing(lv_draw_epic_unit_t *u)
{
  lv_draw_task_t *t = u->task_act;
  lv_draw_unit_t *du = &u->base_unit;

  switch (t->type)
    {
      case LV_DRAW_TASK_TYPE_FILL:
        lv_draw_epic_fill(du, (const lv_draw_fill_dsc_t *)t->draw_dsc,
                          &t->area);
        break;
      case LV_DRAW_TASK_TYPE_IMAGE:
        lv_draw_epic_img(du, (const lv_draw_image_dsc_t *)t->draw_dsc,
                         &t->area);
        break;
      case LV_DRAW_TASK_TYPE_LAYER:
        lv_draw_epic_layer(du, (const lv_draw_image_dsc_t *)t->draw_dsc,
                           &t->area);
        break;
      case LV_DRAW_TASK_TYPE_LABEL:
        lv_draw_epic_label(du, (const lv_draw_label_dsc_t *)t->draw_dsc,
                           &t->area);
        break;
      default:
        break;
    }
}

#if LV_USE_OS
static void epic_render_thread_cb(void *ptr)
{
  lv_draw_epic_unit_t *u = (lv_draw_epic_unit_t *)ptr;

  lv_thread_sync_init(&u->sync);
  u->inited = true;

  while (1)
    {
      while (u->task_act == NULL)
        {
          if (u->exit_status)
            {
              break;
            }
          lv_thread_sync_wait(&u->sync);
        }

      if (u->exit_status)
        {
          break;
        }

      epic_execute_drawing(u);
      u->task_act->state = LV_DRAW_TASK_STATE_READY;
      u->task_act = NULL;
      lv_draw_dispatch_request();
    }

  u->inited = false;
  lv_thread_sync_delete(&u->sync);
}

static int32_t epic_delete(lv_draw_unit_t *draw_unit)
{
  lv_draw_epic_unit_t *u = (lv_draw_epic_unit_t *)draw_unit;

  u->exit_status = true;
  if (u->inited)
    {
      lv_thread_sync_signal(&u->sync);
    }

  return lv_thread_delete(&u->thread);
}
#endif

#endif /* LV_USE_DRAW_EPIC */
