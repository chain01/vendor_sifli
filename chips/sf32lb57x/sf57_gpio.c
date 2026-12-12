/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <nuttx/irq.h>
#include <nuttx/spinlock.h>
#include <nuttx/kmalloc.h>
#include <nuttx/ioexpander/gpio.h>
#include <errno.h>
#include "sf57_iochip.h"

#define GPIO_IRQ       (16 + 84)
#define INPUT          0x00
#define OUTPUT         0x04
#define DRIVE_ENABLE   0x10
#define IRQ_ENABLE     0x20
#define IRQ_DISABLE    0x24
#define EDGE_SELECT    0x2c
#define LEVEL_SELECT   0x30
#define HIGH_SET       0x38
#define HIGH_CLEAR     0x3c
#define LOW_SET        0x44
#define LOW_CLEAR      0x48
#define IRQ_STATUS     0x4c

struct sf57_pin_s
{
  struct gpio_dev_s dev;
  pin_interrupt_t callback;
  uint8_t pin;
  bool input_only;
};

static struct sf57_pin_s *g_pins[SF57_GPIO_COUNT];
static bool g_attached;

static int pin_read(struct gpio_dev_s *dev, bool *value)
{
  struct sf57_pin_s *p = (struct sf57_pin_s *)dev;
  uintptr_t bank = sf57_bank(p->pin);
  uint32_t mask = sf57_bit(p->pin);
  /* On 57x DIR reports input pads; the output latch is in DOR. */
  if (dev->gp_pintype == GPIO_OUTPUT_PIN)
    *value = (getreg32(bank + OUTPUT) & mask) != 0;
  else if (dev->gp_pintype == GPIO_OUTPUT_PIN_OPENDRAIN)
    *value = (getreg32(bank + DRIVE_ENABLE) & mask) == 0;
  else
    *value = (getreg32(bank + INPUT) & mask) != 0;
  return 0;
}

static int pin_write(struct gpio_dev_s *dev, bool value)
{
  struct sf57_pin_s *p = (struct sf57_pin_s *)dev;
  if (p->input_only) return -EACCES;
  if (dev->gp_pintype == GPIO_OUTPUT_PIN_OPENDRAIN)
    sf57_gpio_drive(p->pin, !value);
  else if (dev->gp_pintype == GPIO_OUTPUT_PIN)
    sf57_gpio_latch(p->pin, value);
  else return -EACCES;
  return 0;
}

static int pin_type(struct gpio_dev_s *dev, enum gpio_pintype_e type)
{
  struct sf57_pin_s *p = (struct sf57_pin_s *)dev;
  uintptr_t b = sf57_bank(p->pin);
  uint32_t mask = sf57_bit(p->pin);
  if (type > GPIO_INTERRUPT_BOTH_PIN) return -ENOTSUP;
  if (p->input_only && (type == GPIO_OUTPUT_PIN || type == GPIO_OUTPUT_PIN_OPENDRAIN))
    return -EACCES;
  uint32_t pull = type == GPIO_INPUT_PIN_PULLUP ? SF57_PULLUP :
                  type == GPIO_INPUT_PIN_PULLDOWN ? SF57_PULLDOWN : 0;
  irqstate_t flags = enter_critical_section();
  putreg32(mask, b + IRQ_DISABLE);
  sf57_gpio_drive(p->pin, false);
  sf57_pad(p->pin, 0, pull);
  if (type == GPIO_OUTPUT_PIN) sf57_gpio_drive(p->pin, true);
  if (type == GPIO_OUTPUT_PIN_OPENDRAIN) sf57_gpio_latch(p->pin, false);
  if (type >= GPIO_INTERRUPT_PIN)
    {
      bool edge = type != GPIO_INTERRUPT_HIGH_PIN && type != GPIO_INTERRUPT_LOW_PIN;
      bool high = type != GPIO_INTERRUPT_LOW_PIN && type != GPIO_INTERRUPT_FALLING_PIN;
      bool low = type != GPIO_INTERRUPT_HIGH_PIN && type != GPIO_INTERRUPT_RISING_PIN;
      putreg32(mask, b + (edge ? EDGE_SELECT : LEVEL_SELECT));
      putreg32(mask, b + (high ? HIGH_SET : HIGH_CLEAR));
      putreg32(mask, b + (low ? LOW_SET : LOW_CLEAR));
    }
  putreg32(mask, b + IRQ_STATUS);
  dev->gp_pintype = type;
  leave_critical_section(flags);
  return 0;
}

