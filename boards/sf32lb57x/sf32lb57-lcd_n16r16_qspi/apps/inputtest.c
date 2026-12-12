/* SPDX-License-Identifier: Apache-2.0 */
/* Synthetic events enter through NuttX. LVGL is observed via counters. */

#include <nuttx/config.h>
#include <arch/board/sf57_input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sf57_lvinput.h"
#if defined(CONFIG_QUICKAPP) && defined(CONFIG_SF57_BOARD_INPUT) && \
    defined(SF57_LVINPUT)
#  define SF57_LCD_TAP 1
#  include <fcntl.h>
#  include <sys/ioctl.h>
#  include <unistd.h>
#  include "../../drivers/display/co5300.h"
#endif
#include "../src/sf57_input_decode.h"

#define EXPECT(expr) do { if (!(expr)) { printf("inputtest: FAIL line %d\n", \
                          __LINE__); return EXIT_FAILURE; } } while (0)

static int selftest(void)
{
  struct sf57_pointer_s p = {0};
  struct sf57_keys_s keys = {0};
  uint8_t f[SF57_FRAME_BYTES] = {0, 1, 0, 40, 0x10, 55};
  EXPECT(sf57_decode_touch(&p, f) == SF57_DOWN && p.x == 40 && p.y == 55);
  EXPECT(sf57_decode_touch(&p, f) == SF57_NONE);
  f[2] = 0x81;
  f[3] = 133;
  f[4] = 0x11;
  f[5] = 193;
  EXPECT(sf57_decode_touch(&p, f) == SF57_MOVE && p.x == 389 && p.y == 449);
  f[3]++;
  EXPECT(sf57_decode_touch(&p, f) == SF57_INVALID && p.x == 389);
  f[1] = 0;
  EXPECT(sf57_decode_touch(&p, f) == SF57_UP && !p.pressed);
  EXPECT(sf57_decode_touch(&p, f) == SF57_NONE);
  EXPECT(sf57_decode_key(sf57_key_mv(&keys, 822), 0) == 0);
  EXPECT(sf57_decode_key(sf57_key_mv(&keys, 3606), 0) == 1);
  EXPECT(sf57_decode_key(sf57_key_mv(&keys, 3236), 0) == 2);
  EXPECT(sf57_decode_key(sf57_key_mv(&keys, 2868), 0) == 3);
  for (unsigned i = 0; i < 8; i++) sf57_key_mv(&keys, 684);
  EXPECT(keys.offset == 684 && sf57_key_mv(&keys, 684) == 0);
  EXPECT(sf57_decode_key(sf57_key_mv(&keys, 3468), 0) == 1);
  for (unsigned i = 1; i <= 3; i++)
    {
      EXPECT(sf57_debounce(&keys, i) == 0);
      EXPECT(sf57_debounce(&keys, 0) == 0);
      EXPECT(sf57_debounce(&keys, i) == 0);
      EXPECT(sf57_debounce(&keys, i) == 0);
      EXPECT(sf57_debounce(&keys, i) == i);
      EXPECT(sf57_debounce(&keys, 0) == i);
      EXPECT(sf57_debounce(&keys, 0) == i);
      EXPECT(sf57_debounce(&keys, 0) == 0);
    }

  puts("inputtest: PASS decoder and debounce");
  return EXIT_SUCCESS;
}

#ifdef SF57_LCD_TAP
/* Only accept decimal pixels. Check each digit so even long inputs are
 * rejected before an overflow or conversion to uint16_t could wrap them.
 */

static int tap_coordinate(const char *arg, int extent)
{
  int value = 0;
  if (!*arg) return -1;
  while (*arg)
    {
      if (*arg < '0' || *arg > '9') return -1;
      value = value * 10 + (*arg++ - '0');
      if (value >= extent) return -1;
    }

  return value;
}

