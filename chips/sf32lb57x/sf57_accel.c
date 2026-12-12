/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x CRC1 and HASH. Register layout follows the 57x CMSIS
 * AES_ACC and common CRC headers. No IRQ or DMA channel is borrowed.
 */

#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>
#include <arch/chip/sf57_accel.h>
#include <errno.h>
#include <string.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#define CRC1             0x50048000u
#define CRC_DR           (CRC1 + 0x00u)
#define CRC_SR           (CRC1 + 0x04u)
#define CRC_CR           (CRC1 + 0x08u)
#define CRC_INIT         (CRC1 + 0x10u)
#define CRC_POL          (CRC1 + 0x14u)
#define CRC_GATE         (1u << 13)
#define CRC_REFLECT      ((1u << 5) | (1u << 7))
#define WIDTH16          (1u << 3)
#define WIDTH8           (2u << 3)
#define AES              0x5000d000u
#define HASH_COMMAND     (AES + 0x00u)
#define HASH_STATUS      (AES + 0x04u)
#define HASH_IRQ         (AES + 0x08u)
#define HASH_CONFIG      (AES + 0x50u)
#define HASH_INPUT       (AES + 0x54u)
#define HASH_BYTES       (AES + 0x58u)
#define HASH_RESULT      (AES + 0x7cu)
#define HASH_START       (1u << 2)
#define HASH_RESET       (1u << 3)
#define HASH_BUSY        (1u << 2)
#define HASH_DONE        (1u << 3)
#define HASH_ERRORS      (3u << 4)
#define HASH_IV          (1u << 7)
#define HASH_PAD         (1u << 3)
#define HASH_BLOCK       4096u
#define ECR1             (SF57_RCC + 0x18u)

static mutex_t g_crc_lock = NXMUTEX_INITIALIZER;
#ifdef CONFIG_SF57_AES
extern mutex_t g_sf57_aes_lock;
#else
static mutex_t g_sf57_aes_lock = NXMUTEX_INITIALIZER;
#endif

static const struct
{
  uint32_t poly;
  uint32_t init;
  uint32_t final;
  uint8_t mode;
} g_crc[] =
{
  {0x04c11db7, UINT32_MAX, UINT32_MAX, CRC_REFLECT},
  {0x1edc6f41, UINT32_MAX, UINT32_MAX, CRC_REFLECT},
  {0x8005, 0xffff, 0, CRC_REFLECT | WIDTH16},
  {0x1021, 0xffff, 0, WIDTH16},
  {0x07, 0, 0, WIDTH8}
};

int sf57_crc(enum sf57_crc_e algo, const void *src, size_t len,
             uint32_t *value)
{
  const uint8_t *p = src;
  uint32_t mode;
  uint32_t gate;
  int ret;

  if ((unsigned)algo >= sizeof(g_crc) / sizeof(g_crc[0]) ||
      (!p && len) || !value)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_crc_lock);
  if (ret < 0)
    {
      return ret;
    }

  mode = g_crc[algo].mode;
  gate = CRC_GATE & ~getreg32(SF57_RCC_ENR1);
  putreg32(gate, SF57_RCC_ESR1);
  putreg32(g_crc[algo].init, CRC_INIT);
  putreg32(g_crc[algo].poly, CRC_POL);
  putreg32(mode | 6u, CRC_CR);
  putreg32(mode | 7u, CRC_CR);
  while (len)
    {
      uint32_t data = 0;
      size_t n = len < 4 ? len : 4;
      if (n < 4)
        {
          putreg32(mode | ((n - 1) << 1), CRC_CR);
        }

      memcpy(&data, p, n);
      putreg32(data, CRC_DR);
      for (int i = 0; !(getreg32(CRC_SR) & 1u); i++)
        {
          if (i >= 1024)
            {
              ret = -ETIMEDOUT;
              goto out;
            }
        }

      len -= n;
      p += n;
    }

  *value = getreg32(CRC_DR) ^ g_crc[algo].final;
out:
  if (gate) putreg32(gate, ECR1);
  nxmutex_unlock(&g_crc_lock);
  return ret;
}

static void hash_reset(void)
{
  putreg32(HASH_RESET, HASH_COMMAND);
  putreg32(0, HASH_COMMAND);
  putreg32(HASH_DONE | HASH_ERRORS, HASH_IRQ);
}

static int hash_run(const void *buf, size_t n, bool final)
{
  clock_t start = clock_systime_ticks();
  uintptr_t addr = (uintptr_t)buf;
  uint32_t status;

  up_clean_dcache(addr, addr + n);
  putreg32(addr, HASH_INPUT);
  putreg32(n, HASH_BYTES);
  if (final)
    {
      modifyreg32(HASH_CONFIG, 0, HASH_PAD);
    }

  putreg32(HASH_START, HASH_COMMAND);
  do
    {
      status = getreg32(HASH_IRQ);
      status |= status >> 16;
      if (status & HASH_ERRORS)
        {
          return -EIO;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(100))
        {
          return -ETIMEDOUT;
        }
    }
  while (!(status & HASH_DONE) || (getreg32(HASH_STATUS) & HASH_BUSY));

  putreg32(HASH_DONE, HASH_IRQ);
  return OK;
}

int sf57_hash(enum sf57_hash_e algo, const void *src, size_t len,
              void *digest, size_t capacity)
{
  static const uint8_t sizes[] = {20, 28, 32, 32};
  const uint8_t *p = src;
  size_t block;
  uint8_t *buf;
  int ret;

  if ((unsigned)algo >= sizeof(sizes) || (!src && len) || !digest)
    {
      return -EINVAL;
    }

  if (capacity < sizes[algo])
    {
      return -ENOSPC;
    }

  /* The DMA engine can read past the final byte to a word boundary.
   * Use an isolated, cache-line aligned buffer for unaligned and XIP
   * callers too. Non-final transfers always contain complete blocks.
   */

  block = len > HASH_BLOCK ? HASH_BLOCK : (len + 63u) & ~63u;
  if (!block) block = 64;
  buf = kmm_memalign(32, block);
  if (!buf) return -ENOMEM;
  ret = nxmutex_lock(&g_sf57_aes_lock);
  if (ret < 0) goto free_buf;

  uint32_t gate = SF57_RCC_AES & ~getreg32(SF57_RCC_ENR1);
  putreg32(gate, SF57_RCC_ESR1);
  hash_reset();
  /* IV_LOAD samples the mode already latched in HASH_SETTING.
   * Program the selector before pulsing LOAD when algorithms alternate.
   */

  putreg32(algo, HASH_CONFIG);
  putreg32((uint32_t)algo | HASH_IV, HASH_CONFIG);
  putreg32(algo, HASH_CONFIG);
  if (!len)
    {
      /* A zero DMA count cannot trigger the engine. */

      memset(buf, 0, 64);
      buf[0] = 0x80;
      ret = hash_run(buf, 64, false);
    }

  while (len && ret == 0)
    {
      size_t n = len < block ? len : block;
      memcpy(buf, p, n);
      ret = hash_run(buf, n, len == n);
      len -= n;
      p += n;
    }

  if (!ret)
    {
      for (int i = 0; i < sizes[algo]; i += 4)
        {
          uint32_t word = getreg32(HASH_RESULT + i);
          memcpy((uint8_t *)digest + i, &word, 4);
        }
    }

  hash_reset();
  if (gate) putreg32(gate, ECR1);
  nxmutex_unlock(&g_sf57_aes_lock);
free_buf:
  kmm_free(buf);
  return ret;
}
