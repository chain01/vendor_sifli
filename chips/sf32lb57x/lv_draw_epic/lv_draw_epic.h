/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LV_DRAW_EPIC_H
#define LV_DRAW_EPIC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <lvgl/src/lv_conf_internal.h>

#if LV_USE_DRAW_EPIC

#include <lvgl/src/draw/lv_draw.h>
#include <lvgl/src/draw/sw/lv_draw_sw.h>

typedef struct
{
  lv_draw_unit_t base_unit;
  lv_draw_task_t *task_act;
#if LV_USE_OS
  lv_thread_sync_t sync;
  lv_thread_t thread;
  volatile bool inited;
  volatile bool exit_status;
#endif
} lv_draw_epic_unit_t;

void lv_draw_epic_init(void);
void lv_draw_epic_deinit(void);

void lv_draw_epic_fill(lv_draw_unit_t *draw_unit,
                       const lv_draw_fill_dsc_t *dsc,
                       const lv_area_t *coords);
void lv_draw_epic_img(lv_draw_unit_t *draw_unit,
                      const lv_draw_image_dsc_t *dsc,
                      const lv_area_t *coords);
void lv_draw_epic_layer(lv_draw_unit_t *draw_unit,
                        const lv_draw_image_dsc_t *dsc,
                        const lv_area_t *coords);
void lv_draw_epic_label(lv_draw_unit_t *draw_unit,
                        const lv_draw_label_dsc_t *dsc,
                        const lv_area_t *coords);

#endif /* LV_USE_DRAW_EPIC */

#ifdef __cplusplus
}
#endif

#endif /* LV_DRAW_EPIC_H */
