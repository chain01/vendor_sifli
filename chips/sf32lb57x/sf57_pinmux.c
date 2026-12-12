/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include <nuttx/arch.h>

#include <stdbool.h>
#include <errno.h>
#include <stdint.h>

#include <arch/chip/peripherals.h>

#include "arm_internal.h"
#include "sf57_iochip.h"

#define SF57_PIN_FSEL_MASK  0xffu
#define SF57_PIN_PULL_MASK  (3u << 8)
#define SF57_PIN_FLAGS_MASK (SF57_PIN_FSEL_MASK | SF57_PIN_PULL_MASK | \
                             SF57_PIN_INPUT)

int sf57_pinmux_set_freeio(unsigned int pin, unsigned int function,
                           uint32_t pull)
{
  if (pin >= 58 || function < 16 || function > SF57_PIN_FSEL_MASK ||
      (pull & ~SF57_PIN_PULL_MASK) != 0)
    {
      return -EINVAL;
    }

  modifyreg32(SF57_PIN_PA(pin), SF57_PIN_FLAGS_MASK,
              function | pull | SF57_PIN_INPUT);
  return OK;
}

int sf57_pinmux_set_input(unsigned int pin)
{
  if (pin >= SF57_GPIO_COUNT)
    {
      return -EINVAL;
    }

  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  sf57_gpio_drive(pin, false);
  return sf57_pinmux_set_fixed(pin, 0, SF57_PIN_INPUT);
}

int sf57_pinmux_set_output(unsigned int pin, bool high)
{
  if (pin >= SF57_GPIO_COUNT)
    {
      return -EINVAL;
    }

  /* Set the output latch before connecting the driver to a power gate.
   * Repeated writes must never briefly put an enabled rail in high-Z.
   */

  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  sf57_gpio_latch(pin, high);
  sf57_gpio_drive(pin, true);
  return sf57_pinmux_set_fixed(pin, 0, 0);
}

int sf57_pinmux_read(unsigned int pin)
{
  if (pin >= SF57_GPIO_COUNT)
    {
      return -EINVAL;
    }

  return (getreg32(sf57_bank(pin)) & sf57_bit(pin)) != 0;
}

int sf57_pinmux_set_drive(unsigned int pin, unsigned int milliamps)
{
  uint32_t drive;

  switch (milliamps)
    {
      case 2:  drive = 0; break;
      case 4:  drive = 2; break;
      case 8:  drive = 1; break;
      case 12: drive = 3; break;
      default: return -EINVAL;
    }

  if (pin >= 58)
    {
      return -EINVAL;
    }

  modifyreg32(SF57_PIN_PA(pin), 3u << 13, drive << 13);
  return OK;
}

int sf57_pinmux_set_fixed(unsigned int pin, unsigned int function,
                          uint32_t flags)
{
  if (pin >= 58 || function >= 16 || (flags & SF57_PIN_FSEL_MASK) != 0)
    {
      return -EINVAL;
    }

  putreg32(function | flags, SF57_PIN_PA(pin));
  return OK;
}

bool sf57_pinmux_pins_shorted(unsigned int pin_a, unsigned int pin_b)
{
  bool read_when_low;
  bool read_when_high;

  if (pin_a >= SF57_GPIO_COUNT || pin_b >= SF57_GPIO_COUNT ||
      pin_a == pin_b)
    {
      return false;
    }

  putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
  sf57_gpio_drive(pin_a, false);
  sf57_gpio_drive(pin_b, false);
  sf57_pad(pin_a, 0, 0);
  sf57_pinmux_set_drive(pin_a, 2);

  /* Drive pin_a low against weak pull-up on pin_b. */
  sf57_pad(pin_b, 0, SF57_PULLUP);
  sf57_gpio_latch(pin_a, false);
  sf57_gpio_drive(pin_a, true);
  up_udelay(20);
  read_when_low = (getreg32(sf57_bank(pin_b)) & sf57_bit(pin_b)) != 0;

  /* Drive pin_a high against weak pull-down on pin_b. */
  sf57_pad(pin_b, 0, SF57_PULLDOWN);
  sf57_gpio_latch(pin_a, true);
  up_udelay(20);
  read_when_high = (getreg32(sf57_bank(pin_b)) & sf57_bit(pin_b)) != 0;

  /* Park both pins safely as high-Z inputs. */
  sf57_gpio_drive(pin_a, false);
  sf57_pad(pin_a, 0, 0);
  sf57_pad(pin_b, 0, 0);

  return !read_when_low && read_when_high;
}
