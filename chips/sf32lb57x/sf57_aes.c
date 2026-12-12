/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aes.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

#include <nuttx/config.h>

#ifdef CONFIG_CRYPTO

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/arch.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/crypto/crypto.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>

#include "arm_internal.h"
#include "sf57_regs.h"

#define SF57_AES_BASE 0x5000d000u
#define SF57_AES_COMMAND (SF57_AES_BASE + 0x00u)
#define SF57_AES_STATUS (SF57_AES_BASE + 0x04u)
#define SF57_AES_IRQ_REG (SF57_AES_BASE + 0x08u)
#define SF57_AES_SETTING (SF57_AES_BASE + 0x0cu)
#define SF57_AES_AES_SETTING (SF57_AES_BASE + 0x10u)
#define SF57_AES_DMA_IN (SF57_AES_BASE + 0x14u)
#define SF57_AES_DMA_OUT (SF57_AES_BASE + 0x18u)
#define SF57_AES_DMA_DATA (SF57_AES_BASE + 0x1cu)
#define SF57_AES_IV_W0 (SF57_AES_BASE + 0x20u)
#define SF57_AES_EXT_KEY_W0 (SF57_AES_BASE + 0x30u)

#define SF57_AES_RCC_CLOCK (1u << 12)
#define SF57_AES_COMMAND_START (1u << 0)
#define SF57_AES_COMMAND_RESET (1u << 1)
#define SF57_AES_STATUS_BUSY (1u << 0)
#define SF57_AES_IRQ_DONE (1u << 0)
#define SF57_AES_IRQ_BUS_ERROR (1u << 1)
#define SF57_AES_IRQ_SETUP_ERROR (1u << 2)
#define SF57_AES_IRQ_STATUS_MASK                                               \
  (SF57_AES_IRQ_DONE | SF57_AES_IRQ_BUS_ERROR | SF57_AES_IRQ_SETUP_ERROR)
#define SF57_AES_LENGTH_SHIFT 3
#define SF57_AES_KEY_SELECT (1u << 5)
#define SF57_AES_OPERATION_SHIFT 7
#define SF57_AES_MODE_ECB 0u
#define SF57_AES_MODE_CTR 1u
#define SF57_AES_MODE_CBC 2u
#define SF57_AES_MPI_CBUS_START 0x10000000u
#define SF57_AES_MPI_CBUS_END 0x20000000u
#define SF57_AES_MPI_CBUS_TO_SBUS 0x50000000u
#define SF57_AES_TIMEOUT_MS 1000u
#define SF57_AES_BLOCK_SIZE 16u
#define SF57_AES_CACHE_LINE_SIZE 32u

mutex_t g_sf57_aes_lock = NXMUTEX_INITIALIZER;
static bool g_sf57_aes_initialized;

static uintptr_t sf57_aes_dma_address(uintptr_t address) {
  if (address >= SF57_AES_MPI_CBUS_START && address < SF57_AES_MPI_CBUS_END) {
    address += SF57_AES_MPI_CBUS_TO_SBUS;
  }

  return address;
}

static int sf57_aes_wait_idle(void) {
  clock_t start = clock_systime_ticks();

  while ((getreg32(SF57_AES_STATUS) & SF57_AES_STATUS_BUSY) != 0) {
    if (clock_systime_ticks() - start >= MSEC2TICK(SF57_AES_TIMEOUT_MS)) {
      return -ETIMEDOUT;
    }
  }

  return OK;
}

static void sf57_aes_reset(void) {
  putreg32(SF57_AES_COMMAND_RESET, SF57_AES_COMMAND);
  putreg32(0, SF57_AES_COMMAND);
  putreg32(SF57_AES_IRQ_STATUS_MASK, SF57_AES_IRQ_REG);
}

int up_cryptoinitialize(void) {
#ifdef CONFIG_CRYPTO_AES
  putreg32(SF57_AES_RCC_CLOCK, SF57_RCC_ESR1);
  sf57_aes_reset();
  g_sf57_aes_initialized = true;
#endif
  return OK;
}

