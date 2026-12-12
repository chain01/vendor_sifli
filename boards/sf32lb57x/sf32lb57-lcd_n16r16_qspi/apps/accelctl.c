/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <arch/chip/sf57_accel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "accel_vectors.h"

static int test_hash(void)
{
  const uint8_t *expect[] = {g_sha1, g_sha224, g_sha256, g_sm3,
                             g_empty};
  const unsigned sizes[] = {20, 28, 32, 32, 32};
  const int count = 5 + sizeof(g_lengths) / sizeof(g_lengths[0]);
  uint8_t out[32];
  uint8_t *buf = malloc(4116);
  int failures = 0;

  if (!buf) return -ENOMEM;
  for (int i = 0; i < 4115; i++) buf[i + 1] = i * 17 + 13;
  for (int i = 0; i < count; i++)
    {
      const void *p = i >= 5 ? (const void *)(buf + 1) : "abc";
      size_t len = i >= 5 ? g_lengths[i - 5] : i == 4 ? 0 : 3;
      const uint8_t *ref = i >= 5 ? g_boundary[i - 5] : expect[i];
      int ret = sf57_hash(i < 4 ? i : SF57_SHA256, p, len, out, sizeof(out));
      if (ret || memcmp(out, ref, i >= 5 ? 32 : sizes[i]))
        {
          printf("hash case=%d ret=%d data=", i, ret);
          if (!ret)
            {
              for (unsigned j = 0; j < (i >= 5 ? 32 : sizes[i]); j++) printf("%02x", out[j]);
            }
          printf("\n");
          failures++;
        }
    }

  free(buf);
  printf("hash vectors=%d/%d\n", count - failures, count);
  return failures ? -EIO : 0;
}

static int test_crc(void)
{
  static const uint32_t expected[] = {0xcbf43926, 0xe3069283,
                                      0x4b37, 0x29b1, 0xf4};
  int failures = 0;
  for (int i = 0; i < 5; i++)
    {
      uint32_t value = 0;
      int ret = sf57_crc(i, "123456789", 9, &value);
      if (ret || value != expected[i])
        {
          printf("crc case=%d ret=%d got=%08lx\n", i, ret, (unsigned long)value);
          failures++;
        }
    }

  static const uint32_t prefix[] =
  {
    0x00000000, 0x83dcefb7, 0x4f5344cd, 0x884863d2,
    0x9be3e0a3, 0xcbf53a1c, 0x0972d361, 0x5003699f, 0x9ae0daaf
  };
  for (unsigned i = 0; i < 9; i++)
    {
      uint32_t value = 0;
      int ret = sf57_crc(SF57_CRC32, "123456789", i, &value);
      if (ret || value != prefix[i])
        {
          printf("crc prefix=%u ret=%d got=%08lx\n", i, ret,
                 (unsigned long)value);
          failures++;
        }
    }

  printf("crc vectors=%d/14\n", 14 - failures);
  return failures ? -EIO : 0;
}

static int test_lz4(void)
{
  /* "01234567" repeated 16 times, then five literals. */

  const uint8_t src[] = {0x8f,'0','1','2','3','4','5','6','7',8,0,101,
                         0x50,'e','n','d','!','!'};
  uint8_t buf[133];
  size_t len;
  int ret = sf57_lz4(src, sizeof(src), buf, sizeof(buf), &len);
  if (ret < 0) return ret;
  if (len != sizeof(buf)) return -EIO;
  for (unsigned i = 0; i < 128; i++)
    {
      if (buf[i] != '0' + (i & 7))
        {
          printf("lz4 i=%u got=%02x\n", i, buf[i]);
          return -EIO;
        }
    }

  return memcmp(buf + 128, "end!!", 5) ? -EIO : OK;
}

static int test_image(bool jpeg)
{
  const uint8_t *s = jpeg ? g_jpeg : g_ezip;
  size_t n = jpeg ? sizeof(g_jpeg) : sizeof(g_ezip);
  enum sf57_image_e type = jpeg ? SF57_JPEG : SF57_EZIP;
  struct sf57_image_s info;
  uint8_t *buf;
  int ret = sf57_decode(type, s, n, NULL, 0, &info);

  if (ret < 0) return ret;
  if (info.width != 48 || info.height != 32) return -EIO;
  buf = malloc(info.bytes);
  if (!buf) return -ENOMEM;
  ret = sf57_decode(type, s, n, buf, info.bytes, &info);
  if (ret == 0)
    {
      static const int yuv[6][3] =
      {
        {76,85,255},{150,44,21},{29,255,107},
        {128,128,128},{0,128,128},{255,128,128}
      };
      static const uint32_t rgb[6] =
      {
        0xffff0000,0xff00ff00,0xff0000ff,0xff808080,0xff000000,0xffffffff
      };
      unsigned mismatch = 0;
      for (unsigned i = 0; i < 1536; i++)
        {
          unsigned x = i % 48;
          unsigned y = i / 48;
          unsigned block = x / 16 + (y / 16) * 3;
          if (jpeg)
            {
              unsigned uv = (y / 2) * 24 + x / 2;
              int v[] = {buf[i], buf[1536 + uv], buf[1920 + uv]};
              for (int k = 0; k < 3; k++)
                if (abs(v[k] - yuv[block][k]) > 3) mismatch++;
              if (!(x % 16) && !(y % 16)) printf("%d,%d,%d ", v[0], v[1], v[2]);
            }
          else
            {
              uint32_t value;
              memcpy(&value, buf + i * 4, 4);
              if (value != rgb[block]) mismatch++;
              if (!(x % 16) && !(y % 16)) printf("%08lx ", (unsigned long)value);
            }
        }

      printf("image 48x32 mismatch=%u\n", mismatch);
      if (mismatch) ret = -EBADMSG;
    }

  free(buf);
  return ret;
}

static int test_packed(void)
{
  const uint8_t *images[] = {g_grad3, g_grad4};
  const unsigned sizes[] = {sizeof(g_grad3), sizeof(g_grad4)};
  const uint32_t expected[] = {0xd4bf6b4a, 0x12ff615c};
  struct sf57_image_s info;
  uint8_t *out = malloc(48 * 32 * 4);
  int ret = OK;

  if (!out) return -ENOMEM;
  for (int i = 0; i < 2; i++)
    {
      uint32_t sum = 0;
      int rc = sf57_decode(SF57_EZIP, images[i], sizes[i], out,
                           48 * 32 * 4, &info);
      if (rc == 0) rc = sf57_crc(SF57_CRC32, out, info.bytes, &sum);
      printf("ezip bpp=%d crc=%08lx ret=%d\n", (i + 2) * 8,
             (unsigned long)sum, rc);
      if (rc || sum != expected[i]) ret = -EBADMSG;
    }

  free(out);
  return ret;
}

int main(int argc, char *argv[])
{
  int ret;
  if (argc != 2) return EXIT_FAILURE;
  if (!strcmp(argv[1], "hash")) ret = test_hash();
  else if (!strcmp(argv[1], "crc")) ret = test_crc();
  else if (!strcmp(argv[1], "jpeg")) ret = test_image(true);
  else if (!strcmp(argv[1], "ezip"))
    {
      ret = test_image(false);
      if (!ret) ret = test_packed();
    }
  else if (!strcmp(argv[1], "lz4")) ret = test_lz4();
  else
    {
      puts("accelctl hash | crc | jpeg | ezip | lz4");
      return EXIT_FAILURE;
    }

  printf("accelctl %s %s ret=%d\n", argv[1], ret ? "FAIL" : "PASS", ret);
  return ret ? EXIT_FAILURE : EXIT_SUCCESS;
}
