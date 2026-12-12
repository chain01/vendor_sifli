/* SPDX-License-Identifier: Apache-2.0 */

#include "lv_draw_epic.h"

#if LV_USE_DRAW_EPIC

#include <arch/chip/epic.h>
#include <arch/board/sf57_layout.h>
#include <stdlib.h>
#include <lvgl/src/draw/lv_draw_image.h>
#include <lvgl/src/draw/lv_image_decoder.h>
#include <lvgl/src/misc/lv_area.h>
#include <lvgl/src/misc/lv_color.h>

static bool map_cf(lv_color_format_t cf, enum sf57_epic_op_e *op, int *bpp)
{
  switch (cf)
    {
      case LV_COLOR_FORMAT_RGB565:
        *op = SF57_EPIC_RGB565;
        *bpp = 2;
        return true;
      case LV_COLOR_FORMAT_RGB888:
        *op = SF57_EPIC_RGB888;
        *bpp = 3;
        return true;
      case LV_COLOR_FORMAT_XRGB8888:
        *op = SF57_EPIC_XRGB8888;
        *bpp = 4;
        return true;
      case LV_COLOR_FORMAT_ARGB8888:
        *op = SF57_EPIC_ARGB8888;
        *bpp = 4;
        return true;
      case LV_COLOR_FORMAT_A8:
        *op = SF57_EPIC_A8;
        *bpp = 1;
        return true;
      case LV_COLOR_FORMAT_RGB565A8:
        *op = SF57_EPIC_RGB565_MASK;
        *bpp = 2;
        return true;
      default:
        return false;
    }
}

