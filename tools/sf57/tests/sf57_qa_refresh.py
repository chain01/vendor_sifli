# SPDX-License-Identifier: Apache-2.0
"""Exercise the LCD QuickApp refresh hook against a small LVGL event model."""
from pathlib import Path
import subprocess
import tempfile

vendor = Path(__file__).resolve().parents[3]
board = vendor / "boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"
source = (board / "apps/sf57_lvinput.c").read_text()
start = source.index("#define PAGE_WAIT_MS")
end = source.index("\n}", source.index("lv_result_t __wrap_lv_display_send_event", start))
hook = source[start:end + 2]

model = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef enum { LV_EVENT_REFR_START, LV_EVENT_REFR_READY } lv_event_code_t;
typedef enum { LV_RESULT_INVALID, LV_RESULT_OK } lv_result_t;
typedef struct obj { unsigned count; bool hidden; struct obj *children; } lv_obj_t;
typedef struct { bool resumed; } lv_timer_t;
typedef struct {
    lv_obj_t screen, top, bottom, sys, *prev;
    lv_timer_t timer;
    unsigned starts, finishes, redraws, clears;
    bool disabled, attach, deleted;
} lv_display_t;
static lv_display_t lcd, other;
static lv_obj_t children[] = {{.hidden=true}, {.hidden=false}};
static uint32_t tick;
#define lv_tick_get() tick
#define lv_tick_elaps(t) ((uint32_t)(tick - (t)))
#define lv_obj_get_child_count(o) ((o)->count)
#define lv_obj_get_child(o, i) (&(o)->children[i])
#define lv_obj_has_flag(o, f) ((o)->hidden)
#define lv_display_get_screen_active(d) (&(d)->screen)
#define lv_display_get_screen_prev(d) ((d)->prev)
#define lv_display_get_layer_top(d) (&(d)->top)
#define lv_display_get_layer_sys(d) (&(d)->sys)
#define lv_display_get_layer_bottom(d) (&(d)->bottom)
#define lv_display_get_refr_timer(d) (&(d)->timer)
#define lv_timer_resume(t) ((t)->resumed = true)
#define lv_display_is_invalidation_enabled(d) (!(d)->disabled)
#define _lv_inv_area(d, a) (assert((a) == NULL && !(d)->disabled), (d)->clears++)
#define lv_obj_invalidate(s) (assert((s) == &lcd.screen && !lcd.disabled), lcd.redraws++)
static void lv_display_enable_invalidation(lv_display_t *d, bool enable) {
    assert(enable == d->disabled);
    d->disabled = !enable;
}
lv_result_t __real_lv_display_send_event(lv_display_t *d, lv_event_code_t code, void *p) {
    assert(!p && !d->disabled);
    if (d->deleted) return LV_RESULT_INVALID;
    if (code == LV_EVENT_REFR_START) {
        d->starts++;
        if (d->attach) d->screen = (lv_obj_t){2, false, children};
    } else d->finishes++;
    return LV_RESULT_OK;
}
"""

cases = r"""
static void refresh(lv_display_t *d, bool defer, bool full) {
    unsigned n = d->starts, clears = d->clears, redraws = d->redraws;
    d->timer.resumed = false;
    assert(__wrap_lv_display_send_event(d, LV_EVENT_REFR_START, NULL) == LV_RESULT_OK);
    assert(d->disabled == defer && d->clears == clears + defer);
    assert(d->redraws == redraws + full);
    assert(__wrap_lv_display_send_event(d, LV_EVENT_REFR_READY, NULL) == LV_RESULT_OK);
    assert(d->starts == n + 1 && d->finishes == n + 1 && !d->disabled);
    assert(!defer || d->timer.resumed);
}
int main(void) {
    g_page.disp = &lcd;
    refresh(&lcd, true, false);
    refresh(&other, false, false);
    lcd.attach = true;                     /* UIKit attaches during REFR_START */
    refresh(&lcd, false, true);
    lcd.attach = false;
    refresh(&lcd, false, false);           /* No perpetual full invalidation */
    lcd.screen.count = 1;                  /* Only hidden child remains */
    tick = UINT32_MAX - 100;
    refresh(&lcd, true, false);
    tick += PAGE_WAIT_MS - 1;
    refresh(&lcd, true, false);
    tick++;
    refresh(&lcd, false, true);            /* Timeout across clock wrap */
    refresh(&lcd, false, false);           /* A blank screen can stay blank */
    lcd.top = (lv_obj_t){2, false, children};
    refresh(&lcd, false, false);
    lcd.top.count = 0;
    refresh(&lcd, true, false);
    lcd.prev = &lcd.screen;
    refresh(&lcd, false, true);            /* Active screen transition */
    lcd.prev = NULL;
    lcd.deleted = true;
    assert(__wrap_lv_display_send_event(&lcd, LV_EVENT_REFR_START, NULL) == LV_RESULT_INVALID);
    assert(!lcd.disabled);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "qa_refresh"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-x", "c", "-",
                    "-o", str(exe)], input=model + hook + cases, text=True, check=True)
    subprocess.run([exe], check=True)
print("PASS  SF57 QuickApp refresh, timer wrap, fallback, overlays and display isolation")