static int tap(int x, int y)
{
  struct sf57_lvinput_s a;
  struct sf57_lvinput_s b;
  struct sf57_input_status_s before;
  struct sf57_input_status_s after;

  sf57_input_status(&before);
  EXPECT(before.online && !before.pressed && !before.key);
  sf57_lvinput_status(&a);
  /* The boot picker reads /dev/input0 before LVGL owns the panel. The
   * caller must check the launch URI separately for this raw injection. */
  if (!a.pointer && x >= 0 && access("/etc/data/picker.txt", F_OK) == 0)
    {
      EXPECT(sf57_input_tap_at(x, y) == 0);
      puts("inputtest: injected picker tap");
      return EXIT_SUCCESS;
    }
  EXPECT(a.pointer);
  EXPECT((x < 0 ? sf57_input_tap() : sf57_input_tap_at(x, y)) == 0);
  sf57_lvinput_status(&b);
  sf57_input_status(&after);
  printf("tap: pressed=%lu released=%lu keys=%lu\n",
         b.pressed - a.pressed, b.released - a.released, b.keys - a.keys);
  EXPECT(after.online && !after.pressed && !after.key);
  EXPECT(after.downs == before.downs && after.ups == before.ups);
  EXPECT(!memcmp(before.presses, after.presses, sizeof(before.presses)));
  EXPECT(b.pointer && b.keys == a.keys);
  EXPECT(b.pressed == a.pressed + 1 && b.released == a.released + 1);
  puts("inputtest: PASS tap");
  return EXIT_SUCCESS;
}

/* Only run against the bundled counter. Sample a settled page after
 * each tap. Its only periodic activity is the panel health check, which
 * does not submit pixels. The settling delay is outside the measurement.
 */

static int measure_taps(int fd)
{
  struct co5300_status_s prev;
  struct co5300_status_s next;
  struct sf57_lvinput_s lv;
  struct sf57_input_status_s hw;
  EXPECT(ioctl(fd, CO5300IOC_STATUS, (unsigned long)&prev) == 0);
  EXPECT(prev.updates > 0 && prev.failed == 0);
  printf("display: last_ms=%lu updates=%lu pixels=%lu sram=%lu\n",
         prev.last_ms, prev.updates, prev.pixels, prev.sram_updates);
  for (unsigned i = 0; i < 24; i++)
    {
      /* Sweep the phase relative to the display and input timers. */
      usleep((i * 7 % 17) * 1000);
      EXPECT(tap(-1, -1) == EXIT_SUCCESS);
      sf57_input_status(&hw);
      sf57_lvinput_status(&lv);
      EXPECT(ioctl(fd, CO5300IOC_STATUS, (unsigned long)&next) == 0);
      uint32_t elapsed = next.last_ms - hw.tap_up_ms;
      uint32_t input = lv.release_ms - hw.tap_up_ms;
      EXPECT(next.updates != prev.updates && input <= elapsed && elapsed < 350);
      EXPECT(next.failed == 0 && next.recoveries == prev.recoveries);
      printf("sample=%u input_ms=%lu total_ms=%lu updates=%lu pixels=%lu sram=%lu\n",
             i + 1, input, elapsed, next.updates - prev.updates,
             next.pixels - prev.pixels, next.sram_updates - prev.sram_updates);
      prev = next;
    }

  puts("inputtest: PASS perf");
  return EXIT_SUCCESS;
}

static int perf(void)
{
  int fd = open("/dev/lcd0", O_RDWR);
  EXPECT(fd >= 0);
  int ret = measure_taps(fd);
  close(fd);
  return ret;
}
#endif

