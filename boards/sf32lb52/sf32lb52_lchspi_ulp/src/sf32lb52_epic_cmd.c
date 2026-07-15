/****************************************************************************
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.
 * The ASF licenses this file to you under the Apache License, Version 2.0.
 *
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lvgl/lvgl.h>
#include <lvgl/src/draw/sifli/epic/lv_draw_sifli_epic.h>
#include <lvgl/src/draw/sw/lv_draw_sw.h>
#include <lvgl/src/draw/sw/lv_draw_sw_gradient.h>

#include "sf32lb52_epic.h"

#define EPIC_TEST_WIDTH  16
#define EPIC_TEST_HEIGHT 16
#define EPIC_TEST_BYTES  (EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT * sizeof(uint16_t))
#define EPIC_IMAGE_WIDTH 8
#define EPIC_IMAGE_HEIGHT 8
#define EPIC_IMAGE_STRIDE 10
#define EPIC_STRESS_SIDE 505
#define EPIC_CONT_SOURCE_BYTES 96

static const char *const g_task_names[LV_SIFLI_EPIC_TASK_TYPE_COUNT] =
{
  "fill", "border", "box_shadow", "letter", "label", "image",
  "layer", "line", "arc", "triangle", "mask_rectangle",
  "mask_bitmap", "vector", "type13", "type14", "type15"
};

/* Keep the direct EPIC reference buffers in on-chip SRAM and cache-line
 * aligned so the tests exercise the same addressable memory class as the
 * display draw buffers.  LVGL's dynamic source/destination ownership is
 * validated by the cache maintenance in the EPIC port itself.
 */

static uint16_t g_epic_test_src[EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT]
  __attribute__((aligned(64)));
static uint16_t g_epic_test_dst[EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT]
  __attribute__((aligned(64)));
static uint8_t g_epic_test_cont_src[2][EPIC_CONT_SOURCE_BYTES]
  __attribute__((aligned(64)));

static void epicctl_print_stats(void)
{
  lv_draw_sifli_epic_stats_t draw_stats;
  struct sf32lb52_epic_stats_s port_stats;
  unsigned int i;

  lv_draw_sifli_epic_get_stats(&draw_stats);
  sf32lb52_epic_get_stats(&port_stats);

  printf("EPIC ready=%u pixels=%" PRIu64 "\n",
         sf32lb52_epic_is_ready() ? 1u : 0u, draw_stats.pixels);
  printf("task,evaluated,accepted,completed,fallback,error\n");

  for (i = 0; i < LV_SIFLI_EPIC_TASK_TYPE_COUNT; i++)
    {
      if (draw_stats.evaluated[i] != 0 || draw_stats.accepted[i] != 0 ||
          draw_stats.completed[i] != 0 || draw_stats.fallback[i] != 0 ||
          draw_stats.errors[i] != 0)
        {
          printf("%s,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
                 ",%" PRIu32 "\n",
                 g_task_names[i], draw_stats.evaluated[i],
                 draw_stats.accepted[i], draw_stats.completed[i],
                 draw_stats.fallback[i], draw_stats.errors[i]);
        }
    }

  printf("port submit=%" PRIu32 " complete=%" PRIu32
         " error=%" PRIu32 " timeout=%" PRIu32
         " clean=%" PRIu32 " invalidate=%" PRIu32 "\n",
         port_stats.submit_count, port_stats.complete_count,
         port_stats.error_count, port_stats.timeout_count,
         port_stats.cache_clean_count, port_stats.cache_invalidate_count);
  printf("pipeline task=%" PRIu32 " tail_wait=%" PRIu32
         " normal=%" PRIu32 "/%" PRIu32
         " cont=%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "\n",
         port_stats.task_count, port_stats.task_tail_wait_count,
         port_stats.normal_submit_count, port_stats.normal_wait_count,
         port_stats.cont_start_count, port_stats.cont_repeat_count,
         port_stats.cont_wait_count, port_stats.cont_stop_count);
  printf("gpu busy_us=%" PRIu64 " operations=%" PRIu32 "\n",
         port_stats.busy_time_us, port_stats.busy_op_count);
}

static void epicctl_layer_init(struct sf32lb52_epic_layer_s *layer,
                               void *data, uint16_t width, uint16_t height,
                               uint16_t total_width, int16_t x, int16_t y)
{
  memset(layer, 0, sizeof(*layer));
  layer->data = data;
  layer->format = SF32LB52_EPIC_COLOR_RGB565;
  layer->width = width;
  layer->height = height;
  layer->total_width = total_width;
  layer->x_offset = x;
  layer->y_offset = y;
  layer->alpha = 255;
  layer->data_size = (size_t)total_width * height * sizeof(uint16_t);
  layer->transform.scale_x = SF32LB52_EPIC_SCALE_NONE;
  layer->transform.scale_y = SF32LB52_EPIC_SCALE_NONE;
}

static void epicctl_image_layer_init(
  struct sf32lb52_epic_layer_s *layer, void *data,
  enum sf32lb52_epic_color_format_e format, uint16_t width,
  uint16_t height, uint16_t total_width, int16_t x, int16_t y,
  size_t data_size)
{
  memset(layer, 0, sizeof(*layer));
  layer->data = data;
  layer->format = format;
  layer->width = width;
  layer->height = height;
  layer->total_width = total_width;
  layer->x_offset = x;
  layer->y_offset = y;
  layer->alpha = 255;
  layer->data_size = data_size;
  layer->transform.scale_x = SF32LB52_EPIC_SCALE_NONE;
  layer->transform.scale_y = SF32LB52_EPIC_SCALE_NONE;
}

