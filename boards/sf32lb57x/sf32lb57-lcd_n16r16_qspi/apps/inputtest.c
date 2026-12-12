/* SPDX-License-Identifier: Apache-2.0 */
/* Non-invasive input diagnostics. No events are injected into LVGL. */

#include <nuttx/config.h>
#include <arch/board/sf57_input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sf57_lvinput.h"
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
#if defined(SF57_LVINPUT) && defined(CONFIG_SF57_EPIC_DIAG)
  if (argc == 2 && !strcmp(argv[1], "replay")) return replay();
#endif
  if (argc > 2 || (argc == 2 && strcmp(argv[1], "status")))
    {
#if defined(SF57_LVINPUT) && defined(CONFIG_SF57_EPIC_DIAG)
      puts("usage: inputtest [status|selftest|replay]");
#else
      puts("usage: inputtest [status|selftest]");
#endif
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