#if defined(SF57_LVINPUT) && defined(CONFIG_SF57_EPIC_DIAG)
static int replay(void)
{
  struct sf57_lvinput_s a;
  struct sf57_lvinput_s b;
  struct sf57_input_status_s before;
  struct sf57_input_status_s after;

  sf57_lvinput_status(&a);
  EXPECT(a.pointer && a.keypad && a.objects);
  sf57_input_status(&before);
  EXPECT(sf57_input_replay() == 0);
  sf57_input_status(&after);
  sf57_lvinput_status(&b);
  printf("replay: pressed=%lu released=%lu keys=%lu focus=%lu\n",
         b.pressed - a.pressed, b.released - a.released, b.keys - a.keys,
         b.focused - a.focused);
  EXPECT(after.downs == before.downs);
  EXPECT(!memcmp(before.presses, after.presses, sizeof(before.presses)));
  EXPECT(b.pressed == a.pressed + 1 && b.released == a.released + 1);
  EXPECT(b.keys == a.keys + 6 && b.focused > a.focused);
  puts("inputtest: PASS synthetic NuttX -> LVGL");
  return EXIT_SUCCESS;
}
#endif

int main(int argc, char **argv)
{
  struct sf57_input_status_s s;
  if (argc == 2 && !strcmp(argv[1], "selftest")) return selftest();
#ifdef SF57_LCD_TAP
  if (argc == 2 && !strcmp(argv[1], "tap")) return tap(-1, -1);
  if (argc == 4 && !strcmp(argv[1], "tap"))
    {
      int x = tap_coordinate(argv[2], SF57_TOUCH_WIDTH);
      int y = tap_coordinate(argv[3], SF57_TOUCH_HEIGHT);
      if (x < 0 || y < 0)
        {
          printf("inputtest: FAIL tap expects x=0..%d y=0..%d\n",
                 SF57_TOUCH_WIDTH - 1, SF57_TOUCH_HEIGHT - 1);
          return EXIT_FAILURE;
        }

      return tap(x, y);
    }
  if (argc == 2 && !strcmp(argv[1], "perf")) return perf();
#endif
#if defined(SF57_LVINPUT) && defined(CONFIG_SF57_EPIC_DIAG)
  if (argc == 2 && !strcmp(argv[1], "replay")) return replay();
#endif
  if (argc > 2 || (argc == 2 && strcmp(argv[1], "status")))
    {
      puts("usage: inputtest [status|selftest"
#if defined(SF57_LVINPUT) && defined(CONFIG_SF57_EPIC_DIAG)
           "|replay"
#endif
#ifdef SF57_LCD_TAP
           "|tap [x y]|perf"
#endif
           "]");
      return EXIT_FAILURE;
    }

  sf57_input_status(&s);
  printf("touch: online=%u id=0x%04x irq=%u edges=%lu frames=%lu "
         "errors=%lu invalid=%lu last=%d recovered=%lu resets=%lu dropped=%lu\n", s.online, s.chip, s.irq_enabled,
         s.interrupts, s.frames, s.bus_errors, s.invalid, s.last_error,
         s.recovered, s.resets, s.dropped);
  printf("point: down=%lu move=%lu up=%lu pressed=%u x=%u y=%u start=%u,%u\n",
         s.downs, s.moves, s.ups, s.pressed, s.x, s.y, s.start_x, s.start_y);
  printf("adc: PA34 ch=6 samples=%lu errors=%lu raw=%u mv=%u key=%u zero=%u\n",
         s.samples, s.adc_errors, s.raw, s.mv, s.key, s.offset);
  for (unsigned i = 0; i < 3; i++)
    printf("KEY%u: down=%lu up=%lu mv=%u\n", i + 1, s.presses[i],
           s.releases[i], s.press_mv[i]);
#ifdef SF57_LVINPUT
  struct sf57_lvinput_s lv;
  sf57_lvinput_status(&lv);
  printf("lvgl: pointer=%lu keypad=%lu objects=%lu focus=%lu "
         "pressed=%lu released=%lu keys=%lu\n", lv.pointer, lv.keypad,
         lv.objects, lv.focused, lv.pressed, lv.released, lv.keys);
#endif
  return EXIT_SUCCESS;
}