static bool epicctl_rgb565_close(uint16_t actual, uint16_t expected,
                                 unsigned int tolerance)
{
  int actual_r = (actual >> 11) & 0x1f;
  int actual_g = (actual >> 5) & 0x3f;
  int actual_b = actual & 0x1f;
  int expected_r = (expected >> 11) & 0x1f;
  int expected_g = (expected >> 5) & 0x3f;
  int expected_b = expected & 0x1f;

  return abs(actual_r - expected_r) <= (int)tolerance &&
         abs(actual_g - expected_g) <= (int)tolerance &&
         abs(actual_b - expected_b) <= (int)tolerance;
}

static int epicctl_selftest(void)
{
  struct sf32lb52_epic_layer_s inputs[3];
  struct sf32lb52_epic_layer_s output;
  struct sf32lb52_epic_gradient_s gradient;
  lv_grad_dsc_t sw_gradient;
  uint16_t *src;
  uint16_t *dst;
  uint16_t red;
  uint16_t green;
  uint16_t blue;
  unsigned int x;
  unsigned int y;
  bool initialized_here = false;
  bool submitted = false;
  int ret;

  if (!sf32lb52_epic_is_initialized())
    {
      ret = sf32lb52_epic_initialize();
      if (ret < 0)
        {
          printf("EPIC selftest: initialization failed: %d\n", ret);
          return EXIT_FAILURE;
        }

      initialized_here = true;
    }

  src = g_epic_test_src;
  dst = g_epic_test_dst;
  printf("EPIC selftest buffers: src=%p dst=%p\n", src, dst);

  red = lv_color_to_u16(lv_color_make(255, 0, 0));
  green = lv_color_to_u16(lv_color_make(0, 255, 0));
  blue = lv_color_to_u16(lv_color_make(0, 0, 255));
  memset(dst, 0, EPIC_TEST_BYTES);

  epicctl_layer_init(&output, dst, EPIC_TEST_WIDTH, EPIC_TEST_HEIGHT,
                     EPIC_TEST_WIDTH, 0, 0);
  output.color_en = 1;
  output.color_r = 255;

  ret = sf32lb52_epic_blend_wait(NULL, 0, &output, &submitted);
  if (ret < 0 || !submitted)
    {
      printf("EPIC selftest: fill submit failed: %d submitted=%u\n",
             ret, submitted ? 1u : 0u);
      goto failed;
    }

  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          if (dst[y * EPIC_TEST_WIDTH + x] != red)
            {
              printf("EPIC selftest: fill mismatch at %u,%u: %04x != %04x\n",
                     x, y, dst[y * EPIC_TEST_WIDTH + x], red);
              goto failed;
            }
        }
    }

  for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
    {
      src[x] = green;
      dst[x] = red;
    }

  epicctl_layer_init(&inputs[0], dst, EPIC_TEST_WIDTH, EPIC_TEST_HEIGHT,
                     EPIC_TEST_WIDTH, 0, 0);
  epicctl_layer_init(&inputs[1], src, 8, 8, EPIC_TEST_WIDTH, 4, 4);
  epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4], 8, 8,
                     EPIC_TEST_WIDTH, 4, 4);

  ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
  if (ret < 0)
    {
      printf("EPIC selftest: blit submit failed: %d\n", ret);
      goto failed;
    }

  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          uint16_t expected = x >= 4 && x < 12 && y >= 4 && y < 12 ?
                              green : red;
          if (dst[y * EPIC_TEST_WIDTH + x] != expected)
            {
              printf("EPIC selftest: blit mismatch at %u,%u: %04x != %04x\n",
                     x, y, dst[y * EPIC_TEST_WIDTH + x], expected);
              goto failed;
            }
        }
    }

  /* Blend a 50% red fill over a blue background in an 8x8 sub-rectangle.
   * A small RGB565 channel tolerance covers the different but valid rounding
   * used by LVGL's software mixer and the EPIC fixed-point datapath.
   */

  for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
    {
      dst[x] = blue;
    }

  epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4], 8, 8,
                     EPIC_TEST_WIDTH, 4, 4);
  output.color_en = 1;
  output.color_r = 255;
  inputs[0] = output;
  inputs[0].color_en = 0;
  inputs[0].alpha = 128;

  ret = sf32lb52_epic_blend_wait(inputs, 1, &output, NULL);
  if (ret < 0)
    {
      printf("EPIC selftest: alpha fill submit failed: %d\n", ret);
      goto failed;
    }

  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          bool inside = x >= 4 && x < 12 && y >= 4 && y < 12;
          uint16_t expected = inside ?
                              lv_color_16_16_mix(red, blue, 128) : blue;
          unsigned int tolerance = inside ? 1 : 0;

          if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                    expected, tolerance))
            {
              printf("EPIC selftest: alpha fill mismatch at %u,%u: "
                     "%04x != %04x\n", x, y,
                     dst[y * EPIC_TEST_WIDTH + x], expected);
              goto failed;
            }
        }
    }

  /* Verify opaque horizontal and vertical two-stop gradients in a strided
   * sub-rectangle, including untouched sentinel pixels around the target.
   */

  memset(&sw_gradient, 0, sizeof(sw_gradient));
  sw_gradient.stops_count = 2;
  sw_gradient.stops[0].color = lv_color_make(255, 0, 0);
  sw_gradient.stops[0].opa = LV_OPA_COVER;
  sw_gradient.stops[0].frac = 0;
  sw_gradient.stops[1].color = lv_color_make(0, 0, 255);
  sw_gradient.stops[1].opa = LV_OPA_COVER;
  sw_gradient.stops[1].frac = 255;

  memset(&gradient, 0, sizeof(gradient));
  gradient.color_r[0][0] = 255;
  gradient.color_r[1][0] = 255;
  gradient.color_b[0][1] = 255;
  gradient.color_b[1][1] = 255;
  gradient.color_a[0][0] = 255;
  gradient.color_a[0][1] = 255;
  gradient.color_a[1][0] = 255;
  gradient.color_a[1][1] = 255;

  for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
    {
      dst[x] = green;
    }

  epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4], 8, 8,
                     EPIC_TEST_WIDTH, 4, 4);
  ret = sf32lb52_epic_gradient_wait(&output, &gradient, NULL);
  if (ret < 0)
    {
      printf("EPIC selftest: horizontal gradient submit failed: %d\n", ret);
      goto failed;
    }

  sw_gradient.dir = LV_GRAD_DIR_HOR;
  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          uint16_t expected = green;
          unsigned int tolerance = 0;

          if (x >= 4 && x < 12 && y >= 4 && y < 12)
            {
              lv_grad_color_t color;
              lv_opa_t opa;

              lv_gradient_color_calculate(&sw_gradient, 8, x - 4,
                                          &color, &opa);
              expected = lv_color_to_u16(color);
              tolerance = 2;
            }

          if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                    expected, tolerance))
            {
              printf("EPIC selftest: horizontal gradient mismatch at "
                     "%u,%u: %04x != %04x\n", x, y,
                     dst[y * EPIC_TEST_WIDTH + x], expected);
              goto failed;
            }
        }
    }

  for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
    {
      dst[x] = green;
    }

  memset(&gradient, 0, sizeof(gradient));
  gradient.color_r[0][0] = 255;
  gradient.color_r[0][1] = 255;
  gradient.color_b[1][0] = 255;
  gradient.color_b[1][1] = 255;
  gradient.color_a[0][0] = 255;
  gradient.color_a[0][1] = 255;
  gradient.color_a[1][0] = 255;
  gradient.color_a[1][1] = 255;

  ret = sf32lb52_epic_gradient_wait(&output, &gradient, NULL);
  if (ret < 0)
    {
      printf("EPIC selftest: vertical gradient submit failed: %d\n", ret);
      goto failed;
    }

  sw_gradient.dir = LV_GRAD_DIR_VER;
  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          uint16_t expected = green;
          unsigned int tolerance = 0;

          if (x >= 4 && x < 12 && y >= 4 && y < 12)
            {
              lv_grad_color_t color;
              lv_opa_t opa;

              lv_gradient_color_calculate(&sw_gradient, 8, y - 4,
                                          &color, &opa);
              expected = lv_color_to_u16(color);
              tolerance = 2;
            }

          if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                    expected, tolerance))
            {
              printf("EPIC selftest: vertical gradient mismatch at "
                     "%u,%u: %04x != %04x\n", x, y,
                     dst[y * EPIC_TEST_WIDTH + x], expected);
              goto failed;
            }
        }
    }

  /* Convert a strided, non-symmetric RGB888 image into the RGB565 target.
   * B/G/R byte order and untouched pixels outside the output rectangle are
   * both checked explicitly.
   */

  {
    uint8_t *image = (uint8_t *)src;
    uint16_t background = lv_color_to_u16(lv_color_make(17, 67, 211));
    size_t stride = EPIC_IMAGE_STRIDE * 3;

    memset(image, 0xa5, EPIC_TEST_BYTES);
    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            size_t offset = y * stride + x * 3;
            image[offset + 0] = (uint8_t)(11 + x * 7 + y * 3);
            image[offset + 1] = (uint8_t)(29 + x * 5 + y * 11);
            image[offset + 2] = (uint8_t)(53 + x * 13 + y * 2);
          }
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        dst[x] = background;
      }

    epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4],
                       EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                       EPIC_TEST_WIDTH, 4, 4);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], image,
                             SF32LB52_EPIC_COLOR_RGB888,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_STRIDE, 4, 4,
                             (EPIC_IMAGE_HEIGHT - 1) * stride +
                             EPIC_IMAGE_WIDTH * 3);

    ret = sf32lb52_epic_blend_wait(&inputs[1], 1, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: RGB888 image submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_TEST_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_TEST_WIDTH; x++)
          {
            uint16_t expected = background;
            unsigned int tolerance = 0;

            if (x >= 4 && x < 12 && y >= 4 && y < 12)
              {
                size_t offset = (y - 4) * stride + (x - 4) * 3;
                expected = lv_color_to_u16(
                  lv_color_make(image[offset + 2], image[offset + 1],
                                image[offset + 0]));
                tolerance = 1;
              }

            if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                      expected, tolerance))
              {
                printf("EPIC selftest: RGB888 image mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       dst[y * EPIC_TEST_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }

  /* ARGB8888 uses straight alpha in B/G/R/A byte order.  The repeating
   * alpha vector includes transparent, fractional, and fully opaque pixels.
   */

  {
    static const uint8_t alpha_values[EPIC_IMAGE_WIDTH] =
      {0, 32, 64, 96, 128, 192, 224, 255};
    uint8_t *image = (uint8_t *)src;
    uint16_t background = lv_color_to_u16(lv_color_make(23, 101, 197));
    size_t stride = EPIC_IMAGE_STRIDE * 4;

    memset(image, 0x5a, EPIC_TEST_BYTES);
    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            size_t offset = y * stride + x * 4;
            image[offset + 0] = (uint8_t)(19 + x * 9);
            image[offset + 1] = (uint8_t)(41 + y * 17);
            image[offset + 2] = (uint8_t)(211 - x * 11 - y * 3);
            image[offset + 3] = alpha_values[x];
          }
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        dst[x] = background;
      }

    epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4],
                       EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                       EPIC_TEST_WIDTH, 4, 4);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], image,
                             SF32LB52_EPIC_COLOR_ARGB8888,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_STRIDE, 4, 4,
                             (EPIC_IMAGE_HEIGHT - 1) * stride +
                             EPIC_IMAGE_WIDTH * 4);

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: ARGB8888 image submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_TEST_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_TEST_WIDTH; x++)
          {
            uint16_t expected = background;
            unsigned int tolerance = 0;

            if (x >= 4 && x < 12 && y >= 4 && y < 12)
              {
                size_t offset = (y - 4) * stride + (x - 4) * 4;
                uint16_t foreground = lv_color_to_u16(
                  lv_color_make(image[offset + 2], image[offset + 1],
                                image[offset + 0]));
                expected = lv_color_16_16_mix(foreground, background,
                                               image[offset + 3]);
                tolerance = 2;
              }

            if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                      expected, tolerance))
              {
                printf("EPIC selftest: ARGB8888 image mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       dst[y * EPIC_TEST_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }

  /* Exercise the SDK-aligned single-layer transform path directly.  This is
   * an ordinary straight-alpha ARGB8888 image; RGB565A8 transform is expected
   * to stay on LVGL's software path and is deliberately not materialized into
   * a benchmark-specific intermediate buffer.
   */

  {
    static const uint8_t alpha_values[EPIC_IMAGE_WIDTH] =
      {0, 32, 64, 96, 128, 192, 224, 255};
    uint8_t *argb = (uint8_t *)dst;
    size_t argb_size = EPIC_IMAGE_WIDTH * EPIC_IMAGE_HEIGHT * 4;
    uint8_t global_opa = 192;
    uint16_t background = lv_color_to_u16(lv_color_make(23, 101, 197));

    memset(argb, 0, EPIC_TEST_BYTES);
    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            size_t offset = (y * EPIC_IMAGE_WIDTH + x) * 4;
            bool odd = ((x + y) & 1) != 0;

            argb[offset + 0] = odd ? 0 : 0;
            argb[offset + 1] = odd ? 0 : 255;
            argb[offset + 2] = odd ? 255 : 0;
            argb[offset + 3] = alpha_values[x];
          }
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        src[x] = background;
      }

    epicctl_layer_init(&output, src, EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                       EPIC_IMAGE_WIDTH, 0, 0);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], argb,
                             SF32LB52_EPIC_COLOR_ARGB8888,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_WIDTH, 0, 0, argb_size);
    inputs[1].alpha = global_opa;
    inputs[1].transform.angle = 1800;
    inputs[1].transform.pivot_x = EPIC_IMAGE_WIDTH / 2;
    inputs[1].transform.pivot_y = EPIC_IMAGE_HEIGHT / 2;

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: ARGB8888 rotate submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            uint16_t expected = background;

            /* Match lv_draw_sw_transform(): for a pivot at (4,4), inverse
             * 180-degree mapping sends destination 0 to source 8 (outside)
             * and destinations 1..7 to sources 7..1.
             */

            if (x > 0 && y > 0)
              {
                size_t sx = EPIC_IMAGE_WIDTH - x;
                size_t sy = EPIC_IMAGE_HEIGHT - y;
                size_t offset = (sy * EPIC_IMAGE_WIDTH + sx) * 4;
                uint16_t foreground = lv_color_to_u16(
                  lv_color_make(argb[offset + 2], argb[offset + 1],
                                argb[offset + 0]));
                lv_opa_t effective = LV_OPA_MIX2(argb[offset + 3],
                                                  global_opa);
                expected = lv_color_16_16_mix(foreground, background,
                                               effective);
              }

            if (!epicctl_rgb565_close(src[y * EPIC_IMAGE_WIDTH + x],
                                      expected, 2))
              {
                printf("EPIC selftest: ARGB8888 rotate mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       src[y * EPIC_IMAGE_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }

  /* Validate the SDK pivot-replacement path with a non-center pivot, an
   * arbitrary 37-degree angle, and an output clipped to a small region around
   * that pivot.  A constant source makes every expected sample unambiguous
   * while still exercising visible-area and interpolation-halo calculations.
   */

  {
    const unsigned int source_side = 15;
    const unsigned int output_side = 3;

    for (x = 0; x < source_side * source_side; x++)
      {
        dst[x] = green;
      }

    for (x = 0; x < output_side * output_side; x++)
      {
        src[x] = red;
      }

    epicctl_layer_init(&output, src, output_side, output_side,
                       output_side, 1, 10);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], dst,
                             SF32LB52_EPIC_COLOR_RGB565,
                             source_side, source_side, source_side,
                             0, 0, source_side * source_side * 2);
    inputs[1].transform.angle = 370;
    inputs[1].transform.pivot_x = 2;
    inputs[1].transform.pivot_y = 11;

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: arbitrary-pivot rotate submit failed: %d\n",
               ret);
        goto failed;
      }

    for (x = 0; x < output_side * output_side; x++)
      {
        if (!epicctl_rgb565_close(src[x], green, 1))
          {
            printf("EPIC selftest: arbitrary-pivot rotate mismatch at %u: "
                   "%04x != %04x\n", x, src[x], green);
            goto failed;
          }
      }
  }

  /* Validate inverse-pitch scale mapping independently of rotation.  A
   * constant 8x8 RGB565 image scaled to 1/2 must cover exactly a 4x4 target;
   * the surrounding 16x16 sentinel must remain untouched.
   */

  {
    for (x = 0; x < EPIC_IMAGE_WIDTH * EPIC_IMAGE_HEIGHT; x++)
      {
        dst[x] = green;
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        src[x] = red;
      }

    epicctl_layer_init(&output, &src[4 * EPIC_TEST_WIDTH + 4], 4, 4,
                       EPIC_TEST_WIDTH, 4, 4);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], dst,
                             SF32LB52_EPIC_COLOR_RGB565,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_WIDTH, 4, 4,
                             EPIC_IMAGE_WIDTH * EPIC_IMAGE_HEIGHT * 2);
    inputs[1].transform.pivot_x = 0;
    inputs[1].transform.pivot_y = 0;
    inputs[1].transform.scale_x = SF32LB52_EPIC_SCALE_NONE * 2;
    inputs[1].transform.scale_y = SF32LB52_EPIC_SCALE_NONE * 2;

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: RGB565 scale submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_TEST_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_TEST_WIDTH; x++)
          {
            uint16_t expected = x >= 4 && x < 8 && y >= 4 && y < 8 ?
                                green : red;
            if (src[y * EPIC_TEST_WIDTH + x] != expected)
              {
                printf("EPIC selftest: RGB565 scale mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       src[y * EPIC_TEST_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }


  /* RGB565A8 is represented to EPIC as an RGB565 foreground immediately
   * followed by an A8 MASK layer.  The source contains padding in
   * both planes to verify that their independent strides are honored.
   */

  {
    static const uint8_t alpha_values[EPIC_IMAGE_WIDTH] =
      {0, 32, 64, 96, 128, 192, 224, 255};
    uint8_t *image = (uint8_t *)src;
    uint16_t *rgb = (uint16_t *)image;
    size_t rgb_stride = EPIC_IMAGE_STRIDE * 2;
    size_t rgb_plane_size = rgb_stride * EPIC_IMAGE_HEIGHT;
    uint8_t *alpha = image + rgb_plane_size;
    uint8_t global_opa = 192;
    uint16_t background = lv_color_to_u16(lv_color_make(31, 149, 83));

    memset(image, 0xc3, EPIC_TEST_BYTES);
    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            rgb[y * EPIC_IMAGE_STRIDE + x] = lv_color_to_u16(
              lv_color_make(197 - x * 9, 17 + y * 21, 43 + x * 11));
            alpha[y * EPIC_IMAGE_STRIDE + x] = alpha_values[x];
          }
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        dst[x] = background;
      }

    epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4],
                       EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                       EPIC_TEST_WIDTH, 4, 4);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], rgb,
                             SF32LB52_EPIC_COLOR_RGB565,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_STRIDE, 4, 4,
                             (EPIC_IMAGE_HEIGHT - 1) * rgb_stride +
                             EPIC_IMAGE_WIDTH * 2);
    inputs[1].alpha = global_opa;
    epicctl_image_layer_init(&inputs[2], alpha,
                             SF32LB52_EPIC_COLOR_A8,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_STRIDE, 4, 4,
                             (EPIC_IMAGE_HEIGHT - 1) * EPIC_IMAGE_STRIDE +
                             EPIC_IMAGE_WIDTH);
    inputs[2].alpha_mode = SF32LB52_EPIC_ALPHA_MASK;

    ret = sf32lb52_epic_blend_wait(inputs, 3, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: RGB565A8 image submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_TEST_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_TEST_WIDTH; x++)
          {
            uint16_t expected = background;
            unsigned int tolerance = 0;

            if (x >= 4 && x < 12 && y >= 4 && y < 12)
              {
                unsigned int sx = x - 4;
                unsigned int sy = y - 4;
                uint16_t foreground = rgb[sy * EPIC_IMAGE_STRIDE + sx];
                expected = lv_color_16_16_mix(
                  foreground, background,
                  LV_OPA_MIX2(alpha[sy * EPIC_IMAGE_STRIDE + sx],
                              global_opa));
                tolerance = 2;
              }

            if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                      expected, tolerance))
              {
                printf("EPIC selftest: RGB565A8 image mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       dst[y * EPIC_TEST_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }

  /* An A8 image is a fixed RGB color modulated by the pixel alpha and the
   * image descriptor's global opacity.  Use a non-cover global value so a
   * backend that accidentally ignores either factor is detected.
   */

  {
    static const uint8_t alpha_values[EPIC_IMAGE_WIDTH] =
      {0, 32, 64, 96, 128, 192, 224, 255};
    uint8_t *image = (uint8_t *)src;
    uint8_t global_opa = 192;
    uint16_t foreground = lv_color_to_u16(lv_color_make(229, 73, 37));
    uint16_t background = lv_color_to_u16(lv_color_make(13, 119, 203));

    memset(image, 0x6d, EPIC_TEST_BYTES);
    for (y = 0; y < EPIC_IMAGE_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_IMAGE_WIDTH; x++)
          {
            image[y * EPIC_IMAGE_STRIDE + x] = alpha_values[x];
          }
      }

    for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
      {
        dst[x] = background;
      }

    epicctl_layer_init(&output, &dst[4 * EPIC_TEST_WIDTH + 4],
                       EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                       EPIC_TEST_WIDTH, 4, 4);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], image,
                             SF32LB52_EPIC_COLOR_A8,
                             EPIC_IMAGE_WIDTH, EPIC_IMAGE_HEIGHT,
                             EPIC_IMAGE_STRIDE, 4, 4,
                             (EPIC_IMAGE_HEIGHT - 1) * EPIC_IMAGE_STRIDE +
                             EPIC_IMAGE_WIDTH);
    inputs[1].alpha = global_opa;
    inputs[1].color_en = true;
    inputs[1].color_r = 229;
    inputs[1].color_g = 73;
    inputs[1].color_b = 37;

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: A8 image submit failed: %d\n", ret);
        goto failed;
      }

    for (y = 0; y < EPIC_TEST_HEIGHT; y++)
      {
        for (x = 0; x < EPIC_TEST_WIDTH; x++)
          {
            uint16_t expected = background;
            unsigned int tolerance = 0;

            if (x >= 4 && x < 12 && y >= 4 && y < 12)
              {
                uint8_t effective = LV_OPA_MIX2(
                  image[(y - 4) * EPIC_IMAGE_STRIDE + (x - 4)],
                  global_opa);
                expected = lv_color_16_16_mix(foreground, background,
                                               effective);
                tolerance = 2;
              }

            if (!epicctl_rgb565_close(dst[y * EPIC_TEST_WIDTH + x],
                                      expected, tolerance))
              {
                printf("EPIC selftest: A8 image mismatch at %u,%u: "
                       "%04x != %04x\n", x, y,
                       dst[y * EPIC_TEST_WIDTH + x], expected);
                goto failed;
              }
          }
      }
  }

  /* A8 is also a regular one-layer transform source in the SDK backend.
   * Rotate an odd-sized fully covered glyph-like mask around its center so
   * every destination pixel has an unambiguous source sample.
   */

  {
    const unsigned int side = 7;
    uint8_t *image = (uint8_t *)dst;

    memset(image, 255, side * side);
    for (x = 0; x < side * side; x++)
      {
        src[x] = red;
      }

    epicctl_layer_init(&output, src, side, side, side, 0, 0);
    inputs[0] = output;
    epicctl_image_layer_init(&inputs[1], image,
                             SF32LB52_EPIC_COLOR_A8,
                             side, side, side, 0, 0, side * side);
    inputs[1].color_en = true;
    inputs[1].color_g = 255;
    inputs[1].transform.angle = 1800;
    inputs[1].transform.pivot_x = side / 2;
    inputs[1].transform.pivot_y = side / 2;

    ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
    if (ret < 0)
      {
        printf("EPIC selftest: A8 rotate submit failed: %d\n", ret);
        goto failed;
      }

    for (x = 0; x < side * side; x++)
      {
        if (!epicctl_rgb565_close(src[x], green, 1))
          {
            printf("EPIC selftest: A8 rotate mismatch at %u: %04x != %04x\n",
                   x, src[x], green);
            goto failed;
          }
      }
  }

  if (initialized_here)
    {
      sf32lb52_epic_uninitialize();
    }

  printf("EPIC selftest: PASS (fill + H/V gradient + RGB565/RGB888/ARGB8888/"
         "RGB565A8/A8 images + ARGB8888/A8/arbitrary-pivot rotate + "
         "RGB565 scale)\n");
  return EXIT_SUCCESS;

