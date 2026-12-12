/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x JPEGD / EZIP AHB output. These engines share resources and
 * the EZIP1 gate. Keep their complete transactions under the same mutex.
 */

#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>
#include <arch/chip/sf57_accel.h>
#include <string.h>
#include <errno.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#define MAX_BYTES       (8u * 1024 * 1024)
#define MAX_DIM         4096u
#define ALIGN16(n)      (((n) + 15u) & ~15u)
#define ALIGN32(n)      (((n) + 31u) & ~31u)
#define JPEGD           0x50001000u
#define EZIP            0x50006000u
#define JPEGD_GATE      (1u << 24)
#define EZIP_GATE       (1u << 5)
#define RSTR2           (SF57_RCC + 4)
#define ECR1            (SF57_RCC + 0x18u)
#define ECR2            (SF57_RCC + 0x1c)
#define J_WORK          (JPEGD + 0x04)
#define J_SRC           (JPEGD + 0x08)
#define J_Y             (JPEGD + 0x0c)
#define J_U             (JPEGD + 0x10)
#define J_V             (JPEGD + 0x14)
#define J_PARA          (JPEGD + 0x18)
#define J_SIZE          (JPEGD + 0x1c)
#define J_START         (JPEGD + 0x24)
#define J_END           (JPEGD + 0x28)
#define J_IRQ_EN        (JPEGD + 0x2c)
#define J_STATUS        (JPEGD + 0x30)
#define J_ACT_TIME      (JPEGD + 0x70)
#define Z_SRC           (EZIP + 0x04)
#define Z_DST           (EZIP + 0x08)
#define Z_PARA          (EZIP + 0x0c)
#define Z_START         (EZIP + 0x14)
#define Z_END           (EZIP + 0x18)
#define Z_IRQ_EN        (EZIP + 0x20)
#define Z_IRQ           (EZIP + 0x24)
#define Z_STATUS        (EZIP + 0x28)
#define Z_STREAM        (EZIP + 0x2c)
#define Z_SIZE          (EZIP + 0x30)
#define Z_GREY          (EZIP + 0x60)
#define Z_LAST          (1u << 6)
#define Z_LZ4           (2u << 1)
#define Z_ERRORS        0xdcu
#define J_ERRORS        0x3feu
#define OUT_AHB         1u
#define DONE            1u

static mutex_t g_decode_lock = NXMUTEX_INITIALIZER;

static unsigned be16(const uint8_t *p)
{
  return (p[0] << 8) | p[1];
}

/* One interleaved baseline scan. Check the geometry actually consumed
 * by the hardware and refuse additional frames and size changes.
 */

static int jpeg_header(const uint8_t *s, size_t n, struct sf57_image_s *img)
{
  bool frame = false;
  bool entropy = false;
  size_t i = 2;

  if (n < 4 || be16(s) != 0xffd8) return -EINVAL;
  while (i < n)
    {
      if (s[i++] != 0xff)
        {
          if (!entropy) return -EINVAL;
          continue;
        }

      while (i < n && s[i] == 0xff) i++;
      if (i == n) return -EINVAL;
      uint8_t m = s[i++];
      if (entropy)
        {
          if (m == 0 || (m >= 0xd0 && m <= 0xd7)) continue;
          if (m == 0xd9 && i == n) return 0;
          return -ENOTSUP;
        }

      if (n - i < 2) return -EINVAL;
      unsigned len = be16(s + i);
      if (len < 2 || len > n - i) return -EINVAL;
      if (m == 0xc0)
        {
          if (frame || len != 17 || s[i + 2] != 8 || s[i + 7] != 3 ||
              s[i + 9] != 0x22 || s[i + 12] != 0x11 || s[i + 15] != 0x11)
            {
              return -ENOTSUP;
            }

          img->height = be16(s + i + 3);
          img->width = be16(s + i + 5);
          frame = true;
        }
      else if (m == 0xda)
        {
          if (!frame || len != 12 || s[i + 2] != 3) return -ENOTSUP;
          entropy = true;
        }
      else if (m != 0xc4 && m != 0xdb && m != 0xdd &&
               (m < 0xe0 || m > 0xef) && m != 0xfe)
        {
          return -ENOTSUP;
        }

      i += len;
    }

  return -EINVAL;
}

static int lz4_length(const uint8_t *s, size_t n, size_t *pos,
                      size_t *length)
{
  if (*length == 15)
    {
      unsigned v;
      do
        {
          if (*pos >= n) return -EINVAL;
          v = s[(*pos)++];
          *length += v;
        }
      while (v == 255);
    }

  return 0;
}

/* Walk all lengths before programming the unbounded AHB writer. */

