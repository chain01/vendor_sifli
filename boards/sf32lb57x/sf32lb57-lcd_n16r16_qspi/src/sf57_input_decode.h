/* SPDX-License-Identifier: Apache-2.0 */
/* Hardware-independent decoding shared by the worker and regression tests. */
#ifndef __SF57_INPUT_DECODE_H
#define __SF57_INPUT_DECODE_H

#include <stdbool.h>
#include <stdint.h>

#define SF57_FRAME_BYTES  14
#define SF57_DEBOUNCE     3

#ifdef CONFIG_SF57_EPD_INPUT
#  define SF57_TOUCH_WIDTH   684
#  define SF57_TOUCH_HEIGHT 1216
#else
#  define SF57_TOUCH_WIDTH   390
#  define SF57_TOUCH_HEIGHT  450
#endif

enum sf57_action_e
{
  SF57_INVALID = -1, SF57_NONE, SF57_DOWN, SF57_MOVE, SF57_UP
};

struct sf57_pointer_s
{
  uint16_t x;
  uint16_t y;
  uint8_t id;
  bool pressed;
};

struct sf57_keys_s
{
  uint8_t key;
  uint8_t pending;
  uint8_t count;
  uint8_t idle_count;
  uint16_t offset;
  uint16_t idle_min;
  uint16_t idle_max;
  uint32_t idle_sum;
};

/* Single pointer. Keep tracking its contact ID even if slots swap.
 * Release at the last good coordinate when the primary finger disappears.
 */

static inline int sf57_decode_touch(struct sf57_pointer_s *p,
                                    const uint8_t *frame)
{
  unsigned count = frame[1] & 15;
#ifdef CONFIG_SF57_EPD_INPUT
  /* FT5446U marks unused reports with reserved bits, ID 15 or an
   * inactive event. The DevKit-EPD BSP treats these as a release.
   * Only the first contact is contained in the five-byte report.
   */
  count = count && !(frame[1] & 0xf0) && (frame[4] >> 4) != 15 &&
          !(frame[2] & 0x40);
#else
  if (count > 2) return SF57_INVALID;
#endif

  for (unsigned i = 0; i < count; i++)
    {
      const uint8_t *v = frame + 2 + i * 6;
      unsigned event = v[0] >> 6;
      unsigned id = v[2] >> 4;
      unsigned x = ((v[0] & 15) << 8) | v[1];
      unsigned y = ((v[2] & 15) << 8) | v[3];

      if (event == 3 || id == 15) return SF57_INVALID;
      if (p->pressed && id != p->id) continue;
      if (event == 1) continue;
      if (x >= SF57_TOUCH_WIDTH || y >= SF57_TOUCH_HEIGHT) return SF57_INVALID;
      if (p->pressed && p->x == x && p->y == y) return SF57_NONE;

      bool down = !p->pressed;
      p->id = id;
      p->x = x;
      p->y = y;
      p->pressed = true;
      return down ? SF57_DOWN : SF57_MOVE;
    }

  if (!p->pressed) return SF57_NONE;
  p->pressed = false;
  return SF57_UP;
}

/* The active-high ladder rests at ground. Accept a measured zero only
 * after eight stable idle samples. Booting with a held key must not
 * calibrate that voltage away. Keep the SDK slope in microvolts/count.
 */

static inline unsigned sf57_key_mv(struct sf57_keys_s *s, unsigned raw)
{
  if (!s->offset)
    {
      if (raw >= 512 && raw <= 1024)
        {
          if (!s->idle_count)
            {
              s->idle_min = s->idle_max = raw;
              s->idle_sum = 0;
            }

          if (raw < s->idle_min) s->idle_min = raw;
          if (raw > s->idle_max) s->idle_max = raw;
          s->idle_sum += raw;
          if (++s->idle_count == 8)
            {
              if (s->idle_max - s->idle_min <= 24)
                s->offset = (s->idle_sum + 4) / 8;
              s->idle_count = 0;
            }
        }
      else
        {
          s->idle_count = 0;
        }
    }

  unsigned zero = s->offset ? s->offset : 822;
  return raw > zero ? ((raw - zero) * 1068 + 500) / 1000 : 0;
}

static inline unsigned sf57_decode_key(unsigned mv, unsigned held)
{
  static const unsigned center[] = {2973, 2578, 2185};

  for (unsigned i = 0; i < 3; i++)
    {
      unsigned tolerance = held == i + 1 ? 200 : 190;
      if (mv >= center[i] - tolerance && mv <= center[i] + tolerance)
        return i + 1;
    }

  return 0;
}

static inline unsigned sf57_debounce(struct sf57_keys_s *s, unsigned key)
{
  if (key != s->pending)
    {
      s->pending = key;
      s->count = 0;
    }

  if (s->count < SF57_DEBOUNCE && ++s->count == SF57_DEBOUNCE)
    s->key = key;

  return s->key;
}
#endif