static int pin_attach(struct gpio_dev_s *dev, pin_interrupt_t cb)
{
  struct sf57_pin_s *p = (struct sf57_pin_s *)dev;
  irqstate_t flags = enter_critical_section();
  p->callback = cb;
  leave_critical_section(flags);
  return 0;
}

static int pin_enable(struct gpio_dev_s *dev, bool enable)
{
  struct sf57_pin_s *p = (struct sf57_pin_s *)dev;
  uintptr_t b = sf57_bank(p->pin);
  const uint32_t mask = sf57_bit(p->pin);
  if (enable && !p->callback) return -EINVAL;
  if (enable) putreg32(mask, b + IRQ_STATUS);
  putreg32(mask, b + (enable ? IRQ_ENABLE : IRQ_DISABLE));
  return 0;
}

static int pin_mask(struct gpio_dev_s *dev, bool mask)
{
  return pin_enable(dev, !mask);
}

static int pin_debounce(struct gpio_dev_s *dev, unsigned long ns)
{
  return ns == 0 ? 0 : -ENOTSUP;
}

static const struct gpio_operations_s g_pin_ops =
{
  .go_read = pin_read, .go_write = pin_write, .go_setpintype = pin_type,
  .go_attach = pin_attach, .go_enable = pin_enable,
  .go_setmask = pin_mask, .go_setdebounce = pin_debounce
};

static int gpio_irq(int irq, void *context, void *arg)
{
  for (unsigned basepin = 0; basepin < SF57_GPIO_COUNT; basepin += 32)
    {
      uintptr_t bank = sf57_bank(basepin);
      uint32_t pending = getreg32(bank + IRQ_STATUS) & getreg32(bank + 0x1c);
      putreg32(pending, bank + IRQ_STATUS);
      while (pending)
        {
          unsigned bit = __builtin_ctz(pending);
          unsigned pin = basepin + bit;
          pending &= pending - 1;
          if (pin < SF57_GPIO_COUNT && g_pins[pin] && g_pins[pin]->callback)
            g_pins[pin]->callback(&g_pins[pin]->dev, pin);
        }
    }
  return 0;
}

/* Board initialization is single threaded. The board only publishes pads
 * it owns; a switch on an analog resistor ladder is input-only. */
static int pin_register(unsigned pin, enum gpio_pintype_e type, bool input_only,
                        pin_interrupt_t handler)
{
  int ret;
  if (pin >= SF57_GPIO_COUNT) return -EINVAL;
  if (g_pins[pin]) return -EEXIST;
  if (!g_attached)
    {
      putreg32(SF57_GPIO_CLOCK, SF57_RCC_ESR2);
      putreg32(SF57_RCC_PINMUX, SF57_RCC_ESR1);
      ret = irq_attach(GPIO_IRQ, gpio_irq, NULL);
      if (ret < 0) return ret;
      g_attached = true;
      up_enable_irq(GPIO_IRQ);
    }
  struct sf57_pin_s *p = kmm_zalloc(sizeof(*p));
  if (!p) return -ENOMEM;
  p->pin = pin;
  p->input_only = input_only;
  p->dev.gp_ops = &g_pin_ops;
  if (type == GPIO_OUTPUT_PIN) sf57_gpio_latch(pin, false);
  ret = pin_type(&p->dev, type);
  if (ret == 0 && !handler) ret = gpio_pin_register(&p->dev, pin);
  if (ret < 0)
    {
      kmm_free(p);
      return ret;
    }
  g_pins[pin] = p;
  if (handler)
    {
      /* Board-owned interrupt. Keep it private so a GPIO open/ioctl
       * cannot replace the callback or reconfigure this pin.
       */

      sf57_pad(pin, 0, SF57_PULLUP);
      pin_attach(&p->dev, handler);
      return pin_enable(&p->dev, true);
    }

  return 0;
}

int sf57_gpio_register(unsigned pin, enum gpio_pintype_e type, bool input_only)
{
  return pin_register(pin, type, input_only, NULL);
}

int sf57_gpio_falling(unsigned pin, pin_interrupt_t handler)
{
  if (!handler) return -EINVAL;
  return pin_register(pin, GPIO_INTERRUPT_FALLING_PIN, true, handler);
}
