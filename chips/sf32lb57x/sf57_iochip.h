/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_SRC_SF32LB57X_IOCHIP_H
#define __ARCH_ARM_SRC_SF32LB57X_IOCHIP_H
#include "arm_internal.h"
#include <arch/chip/peripherals.h>
#include <errno.h>
#include "sf57_regs.h"

#define SF57_GPIO1        0x500a0000u
#define SF57_GPIO_CLOCK   (1u << 0)
#define SF57_RCC_ESR2     (SF57_RCC + 0x14)
#define SF57_PULLDOWN     (1u << 8)
#define SF57_PULLUP       (3u << 8)
#define SF57_GPIO_COUNT   58


static inline uintptr_t sf57_bank(unsigned pin)
{
  return SF57_GPIO1 + (pin >> 5) * 0x80;
}

static inline uint32_t sf57_bit(unsigned pin)
{
  return 1u << (pin & 31);
}

static inline void sf57_pad(unsigned pin, unsigned function, uint32_t pull)
{
  modifyreg32(SF57_PIN_PA(pin), 0x7ffu, function | pull | SF57_PIN_INPUT);
}

static inline void sf57_gpio_latch(unsigned pin, bool high)
{
  putreg32(sf57_bit(pin), sf57_bank(pin) + (high ? 0x08 : 0x0c));
}

static inline void sf57_gpio_drive(unsigned pin, bool enable)
{
  putreg32(sf57_bit(pin), sf57_bank(pin) + (enable ? 0x14 : 0x18));
}
#endif