static void img_draw_core(lv_draw_unit_t *draw_unit,
                          const lv_draw_image_dsc_t *draw_dsc,
                          const lv_image_decoder_dsc_t *decoder_dsc,
                          lv_draw_image_sup_t *sup,
                          const lv_area_t *img_coords,
                          const lv_area_t *clipped_img_area)
{
  const lv_draw_buf_t *decoded = decoder_dsc->decoded;
  lv_layer_t *layer = draw_unit->target_layer;

  LV_UNUSED(sup);

  if (decoded == NULL || decoded->data == NULL)
    {
      lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
      return;
    }

  const lv_color_format_t cf = decoded->header.cf;
  enum sf57_epic_op_e op;
  int src_bpp;

  if (!map_cf(cf, &op, &src_bpp))
    {
      lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
      return;
    }

  const uint32_t rgb = ((uint32_t)draw_dsc->recolor.red << 16) |
                       ((uint32_t)draw_dsc->recolor.green << 8) |
                       (uint32_t)draw_dsc->recolor.blue;
  const bool transformed = draw_dsc->rotation != 0 ||
                           draw_dsc->scale_x != LV_SCALE_NONE ||
                           draw_dsc->scale_y != LV_SCALE_NONE;
  const bool masked = draw_dsc->bitmap_mask_src != NULL;

  /* Hardware VL arbitrary-angle rotation and scaling path */

  if (transformed)
    {
      if (masked)
        {
          lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
          return;
        }

      const void *xform_src = decoded->data;
      int xform_stride = (int)decoded->header.stride;
      enum sf57_epic_op_e xform_op = op;
      int src_w = (int)lv_area_get_width(img_coords);
      int src_h = (int)lv_area_get_height(img_coords);

      if (cf == LV_COLOR_FORMAT_RGB565A8)
        {
          /* EPIC VL natively rotates interleaved 24-bit ARGB8565.
           * Cache converted buffers for immutable NOR-resident assets
           * (e.g. rotated UI sprites, dials, cogwheels) in PSRAM.
           */
          enum { CACHE_SLOTS = 4, MAX_PIXELS = 65536 };
          static struct
            {
              const uint8_t *key;
              int w;
              int h;
              uint8_t *buf;
              uint32_t stamp;
            } s_cache[CACHE_SLOTS];
          static uint32_t s_stamp;
          static uint8_t *s_scratch;
          static size_t s_scratch_cap;

          if ((size_t)src_w * (size_t)src_h > MAX_PIXELS)
            {
              lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
              return;
            }

          uintptr_t saddr = (uintptr_t)decoded->data;
          bool immutable = saddr >= SF57_NOR_BASE &&
                           saddr - SF57_NOR_BASE < SF57_NOR_SIZE;
          size_t need = (size_t)src_w * (size_t)src_h * 3u;
          uint8_t *packed = NULL;
          bool need_pack = true;

          if (immutable)
            {
              int slot = -1;
              int oldest = 0;
              for (int i = 0; i < CACHE_SLOTS; i++)
                {
                  if (s_cache[i].key == decoded->data &&
                      s_cache[i].w == src_w && s_cache[i].h == src_h &&
                      s_cache[i].buf != NULL)
                    {
                      s_cache[i].stamp = ++s_stamp;
                      packed = s_cache[i].buf;
                      need_pack = false;
                      break;
                    }
                  if (s_cache[i].buf == NULL && slot < 0)
                    {
                      slot = i;
                    }
                  if (s_cache[i].stamp < s_cache[oldest].stamp)
                    {
                      oldest = i;
                    }
                }

              if (need_pack)
                {
                  if (slot < 0)
                    {
                      slot = oldest;
                      free(s_cache[slot].buf);
                      s_cache[slot].buf = NULL;
                      s_cache[slot].key = NULL;
                    }
                  packed = memalign(32, (need + 31u) & ~31u);
                  if (packed != NULL)
                    {
                      s_cache[slot].key = decoded->data;
                      s_cache[slot].w = src_w;
                      s_cache[slot].h = src_h;
                      s_cache[slot].buf = packed;
                      s_cache[slot].stamp = ++s_stamp;
                    }
                }
            }
          else
            {
              if (need > s_scratch_cap)
                {
                  free(s_scratch);
                  s_scratch = memalign(32, (need + 31u) & ~31u);
                  s_scratch_cap = s_scratch ? need : 0;
                }
              packed = s_scratch;
            }

          if (packed == NULL)
            {
              lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
              return;
            }

          if (need_pack)
            {
              const uint8_t *rgbp = decoded->data;
              int rgb_stride = (int)decoded->header.stride;
              int alp_stride = rgb_stride / 2;
              const uint8_t *alpp = rgbp + (size_t)rgb_stride * (size_t)src_h;
              uint8_t *dstp = packed;
              for (int y = 0; y < src_h; y++)
                {
                  const uint8_t *rr = rgbp + (size_t)y * (size_t)rgb_stride;
                  const uint8_t *aa = alpp + (size_t)y * (size_t)alp_stride;
                  for (int x = 0; x < src_w; x++)
                    {
                      *dstp++ = rr[2 * x];
                      *dstp++ = rr[2 * x + 1];
                      *dstp++ = aa[x];
                    }
                }
            }

          xform_src = packed;
          xform_stride = src_w * 3;
          xform_op = SF57_EPIC_ARGB8565;
        }

      const struct sf57_epic_transform_s xform =
        {
          .dst = layer->draw_buf->data,
          .dst_stride = (int)layer->draw_buf->header.stride,
          .dst_x = (int)layer->buf_area.x1,
          .dst_y = (int)layer->buf_area.y1,
          .dst_w = (int)lv_area_get_width(&layer->buf_area),
          .dst_h = (int)lv_area_get_height(&layer->buf_area),
          .clip_x1 = (int)clipped_img_area->x1,
          .clip_y1 = (int)clipped_img_area->y1,
          .clip_x2 = (int)clipped_img_area->x2,
          .clip_y2 = (int)clipped_img_area->y2,
          .src = xform_src,
          .src_stride = xform_stride,
          .src_x = (int)img_coords->x1,
          .src_y = (int)img_coords->y1,
          .src_w = src_w,
          .src_h = src_h,
          .pivot_x = (int)draw_dsc->pivot.x,
          .pivot_y = (int)draw_dsc->pivot.y,
          .angle = (int)draw_dsc->rotation,
          .scale_x = (int)draw_dsc->scale_x,
          .scale_y = (int)draw_dsc->scale_y,
          .rgb = rgb,
          .op = xform_op,
          .opacity = draw_dsc->opa
        };

      if (sf57_epic_transform(&xform) != 0)
        {
          lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
        }
      return;
    }

  /* Untransformed zero-copy direct in-place blit / blend path */

  lv_area_t area;
  if (!_lv_area_intersect(&area, clipped_img_area, &layer->buf_area))
    {
      return;
    }

  int32_t w = lv_area_get_width(&area);
  int32_t h = lv_area_get_height(&area);
  int32_t dst_rx = area.x1 - layer->buf_area.x1;
  int32_t dst_ry = area.y1 - layer->buf_area.y1;
  int32_t src_rx = area.x1 - img_coords->x1;
  int32_t src_ry = area.y1 - img_coords->y1;

  uint8_t *dst = (uint8_t *)layer->draw_buf->data +
                 (size_t)dst_ry * layer->draw_buf->header.stride +
                 (size_t)dst_rx * 2u;
  const uint8_t *src = decoded->data +
                       (size_t)src_ry * decoded->header.stride +
                       (size_t)src_rx * (size_t)src_bpp;
  const uint8_t *mask = NULL;
  int mask_stride = 0;

  if (cf == LV_COLOR_FORMAT_RGB565A8)
    {
      int32_t img_h = lv_area_get_height(img_coords);
      mask_stride = (int)(decoded->header.stride / 2u);
      mask = decoded->data + (size_t)decoded->header.stride * (size_t)img_h +
             (size_t)src_ry * (size_t)mask_stride + (size_t)src_rx;
    }
  else if (masked && cf == LV_COLOR_FORMAT_RGB565)
    {
      const lv_area_t *orig = lv_area_get_width(&draw_dsc->original_area) < 0 ?
                              img_coords : &draw_dsc->original_area;
      lv_area_t ma =
        {
          0, 0,
          (int32_t)draw_dsc->bitmap_mask_src->header.w - 1,
          (int32_t)draw_dsc->bitmap_mask_src->header.h - 1
        };
      lv_area_align(orig, &ma, LV_ALIGN_CENTER, 0, 0);
      if (area.x1 < ma.x1 || area.y1 < ma.y1 ||
          area.x2 > ma.x2 || area.y2 > ma.y2)
        {
          lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
          return;
        }
      op = SF57_EPIC_RGB565_MASK;
      mask_stride = (int)draw_dsc->bitmap_mask_src->header.stride;
      mask = draw_dsc->bitmap_mask_src->data +
             (size_t)(area.y1 - ma.y1) * (size_t)mask_stride +
             (size_t)(area.x1 - ma.x1);
    }

  const struct sf57_epic_blit_s job =
    {
      .dst = dst,
      .src = src,
      .mask = mask,
      .mask_stride = mask_stride,
      .width = (int)w,
      .height = (int)h,
      .dst_stride = (int)layer->draw_buf->header.stride,
      .src_stride = (int)decoded->header.stride,
      .rgb = rgb,
      .op = op,
      .opacity = draw_dsc->opa,
      .inplace_pad_ok = ((lv_area_get_width(&layer->buf_area) & 1) == 0 &&
                         ((uintptr_t)layer->draw_buf->data & 3u) == 0)
    };

  if (sf57_epic_blit(&job) != 0)
    {
      lv_draw_sw_image(draw_unit, draw_dsc, img_coords);
    }
}

void lv_draw_epic_img(lv_draw_unit_t *draw_unit,
                      const lv_draw_image_dsc_t *dsc,
                      const lv_area_t *coords)
{
  if (dsc->opa <= LV_OPA_MIN)
    {
      return;
    }

  if (!dsc->tile)
    {
      _lv_draw_image_normal_helper(draw_unit, dsc, coords, img_draw_core);
    }
  else
    {
      _lv_draw_image_tiled_helper(draw_unit, dsc, coords, img_draw_core);
    }
}

void lv_draw_epic_layer(lv_draw_unit_t *draw_unit,
                        const lv_draw_image_dsc_t *dsc,
                        const lv_area_t *coords)
{
  lv_layer_t *src_layer = (lv_layer_t *)dsc->src;
  if (src_layer == NULL || src_layer->draw_buf == NULL)
    {
      return;
    }

  lv_draw_image_dsc_t img_dsc = *dsc;
  img_dsc.src = src_layer->draw_buf;
  lv_draw_epic_img(draw_unit, &img_dsc, coords);
}

#endif /* LV_USE_DRAW_EPIC */