static int lz4_size(const uint8_t *s, size_t n, size_t *size)
{
  size_t pos = 0;
  size_t out = 0;
  size_t last_match = 0;

  while (pos < n)
    {
      unsigned token = s[pos++];
      size_t literal = token >> 4;
      size_t match = token & 15;
      if (lz4_length(s, n, &pos, &literal) < 0 || literal > n - pos)
        return -EINVAL;
      pos += literal;
      out += literal;
      if (out > MAX_BYTES) return -E2BIG;
      if (pos == n)
        {
          /* LZ4 requires at least five trailing literals. The last
           * match must start at least twelve bytes before the end.
           */

          if (literal < 5 || (last_match && out - last_match < 12))
            {
              return -ENOTSUP;
            }
          *size = out;
          return 0;
        }

      if (n - pos < 2) return -EINVAL;
      unsigned offset = s[pos] | (s[pos + 1] << 8);
      if (offset == 0 || offset > out) return -EINVAL;
      if (offset > 2048) return -ENOTSUP;
      pos += 2;
      if (lz4_length(s, n, &pos, &match) < 0) return -EINVAL;
      last_match = out;
      out += match + 4;
      if (out > MAX_BYTES) return -E2BIG;
    }

  return -EINVAL;
}

static int decode_run(unsigned mode, uint8_t *input, size_t n, uint8_t *out,
                      const struct sf57_image_s *img)
{
  const bool jpeg = mode == SF57_JPEG;
  uintptr_t addr = (uintptr_t)out;
  uintptr_t irq = jpeg ? J_STATUS : Z_STATUS;
  uint32_t errors = jpeg ? J_ERRORS : Z_ERRORS;
  uint32_t gate1 = EZIP_GATE & ~getreg32(SF57_RCC_ENR1);
  uint32_t gate2 = jpeg ? JPEGD_GATE & ~getreg32(SF57_RCC_ENR2) : 0;
  uint32_t status;
  clock_t start;
  int ret = 0;

  putreg32(gate1, SF57_RCC_ESR1);
  if (gate2) putreg32(gate2, SF57_RCC_ESR2);

  /* Do not overwrite the source or output registers of a running
   * transfer, including a multiblock stream started outside this API.
   */

  if ((getreg32(EZIP) & 1u) || (getreg32(Z_STREAM) & 1u) ||
      (jpeg && (getreg32(JPEGD) & 1u)))
    {
      ret = -EBUSY;
      goto release;
    }

  if (jpeg)
    {
      size_t pixels = img->stride * img->rows;
      putreg32(0, J_IRQ_EN);
      putreg32(OUT_AHB, J_PARA);
      putreg32(addr, J_Y);
      putreg32(addr + pixels, J_U);
      putreg32(addr + pixels + pixels / 4, J_V);
      putreg32(addr + img->bytes, J_WORK);
      putreg32((uintptr_t)input, J_SRC);
      putreg32(n, J_SIZE);
      putreg32(0, J_START);
      putreg32(((img->width - 1u) << 16) | (img->height - 1u), J_END);
      putreg32(24000000u, J_ACT_TIME);
      putreg32(UINT32_MAX, J_STATUS);
    }
  else
    {
      putreg32(0, Z_IRQ_EN);
      putreg32((uintptr_t)input, Z_SRC);
      putreg32(addr, Z_DST);
      if (mode == SF57_EZIP)
        {
          putreg32(OUT_AHB, Z_PARA);
          putreg32(0, Z_START);
          putreg32(((img->width - 1u) << 16) | (img->height - 1u), Z_END);
        }
      else
        {
          putreg32(OUT_AHB | Z_LZ4 | Z_LAST, Z_PARA);
          putreg32(n, Z_SIZE);
          putreg32(1, Z_STREAM);
          putreg32(0x10001u, Z_START);
          putreg32(0, Z_END);
        }

      putreg32(0xffffff, Z_GREY);
      putreg32(UINT32_MAX, Z_STATUS);
      putreg32(UINT32_MAX, Z_IRQ);
    }

  start = clock_systime_ticks();
  putreg32(1, jpeg ? JPEGD : EZIP);
  for (;;)
    {
      status = getreg32(irq);
      if (status & errors)
        {
          ret = -EBADMSG;
          break;
        }

      if (status & DONE) break;
      if (clock_systime_ticks() - start > MSEC2TICK(500))
        {
          ret = -ETIMEDOUT;
          break;
        }
    }

  /* Abort a stuck bus master before its private buffers can be released. */

  if (ret < 0)
    {
      if (jpeg) modifyreg32(RSTR2, 0, JPEGD_GATE);
      modifyreg32(SF57_RCC, 0, EZIP_GATE);
      modifyreg32(SF57_RCC, EZIP_GATE, 0);
      if (jpeg) modifyreg32(RSTR2, JPEGD_GATE, 0);
    }

  if (jpeg)
    {
      putreg32(UINT32_MAX, J_STATUS);
    }

  putreg32(UINT32_MAX, Z_STATUS);
  putreg32(UINT32_MAX, Z_IRQ);
release:
  if (gate2) putreg32(gate2, ECR2);
  if (gate1) putreg32(gate1, ECR1);
  return ret;
}

/* The source is a private stable copy with 32 bytes of fetch padding.
 * Cache maintenance and any burst padding stay inside our allocation.
 */