#ifdef CONFIG_CRYPTO_AES
int aes_cypher(FAR void *out, FAR const void *in, size_t size,
               FAR const void *iv, FAR const void *key, size_t keysize,
               int mode, int encrypt) {
  FAR uint8_t *output = (FAR uint8_t *)out;
  FAR const uint8_t *input = (FAR const uint8_t *)in;
  FAR uint8_t *input_alloc = NULL;
  FAR uint8_t *output_alloc = NULL;
  FAR uint8_t *dma_input;
  FAR uint8_t *dma_output;
  size_t dma_size;
  size_t allocation_size;
  uint32_t setting;
  uint32_t hardware_mode;
  uint32_t key_length;
  int ret;

  if (size == 0) {
    return OK;
  }

  if (!output || !input || !key ||
      (encrypt != CYPHER_ENCRYPT && encrypt != CYPHER_DECRYPT)) {
    return -EINVAL;
  }

  if (keysize == 16) {
    key_length = 0;
  } else if (keysize == 24) {
    key_length = 1;
  } else if (keysize == 32) {
    key_length = 2;
  } else {
    return -EINVAL;
  }

  if (mode == AES_MODE_ECB) {
    hardware_mode = SF57_AES_MODE_ECB;
  } else if (mode == AES_MODE_CTR) {
    hardware_mode = SF57_AES_MODE_CTR;
    if (!iv) {
      return -EINVAL;
    }
  } else if (mode == AES_MODE_CBC) {
    hardware_mode = SF57_AES_MODE_CBC;
    if (!iv || (size & (SF57_AES_BLOCK_SIZE - 1u)) != 0) {
      return -EINVAL;
    }
  } else {
    return -ENOTSUP;
  }

  if ((mode == AES_MODE_ECB) && (size & (SF57_AES_BLOCK_SIZE - 1u)) != 0) {
    return -EINVAL;
  }

  if (size > SIZE_MAX - (SF57_AES_BLOCK_SIZE - 1u)) {
    return -E2BIG;
  }

  dma_size =
      (size + SF57_AES_BLOCK_SIZE - 1u) & ~(size_t)(SF57_AES_BLOCK_SIZE - 1u);
  if (dma_size > SIZE_MAX - (SF57_AES_CACHE_LINE_SIZE - 1u)) {
    return -E2BIG;
  }

  allocation_size = (dma_size + SF57_AES_CACHE_LINE_SIZE - 1u) &
                    ~(size_t)(SF57_AES_CACHE_LINE_SIZE - 1u);
  if (dma_size / SF57_AES_BLOCK_SIZE > 0x0fffffffu ||
      allocation_size > SIZE_MAX - (SF57_AES_CACHE_LINE_SIZE - 1u)) {
    return -E2BIG;
  }

  input_alloc = kmm_malloc(allocation_size + SF57_AES_CACHE_LINE_SIZE - 1u);
  output_alloc = kmm_malloc(allocation_size + SF57_AES_CACHE_LINE_SIZE - 1u);
  if (!input_alloc || !output_alloc) {
    ret = -ENOMEM;
    goto cleanup;
  }

  dma_input =
      (FAR uint8_t *)(((uintptr_t)input_alloc + SF57_AES_CACHE_LINE_SIZE - 1u) &
                      ~(uintptr_t)(SF57_AES_CACHE_LINE_SIZE - 1u));
  dma_output = (FAR uint8_t *)(((uintptr_t)output_alloc +
                                SF57_AES_CACHE_LINE_SIZE - 1u) &
                               ~(uintptr_t)(SF57_AES_CACHE_LINE_SIZE - 1u));
  memcpy(dma_input, input, size);
  if (dma_size > size) {
    memset(dma_input + size, 0, dma_size - size);
  }

  ret = nxmutex_lock(&g_sf57_aes_lock);
  if (ret < 0) {
    goto cleanup;
  }

  if (!g_sf57_aes_initialized) {
    ret = up_cryptoinitialize();
    if (ret < 0) {
      goto unlock;
    }
  }

  ret = sf57_aes_wait_idle();
  if (ret < 0) {
    sf57_aes_reset();
    goto unlock;
  }

  putreg32(SF57_AES_IRQ_STATUS_MASK, SF57_AES_IRQ_REG);
  setting = hardware_mode | (key_length << SF57_AES_LENGTH_SHIFT);
  if (encrypt == CYPHER_ENCRYPT) {
    setting |= (1u << SF57_AES_OPERATION_SHIFT);
  }

  for (size_t word = 0; word < keysize / sizeof(uint32_t); word++) {
    uint32_t value;
    memcpy(&value, (FAR const uint8_t *)key + word * sizeof(value),
           sizeof(value));
    putreg32(value, SF57_AES_EXT_KEY_W0 + word * sizeof(value));
  }

  if (mode != AES_MODE_ECB) {
    for (size_t word = 0; word < 4; word++) {
      uint32_t value;
      memcpy(&value, (FAR const uint8_t *)iv + word * sizeof(value),
             sizeof(value));
      putreg32(value, SF57_AES_IV_W0 + word * sizeof(value));
    }
  }

  putreg32(setting, SF57_AES_AES_SETTING);
  putreg32((uint32_t)sf57_aes_dma_address((uintptr_t)dma_input),
           SF57_AES_DMA_IN);
  putreg32((uint32_t)sf57_aes_dma_address((uintptr_t)dma_output),
           SF57_AES_DMA_OUT);
  putreg32((uint32_t)(dma_size / SF57_AES_BLOCK_SIZE), SF57_AES_DMA_DATA);

  up_clean_dcache((uintptr_t)dma_input, (uintptr_t)dma_input + allocation_size);
  up_clean_dcache((uintptr_t)dma_output,
                  (uintptr_t)dma_output + allocation_size);
  __asm__ volatile("dsb sy" ::: "memory");
  putreg32(SF57_AES_COMMAND_START, SF57_AES_COMMAND);

  ret = sf57_aes_wait_idle();
  if (ret < 0) {
    sf57_aes_reset();
    goto unlock;
  }

  if ((getreg32(SF57_AES_IRQ_REG) &
       (SF57_AES_IRQ_BUS_ERROR | SF57_AES_IRQ_SETUP_ERROR)) != 0) {
    ret = -EIO;
    goto clear_irq;
  }

  up_invalidate_dcache((uintptr_t)dma_output,
                       (uintptr_t)dma_output + allocation_size);
  memcpy(output, dma_output, size);
  ret = OK;

clear_irq:
  putreg32(SF57_AES_IRQ_STATUS_MASK, SF57_AES_IRQ_REG);
unlock:
  nxmutex_unlock(&g_sf57_aes_lock);
cleanup:
  if (input_alloc) {
    kmm_free(input_alloc);
  }

  if (output_alloc) {
    kmm_free(output_alloc);
  }

  return ret;
}
#endif /* CONFIG_CRYPTO_AES */
#endif /* CONFIG_CRYPTO */
