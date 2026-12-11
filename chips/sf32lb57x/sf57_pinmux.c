/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include <errno.h>
#include <stdint.h>

#include <arch/chip/peripherals.h>

#include "arm_internal.h"
#include "sf57_regs.h"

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
