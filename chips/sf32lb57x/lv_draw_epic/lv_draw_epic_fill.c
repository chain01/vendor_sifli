/* SPDX-License-Identifier: Apache-2.0 */

#include "lv_draw_epic.h"

#if LV_USE_DRAW_EPIC

#include <arch/chip/epic.h>
#include <lvgl/src/draw/lv_draw_rect.h>
#include <lvgl/src/misc/lv_area.h>

void lv_draw_epic_fill(lv_draw_unit_t *draw_unit,
                       const lv_draw_fill_dsc_t *dsc,
                       const lv_area_t *coords)
{
  lv_layer_t *layer = draw_unit->target_layer;
  lv_area_t area;

  if (dsc->opa <= LV_OPA_MIN)
    {
      return;
    }

  if (!_lv_area_intersect(&area, coords, draw_unit->clip_area))
    {
      return;
    }

  if (!_lv_area_intersect(&area, &area, &layer->buf_area))
    {
      return;
    }

  int32_t w = lv_area_get_width(&area);
  int32_t h = lv_area_get_height(&area);
  int32_t rel_x = area.x1 - layer->buf_area.x1;
  int32_t rel_y = area.y1 - layer->buf_area.y1;

  uint8_t *dst = (uint8_t *)layer->draw_buf->data +
                 (size_t)rel_y * layer->draw_buf->header.stride +
                 (size_t)rel_x * 2u;

  const struct sf57_epic_blit_s job =
    {
      .dst = dst,
      .width = (int)w,
      .height = (int)h,
      .dst_stride = (int)layer->draw_buf->header.stride,
      .rgb = ((uint32_t)dsc->color.red << 16) |
             ((uint32_t)dsc->color.green << 8) |
             (uint32_t)dsc->color.blue,
      .op = SF57_EPIC_SOLID,
      .opacity = dsc->opa,
      .inplace_pad_ok = false
    };

  if (sf57_epic_blit(&job) != 0)
    {
      lv_draw_sw_fill(draw_unit, dsc, coords);
    }
}

#endif /* LV_USE_DRAW_EPIC */
