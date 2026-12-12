/* SPDX-License-Identifier: Apache-2.0 */

#include "lv_draw_epic.h"

#if LV_USE_DRAW_EPIC

#include <arch/chip/epic.h>
#include <lvgl/src/draw/lv_draw_label.h>
#include <lvgl/src/draw/sw/blend/lv_draw_sw_blend.h>
#include <lvgl/src/misc/lv_area.h>
#include <lvgl/src/stdlib/lv_string.h>

#define EPIC_MIN_GLYPH_PIXELS 256

static void draw_glyph_cb(lv_draw_unit_t *draw_unit,
                          lv_draw_glyph_dsc_t *glyph_dsc,
                          lv_draw_fill_dsc_t *fill_dsc,
                          const lv_area_t *fill_area)
{
  if (glyph_dsc != NULL)
    {
      switch (glyph_dsc->format)
        {
          case LV_FONT_GLYPH_FORMAT_A1:
          case LV_FONT_GLYPH_FORMAT_A2:
          case LV_FONT_GLYPH_FORMAT_A4:
          case LV_FONT_GLYPH_FORMAT_A8:
            {
              const lv_draw_buf_t *gbuf =
                  (const lv_draw_buf_t *)glyph_dsc->glyph_data;
              lv_layer_t *layer = draw_unit->target_layer;
              lv_area_t area;

              if (gbuf != NULL && glyph_dsc->rotation % 3600 == 0 &&
                  _lv_area_intersect(&area, glyph_dsc->letter_coords,
                                     draw_unit->clip_area) &&
                  _lv_area_intersect(&area, &area, &layer->buf_area))
                {
                  int32_t w = lv_area_get_width(&area);
                  int32_t h = lv_area_get_height(&area);

                  if (w * h >= EPIC_MIN_GLYPH_PIXELS)
                    {
                      int32_t dst_rx = area.x1 - layer->buf_area.x1;
                      int32_t dst_ry = area.y1 - layer->buf_area.y1;
                      int32_t src_rx = area.x1 - glyph_dsc->letter_coords->x1;
                      int32_t src_ry = area.y1 - glyph_dsc->letter_coords->y1;

                      uint8_t *dst = (uint8_t *)layer->draw_buf->data +
                          (size_t)dst_ry * layer->draw_buf->header.stride +
                          (size_t)dst_rx * 2u;
                      const uint8_t *src = gbuf->data +
                          (size_t)src_ry * gbuf->header.stride +
                          (size_t)src_rx;

                      const struct sf57_epic_blit_s job =
                        {
                          .dst = dst,
                          .src = src,
                          .width = (int)w,
                          .height = (int)h,
                          .dst_stride = (int)layer->draw_buf->header.stride,
                          .src_stride = (int)gbuf->header.stride,
                          .rgb = ((uint32_t)glyph_dsc->color.red << 16) |
                                 ((uint32_t)glyph_dsc->color.green << 8) |
                                 (uint32_t)glyph_dsc->color.blue,
                          .op = SF57_EPIC_A8,
                          .opacity = glyph_dsc->opa,
                          .inplace_pad_ok =
                              ((lv_area_get_width(&layer->buf_area) & 1) == 0 &&
                               ((uintptr_t)layer->draw_buf->data & 3u) == 0)
                        };

                      if (sf57_epic_blit(&job) == 0)
                        {
                          break;
                        }
                    }

                  /* Small glyph or EPIC fallback: inline SW blend */
                  lv_area_t mask_area = *glyph_dsc->letter_coords;
                  mask_area.x2 = mask_area.x1 +
                      (int32_t)lv_draw_buf_width_to_stride(
                          lv_area_get_width(&mask_area), LV_COLOR_FORMAT_A8) - 1;

                  lv_draw_sw_blend_dsc_t blend_dsc;
                  lv_memzero(&blend_dsc, sizeof(blend_dsc));
                  blend_dsc.color = glyph_dsc->color;
                  blend_dsc.opa = glyph_dsc->opa;
                  blend_dsc.mask_buf = gbuf->data;
                  blend_dsc.mask_area = &mask_area;
                  blend_dsc.mask_stride = gbuf->header.stride;
                  blend_dsc.blend_area = glyph_dsc->letter_coords;
                  blend_dsc.mask_res = LV_DRAW_SW_MASK_RES_CHANGED;
                  lv_draw_sw_blend(draw_unit, &blend_dsc);
                }
              break;
            }

          case LV_FONT_GLYPH_FORMAT_IMAGE:
            {
              lv_draw_image_dsc_t img_dsc;
              lv_draw_image_dsc_init(&img_dsc);
              img_dsc.rotation = glyph_dsc->rotation;
              img_dsc.scale_x = LV_SCALE_NONE;
              img_dsc.scale_y = LV_SCALE_NONE;
              img_dsc.opa = glyph_dsc->opa;
              img_dsc.src = glyph_dsc->glyph_data;
              img_dsc.recolor = glyph_dsc->color;
              img_dsc.pivot.x = glyph_dsc->pivot.x;
              img_dsc.pivot.y = glyph_dsc->g->box_h + glyph_dsc->g->ofs_y;
              lv_draw_sw_image(draw_unit, &img_dsc, glyph_dsc->letter_coords);
              break;
            }

          case LV_FONT_GLYPH_FORMAT_NONE:
            {
#if LV_USE_FONT_PLACEHOLDER
              lv_draw_border_dsc_t border_dsc;
              lv_draw_border_dsc_init(&border_dsc);
              border_dsc.opa = glyph_dsc->opa;
              border_dsc.color = glyph_dsc->color;
              border_dsc.width = 1;
              lv_draw_sw_border(draw_unit, &border_dsc, glyph_dsc->bg_coords);
#endif
              break;
            }

          default:
            break;
        }
    }

  if (fill_dsc != NULL && fill_area != NULL)
    {
      lv_draw_sw_fill(draw_unit, fill_dsc, fill_area);
    }
}

void lv_draw_epic_label(lv_draw_unit_t *draw_unit,
                        const lv_draw_label_dsc_t *dsc,
                        const lv_area_t *coords)
{
  if (dsc->opa <= LV_OPA_MIN)
    {
      return;
    }

  lv_draw_label_iterate_characters(draw_unit, dsc, coords, draw_glyph_cb);
}

#endif /* LV_USE_DRAW_EPIC */
