/* SPDX-License-Identifier: Apache-2.0 */
/* Standalone Cortex-M33 firmware. No SDK, flash, PSRAM or OS dependencies. */

#include "wire.h"

extern uint32_t _bss_start;
extern uint32_t _bss_end;
static volatile uint32_t g_pending;

static void notify_host(void)
{
  ac_barrier();
  AC_TRIGGER(AC_C4) = AC_BIT;
  ac_barrier();
}

void acpu_fault(void)
{
  AC_REPLY->cfsr = AC_MMIO(0xe000ed28u);
  AC_REPLY->state = AC_FAULT;
  notify_host();
  for (;;) __asm__ volatile ("wfi");
}

void acpu_mailbox(void)
{
  if (AC_PENDING(AC_C3) & AC_BIT)
    {
      AC_CLEAR(AC_C3) = AC_BIT;
      AC_REPLY->irqs++;
      g_pending = 1;
    }

  ac_barrier();
}

static uint32_t ac_crc32(const volatile uint8_t *bytes, unsigned int len,
                         uint32_t crc)
{
  for (unsigned int i = 0; i < len; i++)
    {
      crc ^= bytes[i];
      for (unsigned int j = 0; j < 8; j++)
        {
          crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }

  return crc;
}

static void dispatch(void)
{
  const volatile struct ac_frame *in = AC_REQUEST;
  volatile struct ac_frame *out = &AC_REPLY->frame;
  uint32_t seq = in->sequence;
  unsigned int len = in->len;

  if (!seq || seq == AC_REPLY->accepted || len > AC_MAX_DATA)
    {
      acpu_fault();
    }

  AC_REPLY->accepted = seq;
  out->src = in->dst;
  out->dst = in->src;
  out->flags = 0;
  out->reserved = 0;
  if (out->src == AC_STALL && in->src == AC_CONTROL)
    {
      /* Diagnostic: acknowledge consumption in SRAM but suppress the
       * return interrupt and stop processing until HCPU resets this core.
       */

      ac_barrier();
      for (;;) __asm__ volatile ("wfi");
    }
  else if (out->src == AC_CRC32 || out->src == AC_LOAD)
    {
      unsigned int repeat = out->src == AC_LOAD ? SF57_ACPU_REPEAT : 1;
      uint32_t crc = UINT32_MAX;
      uint32_t start = AC_MMIO(0xe0001004u);
      for (unsigned int i = 0; i < repeat; i++)
        {
          crc = ac_crc32(in->data, len, crc);
        }

      uint32_t cycles = AC_MMIO(0xe0001004u) - start;
      for (unsigned int i = 0; i < 4; i++)
        {
          out->data[i] = (uint8_t)(~crc >> (i * 8));
          out->data[i + 4] = (uint8_t)(cycles >> (i * 8));
        }

      out->len = repeat == 1 ? 4 : sizeof(struct sf57_acpu_load_s);
    }
  else if (out->src == AC_ECHO)
    {
      for (unsigned int i = 0; i < len; i++)
        {
          out->data[i] = in->data[i];
        }

      out->len = len;
    }
  else
    {
      /* Return transport credit, without routing an unsupported message. */

      out->len = 0;
    }

  ac_barrier();
  out->sequence = seq;
  notify_host();
}

void acpu_reset(void)
{
  __asm__ volatile ("cpsid i" ::: "memory");
  AC_MMIO(0xe000ed08u) = AC_VTOR;
  for (uint32_t *p = &_bss_start; p < &_bss_end; p++) *p = 0;

  /* Use reset cache policy (both disabled) for all internal SRAM. */

  if (AC_MMIO(0xe000ed14u) & (3u << 16)) acpu_fault();
  AC_MMIO(0xe000edfcu) |= 1u << 24; /* DEMCR.TRCENA */
  AC_MMIO(0xe0000fb0u) = 0xc5acce55u;
  AC_MMIO(0xe0001000u) |= 1u;       /* DWT.CYCCNTENA on the worker */
  AC_CLEAR(AC_C3) = AC_BIT;
  AC_IER(AC_C3) |= AC_BIT;
  AC_MMIO(0xe000e280u + 4u * (AC_IRQ / 32)) = 1u << (AC_IRQ % 32);
  AC_MMIO(0xe000e100u + 4u * (AC_IRQ / 32)) = 1u << (AC_IRQ % 32);
  AC_REPLY->vtor = AC_MMIO(0xe000ed08u);
  AC_REPLY->cpuid = AC_MMIO(0xe000ed00u);
  AC_REPLY->state = AC_READY;
  notify_host();
  for (;;)
    {
      __asm__ volatile ("cpsid i" ::: "memory");
      if (!g_pending) __asm__ volatile ("dsb sy; wfi" ::: "memory");
      __asm__ volatile ("cpsie i; isb" ::: "memory");
      if (g_pending)
        {
          g_pending = 0;
          dispatch();
        }
    }
}
