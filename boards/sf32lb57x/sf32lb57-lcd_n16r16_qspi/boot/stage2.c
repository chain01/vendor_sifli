/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include "sf57_layout.h"
#include "sf57_regs.h"

#define REG32(a) (*(volatile uint32_t *)(a))

extern void sf57_enter_app(uint32_t sp, uint32_t pc) __attribute__((noreturn));

static void report(const char *text)
{
  while (*text)
    {
      while (!(REG32(SF57_UART_ISR) & SF57_UART_TXE)) {}
      REG32(SF57_UART_TDR) = (unsigned char)*text++;
    }
  while (!(REG32(SF57_UART_ISR) & SF57_UART_TC)) {}
}

void sf57_boot_main(void)
{
  /* ROM initialized the NOR XIP window and uses UART1 at 1 Mbaud. */
  const volatile uint32_t *vectors = (const uint32_t *)SF57_APP_BASE;
  uint32_t sp = vectors[0];
  uint32_t pc = vectors[1];
  uint32_t length = REG32(SF57_NOR_BASE + SF57_TABLE_IMAGES + 2 * SF57_TABLE_IMG_SIZE);
  if (length < 8 || length > SF57_APP_LIMIT ||
      sp <= SF57_SRAM_BASE || sp > SF57_SRAM_BASE + SF57_SRAM_SIZE ||
      (sp & 7) || !(pc & 1) || pc - 1 < SF57_APP_BASE ||
      pc - 1 - SF57_APP_BASE >= length)
    {
      report("SF57 stage2: invalid HCPU image\r\n");
      return;
    }

  report("openvela SF57 stage2 / NOR XIP\r\n");
  REG32(0xe000e010) = 0;
  REG32(0xe000ed08) = SF57_APP_BASE;
  sf57_enter_app(sp, pc);
}
