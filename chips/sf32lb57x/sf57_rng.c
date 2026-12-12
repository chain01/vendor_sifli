/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_rng.c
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

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <errno.h>
#include <string.h>

#include <nuttx/drivers/drivers.h>
#include <nuttx/fs/fs.h>
#include <nuttx/mutex.h>

#include <arch/chip/perf.h>

#include "arm_internal.h"

#if defined(CONFIG_SF57_TRNG) && \
    (defined(CONFIG_DEV_RANDOM) || defined(CONFIG_DEV_URANDOM_ARCH))

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SF57_RCC_ESR1       0x50000010u
#define SF57_RCC_TRNG       (1u << 14)
#define SF57_TRNG_BASE      0x5000f000u
#define SF57_TRNG_CTRL      (SF57_TRNG_BASE + 0x00)
#define SF57_TRNG_STAT      (SF57_TRNG_BASE + 0x04)
#define SF57_TRNG_CFG       (SF57_TRNG_BASE + 0x08)
#define SF57_TRNG_IRQ_REG         (SF57_TRNG_BASE + 0x0c)
#define SF57_TRNG_RAND_SEED0  (SF57_TRNG_BASE + 0x10)
#define SF57_TRNG_RAND_NUM0   (SF57_TRNG_BASE + 0x30)
#define SF57_TRNG_SEED_START  (1u << 0)
#define SF57_TRNG_RAND_START  (1u << 1)
#define SF57_TRNG_SEED_STOP   (1u << 2)
#define SF57_TRNG_RAND_STOP   (1u << 3)
#define SF57_TRNG_SEED_VALID  (1u << 1)
#define SF57_TRNG_RAND_VALID  (1u << 3)
#define SF57_TRNG_LOCKUP      (1u << 2)
#define SF57_TRNG_TIMEOUT_MS 100u

/****************************************************************************
 * Private Data
 ****************************************************************************/

static mutex_t g_sf57_rng_lock = NXMUTEX_INITIALIZER;
static bool g_sf57_rng_seeded;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static ssize_t sf57_rng_read(FAR struct file *filep, FAR char *buffer,
                             size_t buflen)
{
  size_t offset = 0;
  int ret;

  (void)filep;
  if (!buffer && buflen != 0) return -EINVAL;

  ret = nxmutex_lock(&g_sf57_rng_lock);
  if (ret < 0) return ret;

  while (offset < buflen)
    {
      size_t remaining = buflen - offset;
      uint32_t value;
      uint32_t frequency = sf57_hclk_hz();
      uint32_t timeout = frequency ?
        (frequency / 1000u) * SF57_TRNG_TIMEOUT_MS : 24000000u;
      uint32_t start;
      uint32_t spins = timeout; /* Also bound the wait if DWT is stopped. */
      uint32_t valid;
      uintptr_t data_reg;

      if (!g_sf57_rng_seeded)
        {
          putreg32(SF57_TRNG_SEED_START, SF57_TRNG_CTRL);
          valid = SF57_TRNG_SEED_VALID;
          data_reg = SF57_TRNG_RAND_SEED0;
        }
      else
        {
          putreg32(SF57_TRNG_RAND_START, SF57_TRNG_CTRL);
          valid = SF57_TRNG_RAND_VALID;
          data_reg = SF57_TRNG_RAND_NUM0;
        }

      start = *(volatile uint32_t *)0xe0001004u;
      while (!(getreg32(SF57_TRNG_STAT) & valid))
        {
          if (getreg32(SF57_TRNG_IRQ_REG) & SF57_TRNG_LOCKUP)
            {
              nxmutex_unlock(&g_sf57_rng_lock);
              return offset != 0 ? (ssize_t)offset : -EIO;
            }

          if (--spins == 0 || (uint32_t)(*(volatile uint32_t *)0xe0001004u - start) >=
              timeout)
            {
              nxmutex_unlock(&g_sf57_rng_lock);
              return offset != 0 ? (ssize_t)offset : -ETIMEDOUT;
            }
        }

      value = getreg32(data_reg);
      if (!g_sf57_rng_seeded)
        {
          g_sf57_rng_seeded = true;
          continue;
        }
      size_t copy = remaining < sizeof(value) ? remaining : sizeof(value);
      memcpy(buffer + offset, &value, copy);
      offset += copy;
    }

  nxmutex_unlock(&g_sf57_rng_lock);
  return (ssize_t)offset;
}

static const struct file_operations g_sf57_rng_ops =
{
  NULL,
  NULL,
  sf57_rng_read,
};

static void sf57_rng_initialize(void)
{
  putreg32(SF57_RCC_TRNG, SF57_RCC_ESR1);
  modifyreg32(SF57_TRNG_CFG, 0, 1u);
  modifyreg32(SF57_TRNG_CTRL,
              SF57_TRNG_SEED_STOP | SF57_TRNG_RAND_STOP, 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#ifdef CONFIG_DEV_RANDOM
void devrandom_register(void)
{
  sf57_rng_initialize();
  register_driver("/dev/random", &g_sf57_rng_ops, 0444, NULL);
}
#endif

#ifdef CONFIG_DEV_URANDOM_ARCH
void devurandom_register(void)
{
#ifndef CONFIG_DEV_RANDOM
  sf57_rng_initialize();
#endif
  register_driver("/dev/urandom", &g_sf57_rng_ops, 0444, NULL);
}
#endif

#endif /* CONFIG_SF57_TRNG */