failed:
  if (initialized_here)
    {
      sf32lb52_epic_uninitialize();
    }

  printf("EPIC selftest: FAIL\n");
  return EXIT_FAILURE;
}

static int epicctl_conttest(void)
{
  static const struct
  {
    uint8_t width;
    uint8_t height;
    uint8_t stride;
    uint8_t x;
    uint8_t y;
  } cases[] =
  {
    {3, 5, 3, 1, 1},
    {7, 6, 7, 6, 1},
    {5, 4, 5, 1, 10},
    {8, 5, 9, 7, 9},
  };
  struct sf32lb52_epic_layer_s inputs[2];
  struct sf32lb52_epic_layer_s output;
  uint16_t *expected = g_epic_test_src;
  uint16_t *actual = g_epic_test_dst;
  uint16_t foreground = lv_color_to_u16(lv_color_make(241, 233, 219));
  uint16_t background = lv_color_to_u16(lv_color_make(17, 53, 79));
  bool initialized_here = false;
  bool task_active = false;
  unsigned int case_index;
  unsigned int slot;
  unsigned int x;
  unsigned int y;
  int end_ret;
  int ret;

  if (!sf32lb52_epic_is_initialized())
    {
      ret = sf32lb52_epic_initialize();
      if (ret < 0)
        {
          printf("EPIC conttest: initialization failed: %d\n", ret);
          return EXIT_FAILURE;
        }

      initialized_here = true;
    }

  for (x = 0; x < EPIC_TEST_WIDTH * EPIC_TEST_HEIGHT; x++)
    {
      expected[x] = background;
      actual[x] = background;
    }

  ret = sf32lb52_epic_task_begin();
  if (ret < 0)
    {
      printf("EPIC conttest: task begin failed: %d\n", ret);
      goto out;
    }

  task_active = true;
  for (case_index = 0; case_index < sizeof(cases) / sizeof(cases[0]);
       case_index++)
    {
      uint8_t *source;
      bool submitted = false;

      slot = case_index & 1u;
      source = g_epic_test_cont_src[slot];
      memset(source, 0xa5, EPIC_CONT_SOURCE_BYTES);

      for (y = 0; y < cases[case_index].height; y++)
        {
          for (x = 0; x < cases[case_index].width; x++)
            {
              uint8_t alpha =
                (uint8_t)((x * 37u + y * 53u + case_index * 29u) & 0xffu);
              unsigned int dst_x = cases[case_index].x + x;
              unsigned int dst_y = cases[case_index].y + y;

              source[y * cases[case_index].stride + x] = alpha;
              expected[dst_y * EPIC_TEST_WIDTH + dst_x] =
                lv_color_16_16_mix(foreground,
                                   expected[dst_y * EPIC_TEST_WIDTH + dst_x],
                                   alpha);
            }
        }

      epicctl_layer_init(&output,
                         &actual[cases[case_index].y * EPIC_TEST_WIDTH +
                                 cases[case_index].x],
                         cases[case_index].width,
                         cases[case_index].height,
                         EPIC_TEST_WIDTH,
                         cases[case_index].x,
                         cases[case_index].y);
      inputs[0] = output;
      inputs[0].color_en = false;
      epicctl_image_layer_init(
        &inputs[1], source, SF32LB52_EPIC_COLOR_A8,
        cases[case_index].width, cases[case_index].height,
        cases[case_index].stride, cases[case_index].x,
        cases[case_index].y,
        (size_t)(cases[case_index].height - 1) *
          cases[case_index].stride + cases[case_index].width);
      inputs[1].color_en = true;
      inputs[1].color_r = 241;
      inputs[1].color_g = 233;
      inputs[1].color_b = 219;

      ret = sf32lb52_epic_cont_blend_submit(inputs, 2, &output,
                                             &submitted);
      if (ret < 0 || !submitted)
        {
          printf("EPIC conttest: case %u submit failed: %d submitted=%u\n",
                 case_index, ret, submitted ? 1u : 0u);
          goto task_out;
        }
    }

task_out:
  end_ret = sf32lb52_epic_task_end();
  task_active = false;
  if (ret >= 0 && end_ret < 0)
    {
      ret = end_ret;
    }

  if (ret < 0)
    {
      printf("EPIC conttest: task end failed: %d\n", ret);
      goto out;
    }

  for (y = 0; y < EPIC_TEST_HEIGHT; y++)
    {
      for (x = 0; x < EPIC_TEST_WIDTH; x++)
        {
          unsigned int index = y * EPIC_TEST_WIDTH + x;

          if (!epicctl_rgb565_close(actual[index], expected[index], 2))
            {
              printf("EPIC conttest: mismatch at %u,%u: %04x != %04x\n",
                     x, y, actual[index], expected[index]);
              ret = -EIO;
              goto out;
            }
        }
    }

  printf("EPIC conttest: PASS (4 varying A8 glyphs, two staging slots)\n");
  ret = 0;

out:
  if (task_active)
    {
      sf32lb52_epic_task_end();
    }

  if (initialized_here)
    {
      sf32lb52_epic_uninitialize();
    }

  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

static int epicctl_transformtest(unsigned int side, bool transform)
{
  struct sf32lb52_epic_layer_s inputs[2];
  struct sf32lb52_epic_layer_s output;
  struct sf32lb52_epic_stats_s before;
  struct sf32lb52_epic_stats_s after;
  size_t pixel_count;
  size_t bytes;
  uint16_t *source = NULL;
  uint16_t *target = NULL;
  uint16_t foreground;
  uint16_t background;
  bool initialized_here = false;
  unsigned int iteration;
  size_t i;
  int ret = EXIT_FAILURE;

  if (side == 0 || side > EPIC_STRESS_SIDE ||
      (transform && (side & 1u) == 0))
    {
      printf("EPIC transformtest: side must be 1..%u and odd for rotate\n",
             EPIC_STRESS_SIDE);
      return EXIT_FAILURE;
    }

  pixel_count = (size_t)side * side;
  bytes = pixel_count * sizeof(uint16_t);

  if (!sf32lb52_epic_is_initialized())
    {
      int init_ret = sf32lb52_epic_initialize();
      if (init_ret < 0)
        {
          printf("EPIC transformtest: initialization failed: %d\n",
                 init_ret);
          return EXIT_FAILURE;
        }

      initialized_here = true;
    }

  source = memalign(64, bytes);
  target = memalign(64, bytes);
  if (source == NULL || target == NULL)
    {
      printf("EPIC transformtest: allocation failed (%zu bytes x 2)\n",
             bytes);
      goto out;
    }

  printf("EPIC transformtest buffers: source=%p target=%p bytes=%zu\n",
         source, target, bytes);

  foreground = lv_color_to_u16(lv_color_make(17, 211, 73));
  background = lv_color_to_u16(lv_color_make(197, 29, 151));
  for (i = 0; i < pixel_count; i++)
    {
      source[i] = foreground;
    }

  epicctl_layer_init(&output, target, side, side, side, 0, 0);
  inputs[0] = output;
  epicctl_image_layer_init(&inputs[1], source,
                           SF32LB52_EPIC_COLOR_RGB565,
                           side, side, side, 0, 0, bytes);
  inputs[1].transform.angle = transform ? 1800 : 0;
  inputs[1].transform.pivot_x = side / 2;
  inputs[1].transform.pivot_y = side / 2;

  sf32lb52_epic_get_stats(&before);
  for (iteration = 0; iteration < 3; iteration++)
    {
      for (i = 0; i < pixel_count; i++)
        {
          target[i] = background;
        }

      ret = sf32lb52_epic_blend_wait(inputs, 2, &output, NULL);
      if (ret < 0)
        {
          printf("EPIC transformtest: iteration %u submit failed: %d\n",
                 iteration, ret);
          ret = EXIT_FAILURE;
          goto out;
        }

      for (i = 0; i < pixel_count; i++)
        {
          unsigned int px = i % side;
          unsigned int py = i / side;
          bool interpolation_edge = transform &&
            (px < 2 || py < 2 || px + 2 >= side || py + 2 >= side);
          bool matches = transform ?
            epicctl_rgb565_close(target[i], foreground, 1) :
            target[i] == foreground;

          if (!matches && !interpolation_edge)
            {
              printf("EPIC transformtest: iteration %u mismatch at %u,%u: "
                     "%04x != %04x\n", iteration, px, py,
                     target[i], foreground);
              ret = EXIT_FAILURE;
              goto out;
            }
        }
    }

  sf32lb52_epic_get_stats(&after);
  if (after.submit_count - before.submit_count != 3 ||
      after.complete_count - before.complete_count != 3 ||
      after.error_count != before.error_count ||
      after.timeout_count != before.timeout_count)
    {
      printf("EPIC transformtest: counters invalid submit=%" PRIu32
             " complete=%" PRIu32 " error=%" PRIu32
             " timeout=%" PRIu32 "\n",
             after.submit_count - before.submit_count,
             after.complete_count - before.complete_count,
             after.error_count - before.error_count,
             after.timeout_count - before.timeout_count);
      ret = EXIT_FAILURE;
      goto out;
    }

  printf("EPIC transformtest: PASS (%ux%u RGB565, %s, 3 rounds)\n",
         side, side, transform ? "180deg" : "plain");
  ret = EXIT_SUCCESS;

out:
  free(target);
  free(source);
  if (initialized_here)
    {
      sf32lb52_epic_uninitialize();
    }

  return ret;
}

int main(int argc, char *argv[])
{
  if (argc < 2 || strcmp(argv[1], "stat") == 0)
    {
      epicctl_print_stats();
      return EXIT_SUCCESS;
    }

  if (strcmp(argv[1], "reset") == 0)
    {
      lv_draw_sifli_epic_reset_stats();
      printf("EPIC statistics reset\n");
      return EXIT_SUCCESS;
    }

  if (strcmp(argv[1], "selftest") == 0)
    {
      return epicctl_selftest();
    }

  if (strcmp(argv[1], "conttest") == 0)
    {
      return epicctl_conttest();
    }

  if (strcmp(argv[1], "transformtest") == 0)
    {
      unsigned long side = EPIC_STRESS_SIDE;
      bool transform = true;

      if (argc >= 3)
        {
          char *end;
          side = strtoul(argv[2], &end, 0);
          if (*argv[2] == '\0' || *end != '\0' || side > UINT_MAX)
            {
              printf("EPIC transformtest: invalid side '%s'\n", argv[2]);
              return EXIT_FAILURE;
            }
        }

      if (argc >= 4)
        {
          if (strcmp(argv[3], "plain") == 0)
            {
              transform = false;
            }
          else if (strcmp(argv[3], "rotate") != 0)
            {
              printf("EPIC transformtest: mode must be plain or rotate\n");
              return EXIT_FAILURE;
            }
        }

      return epicctl_transformtest((unsigned int)side, transform);
    }

  printf("Usage: epicctl {stat|reset|selftest|conttest|"
         "transformtest [odd-side] "
         "[plain|rotate]}\n");
  return EXIT_FAILURE;
}