static int decode(unsigned mode, uint8_t *input, size_t n, void *dst,
                  size_t bytes, const struct sf57_image_s *img)
{
  size_t work = mode == SF57_JPEG ? (size_t)img->stride * 48u : 0;
  size_t space = mode == SF57_EZIP ? (size_t)img->width * img->height * 4 : bytes;
  size_t alloc = ALIGN32(space + work) + 64u;
  uint8_t *out;
  int ret;

  out = kmm_memalign(32, alloc);
  if (!out) return -ENOMEM;
  memset(out, 0, alloc - 64u);
  memset(out + alloc - 64u, 0xcd, 64u);
  up_clean_dcache((uintptr_t)input, (uintptr_t)input + ALIGN32(n) + 32);
  up_clean_dcache((uintptr_t)out, (uintptr_t)out + alloc);
  ret = nxmutex_lock(&g_decode_lock);
  if (ret == OK)
    {
      ret = decode_run(mode, input, n, out, img);
      nxmutex_unlock(&g_decode_lock);
      up_invalidate_dcache((uintptr_t)out, (uintptr_t)out + alloc);
      for (unsigned i = 0; i < 64; i++)
        {
          if (out[alloc - 64 + i] != 0xcd) ret = -EOVERFLOW;
        }

      if (ret == OK) memcpy(dst, out, bytes);
    }

  kmm_free(out);
  return ret;
}

static uint8_t *stage(const void *src, size_t len, unsigned prefix)
{
  size_t bytes = ALIGN32(len + prefix) + 32;
  uint8_t *p = kmm_memalign(32, bytes);
  if (p)
    {
      memset(p + len + prefix, 0, bytes - len - prefix);
      memcpy(p + prefix, src, len);
    }

  return p;
}

int sf57_decode(enum sf57_image_e type, const void *src, size_t len,
                void *dst, size_t capacity, struct sf57_image_s *info)
{
  struct sf57_image_s img = {0};
  uint8_t *s;
  int ret = 0;

  if (!src || !len || len > MAX_BYTES || !info || (!dst && capacity))
    return -EINVAL;
  s = stage(src, len, 0);
  if (!s) return -ENOMEM;
  if (type == SF57_JPEG)
    {
      ret = jpeg_header(s, len, &img);
      if (ret < 0) goto done;
    }
  else if (type == SF57_EZIP)
    {
      if (len <= 24 || (((size_t)be16(s) << 16) | be16(s + 2)) != len ||
          s[6] != 8 || s[7] != 0)
        {
          ret = -ENOTSUP;
          goto done;
        }

      /* Native SF57 streams (ezip -chip sf57x -rgb565). A palette
       * expands to BGRA. Direct-color streams retain packed pixels.
       */

      if (s[4] == 0x43 && s[5] == 4 && be16(s + 12) > 0 &&
          be16(s + 12) <= 16 && len > 24u + 4u * be16(s + 12))
        img.format = SF57_BGRA8888;
      else if (s[4] == 0x48 && s[5] == 16 && be16(s + 12) == 0)
        img.format = SF57_RGB565;
      else if (s[4] == 0x4c && s[5] == 24 && be16(s + 12) == 0)
        img.format = SF57_ARGB8565;
      else
        {
          ret = -ENOTSUP;
          goto done;
        }

      img.width = be16(s + 8);
      img.height = be16(s + 10);
    }
  else
    {
      ret = -EINVAL;
      goto done;
    }

  if (!img.width || !img.height || img.width > MAX_DIM || img.height > MAX_DIM)
    {
      ret = -ERANGE;
      goto done;
    }

  if (type == SF57_JPEG)
    {
      img.format = SF57_I420;
      img.stride = ALIGN16(img.width);
      img.rows = ALIGN16(img.height);
      img.bytes = (size_t)img.stride * img.rows * 3 / 2;
    }
  else
    {
      unsigned bpp = img.format == SF57_RGB565 ? 2 :
                     img.format == SF57_ARGB8565 ? 3 : 4;
      img.stride = img.width * bpp;
      img.rows = img.height;
      img.bytes = (size_t)img.stride * img.rows;
    }

  *info = img;
  if (img.bytes > MAX_BYTES) ret = -E2BIG;
  else if (dst && capacity < img.bytes) ret = -ENOSPC;
  else if (dst) ret = decode(type, s, len, dst, img.bytes, &img);
done:
  kmm_free(s);
  return ret;
}

int sf57_lz4(const void *src, size_t len, void *dst, size_t capacity,
             size_t *written)
{
  uint8_t *s;
  size_t size;
  int ret;

  if (!src || len < 5 || len > MAX_BYTES || !dst || !written) return -EINVAL;
  *written = 0;
  s = stage(src, len, 4);
  if (!s) return -ENOMEM;
  ret = lz4_size(s + 4, len, &size);
  if (ret == OK)
    {
      /* SF57x consumes a compressed length word before the raw block. */

      memcpy(s, &len, 4);
      ret = size > capacity ? -ENOSPC :
            decode(2, s, len + 4, dst, size, NULL);
      if (!ret) *written = size;
    }

  kmm_free(s);
  return ret;
}
