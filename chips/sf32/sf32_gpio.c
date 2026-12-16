/****************************************************************************
 * vendor/sifli/chips/sf32/sf32_gpio.c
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

/* Minimal PA-bank GPIO operations (M2-A1).  See include/sf32_gpio.h for the
 * register facts and for why this is not a /dev/gpio driver.
 *
 * Every function validates the pin number first: a wrong bank must produce
 * -ENODEV, never a read of an unrelated address.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include "arm_internal.h"
#include "include/sf32_gpio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifdef CONFIG_SF32LB57_EPD
#  define SF32_GPIO1_PA_PINS   58
#else
#  define SF32_GPIO1_PA_PINS   32
#endif

#define SF32_GPIO_REG(pin, offset) \
  (SF32_GPIO1_BASE + ((pin) / 32) * SF32_GPIO_BANK_STRIDE + (offset))

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool sf32_gpio_pin_valid(unsigned int pin)
{
  return pin < SF32_GPIO1_PA_PINS;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int sf32_gpio_read(unsigned int pin)
{
  if (!sf32_gpio_pin_valid(pin))
    {
      return -ENODEV;
    }

  return (getreg32(SF32_GPIO_REG(pin, SF32_GPIO_DIR)) >> (pin % 32)) & 1u;
}

int sf32_gpio_output(unsigned int pin, bool level)
{
  uint32_t bit;

  if (!sf32_gpio_pin_valid(pin))
    {
      return -ENODEV;
    }

  bit = 1u << (pin % 32);

  /* Set the level first, then enable the driver: enabling first would put a
   * stale DOR value on the pad for as long as the two writes take.
   */

  if (level)
    {
      putreg32(bit, SF32_GPIO_REG(pin, SF32_GPIO_DOSR));
    }
  else
    {
      putreg32(bit, SF32_GPIO_REG(pin, SF32_GPIO_DOCR));
    }

  putreg32(bit, SF32_GPIO_REG(pin, SF32_GPIO_DOESR));
  return OK;
}

uint32_t sf32_gpio_output_mask(void)
{
  return getreg32(SF32_GPIO_REG(0, SF32_GPIO_DOER));
}

int sf32_gpio_input(unsigned int pin)
{
  if (!sf32_gpio_pin_valid(pin))
    {
      return -ENODEV;
    }

  putreg32(1u << (pin % 32), SF32_GPIO_REG(pin, SF32_GPIO_DOECR));
  return OK;
}
