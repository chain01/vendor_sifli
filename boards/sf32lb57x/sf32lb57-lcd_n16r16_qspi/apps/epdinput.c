/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <arch/board/sf57_epd_input.h>
#include <arch/board/sf57_input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
  struct sf57_input_status_s s;

  if (argc == 2 && !strcmp(argv[1], "probe"))
    {
      uint8_t id = 0;
      uint8_t mode = 0;
      uint8_t frame[SF57_CTP_REPORT] = {0};
      int ret = sf57_epd_touch_probe(&id, &mode, frame);
      printf("epdinput: I2C2 addr=0x%02x id=0x%02x mode=%u ret=%d\n",
             SF57_CTP_ADDR, id, mode, ret);
      if (ret == 0)
        {
          printf("FT5446U 02-06: %02x %02x %02x %02x %02x\n",
                 frame[0], frame[1], frame[2], frame[3], frame[4]);
        }

      return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    }

  if (argc > 2 || (argc == 2 && strcmp(argv[1], "status")))
    {
      puts("usage: epdinput [status|probe]");
      return EXIT_FAILURE;
    }

  sf57_input_status(&s);
  printf("touch: online=%u id=0x%02x irq=%u edges=%lu frames=%lu "
         "errors=%lu invalid=%lu last=%d recovered=%lu resets=%lu dropped=%lu\n",
         s.online, s.chip, s.irq_enabled, s.interrupts, s.frames, s.bus_errors,
         s.invalid, s.last_error, s.recovered, s.resets, s.dropped);
  printf("point: down=%lu move=%lu up=%lu pressed=%u x=%u y=%u start=%u,%u\n",
         s.downs, s.moves, s.ups, s.pressed, s.x, s.y, s.start_x, s.start_y);
  printf("adc: PA34 ch=6 samples=%lu errors=%lu raw=%u mv=%u key=%u zero=%u\n",
         s.samples, s.adc_errors, s.raw, s.mv, s.key, s.offset);
  for (unsigned i = 0; i < 3; i++)
    {
      printf("KEY%u: down=%lu up=%lu mv=%u\n", i + 1, s.presses[i],
             s.releases[i], s.press_mv[i]);
    }

  return EXIT_SUCCESS;
}
