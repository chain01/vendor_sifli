/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_EPIC_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_EPIC_H

#include <stdbool.h>
#include <stdint.h>

enum sf57_epic_op_e
{
  SF57_EPIC_SOLID,
  SF57_EPIC_RGB565,
  SF57_EPIC_RGB888,
  SF57_EPIC_XRGB8888,
  SF57_EPIC_ARGB8888,
  SF57_EPIC_A8,                /* Alpha mask tinted with rgb */
  SF57_EPIC_RGB565_MASK,       /* Separate A8 plane, e.g. LVGL RGB565A8 */
  SF57_EPIC_ARGB8565,          /* Interleaved 24-bit: RGB565 LE + A8 */
  SF57_EPIC_NOPS
};

enum sf57_epic_mode_e
{
  SF57_EPIC_SW,
  SF57_EPIC_FILL_ONLY,
  SF57_EPIC_FULL
};

struct sf57_epic_blit_s
{
  void *dst;
  const void *src;
  const uint8_t *mask;
  int mask_stride;
  int width;
  int height;
  int dst_stride;              /* Bytes between row starts */
  int src_stride;
  uint32_t rgb;                /* 0xRRGGBB, used for solid fill / A8 tint */
  enum sf57_epic_op_e op;
  uint8_t opacity;
  bool inplace_pad_ok;         /* Caller guarantees 2px horizontal pad in dst */
};

/* Hardware VL arbitrary-angle rotation and scaling directly onto an RGB565
 * destination buffer. Coordinates are in a shared screen space.
 * angle is 0..3599 (0.1 deg clockwise); scale_x/y use LVGL 256 = 1.0x units.
 */

struct sf57_epic_transform_s
{
  void *dst;                   /* Top-left of destination draw buffer */
  int dst_stride;              /* Bytes per row (must be multiple of 4) */
  int dst_x;                   /* Buffer origin X */
  int dst_y;                   /* Buffer origin Y */
  int dst_w;                   /* Buffer width in pixels (even) */
  int dst_h;                   /* Buffer height in pixels */
  int clip_x1;                 /* Inclusive output clip rectangle */
  int clip_y1;
  int clip_x2;
  int clip_y2;
  const void *src;             /* Top-left of unrotated source image */
  int src_stride;              /* Bytes per row of source image */
  int src_x;                   /* Source image origin X before transform */
  int src_y;                   /* Source image origin Y before transform */
  int src_w;                   /* Source width in pixels */
  int src_h;                   /* Source height in pixels */
  int pivot_x;                 /* Rotation/scale pivot relative to src TL */
  int pivot_y;
  int angle;                   /* 0..3599 (0.1 deg clockwise) */
  int scale_x;                 /* LVGL scale: 256 = 1.0x */
  int scale_y;                 /* LVGL scale: 256 = 1.0x */
  uint32_t rgb;                /* 0xRRGGBB tint for SF57_EPIC_A8 */
  enum sf57_epic_op_e op;
  uint8_t opacity;
};

struct sf57_epic_stats_s
{
  enum sf57_epic_mode_e mode;
  uint32_t jobs[SF57_EPIC_NOPS];
  uint32_t pixels[SF57_EPIC_NOPS];
  uint32_t transforms;
  uint32_t transform_pixels;
  uint32_t faults;
  uint32_t staged;
  uint32_t direct;
  uint32_t irqs;
};

/* Zero on completion. A negative return leaves the caller free to render
 * the original operation in software.
 */

int sf57_epic_blit(const struct sf57_epic_blit_s *job);
int sf57_epic_transform(const struct sf57_epic_transform_s *job);
enum sf57_epic_mode_e sf57_epic_getmode(void);
void sf57_epic_getstats(struct sf57_epic_stats_s *stats);
void sf57_epic_reset_stats(void);
int sf57_epic_setmode(enum sf57_epic_mode_e mode);

#endif
