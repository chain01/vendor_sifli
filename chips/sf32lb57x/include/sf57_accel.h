/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_SF57_ACCEL_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_SF57_ACCEL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Synchronous hardware operations for thread context. Return 0 or -errno.
 * No DMA alignment requirements on caller buffers. Hash bytes are in
 * standard digest order. CRC values are finalized integers.
 */

enum sf57_hash_e
{
  SF57_SHA1, SF57_SHA224, SF57_SHA256, SF57_SM3
};

enum sf57_crc_e
{
  SF57_CRC32, SF57_CRC32C, SF57_CRC16_MODBUS, SF57_CRC16_CCITT_FALSE,
  SF57_CRC8
};

int sf57_hash(enum sf57_hash_e algo, const void *src, size_t len,
              void *digest, size_t capacity);
int sf57_crc(enum sf57_crc_e algo, const void *src, size_t len,
             uint32_t *value);

/* Trusted assets only. Hardware has no output limit register.
 * JPEGD accepts baseline 4:2:0, returns planar I420 with padded strides.
 * EZIP accepts native SF57 streams without the outer LVGL descriptor.
 * Query geometry before decoding by passing NULL for dst and zero capacity.
 */

enum sf57_image_e
{
  SF57_JPEG, SF57_EZIP
};

enum sf57_format_e
{
  SF57_I420, SF57_BGRA8888, SF57_RGB565, SF57_ARGB8565
};

struct sf57_image_s
{
  enum sf57_format_e format;
  uint16_t width;
  uint16_t height;
  uint16_t stride; /* Bytes per row, Y stride for I420 */
  uint16_t rows;
  size_t bytes;
};

int sf57_decode(enum sf57_image_e type, const void *src, size_t len,
                void *dst, size_t capacity, struct sf57_image_s *info);

/* Trusted raw LZ4 block, no size word, maximum match offset 2048,
 * at least five trailing literals. AHB output is not hardware bounded.
 */

int sf57_lz4(const void *src, size_t len, void *dst, size_t capacity,
             size_t *written);

#ifdef __cplusplus
}
#endif
#endif
