/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 LCDC1 native 8-bit EPD timing. See SiFli-EPD-Platform
 * project/dfu/dfu_display.c and SiFli-SDK bf0_hal_lcdc.c.
 */

#include <nuttx/config.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/semaphore.h>
#include <arch/chip/perf.h>
#include <arch/chip/tcon.h>
#include <errno.h>
#include "arm_internal.h"
#include "sf57_regs.h"

#define LCDC(off)         (0x50008000u + (off))
#define COMMAND           LCDC(0x00)
#define STATUS            LCDC(0x04)
#define IRQ_STATUS        LCDC(0x08)
#define SETTING           LCDC(0x0c)
#define CANVAS_BR         LCDC(0x14)
#define CANVAS_BG         LCDC(0x18)
#define LAYER_CONFIG      LCDC(0x1c)
#define LAYER_BR          LCDC(0x24)
#define LAYER_SRC         LCDC(0x2c)
#define CONV_CFG          LCDC(0x60)
#define GREY_CONV         LCDC(0x64)
#define FLEX_SEL_H        LCDC(0x6c)
#define LCD_CONF          LCDC(0x70)
#define LCD_IF_CONF       LCDC(0x74)
#define TCON1             LCDC(0x108)
#define TCON2             LCDC(0x10c)
#define TCON3             LCDC(0x110)
#define TCON4             LCDC(0x114)
#define PALETTE(i)        LCDC(0x400 + 4u * (i))

#define LCDC_CLOCK        (1u << 7)
#define LCDC_CLK_MASK     (3u << 16)
#define FRAME_EOF         1u
#define FIFO_OVERFLOW     2u
#define FRAME_EVENTS      (FRAME_EOF | FIFO_OVERFLOW)
#define CLEAR_EVENTS      (FRAME_EVENTS | (FRAME_EVENTS << 16))
#define AUTO_GATE         (1u << 8)
#define PANEL_HZ          48000000u
#define LINE_CLOCKS       (SF57_TCON_COLS / 4u)
#define BOTTOM_RIGHT      (((SF57_TCON_ROWS - 1) << 16) | (SF57_TCON_COLS - 1))

static sem_t g_done = SEM_INITIALIZER(0);
static volatile uint32_t g_events;

static int tcon_irq(int irq, void *context, void *arg)
{
  uint32_t status = getreg32(IRQ_STATUS);

  if (status & FRAME_EVENTS)
    {
      putreg32(AUTO_GATE, SETTING);
      putreg32(CLEAR_EVENTS, IRQ_STATUS);
      g_events = status | (status >> 16);
      nxsem_post(&g_done);
    }

  return OK;
}

void sf57_tcon_clean(const uint8_t *pixels)
{
  uintptr_t start = (uintptr_t)pixels;
  up_clean_dcache(start, start + SF57_TCON_ROWS * SF57_TCON_COLS);
  UP_DSB();
}

int sf57_tcon_begin(const uint8_t *pixels)
{
  uint32_t hz = sf57_hclk_hz();
  int ret;

  if (!pixels || ((uintptr_t)pixels & 31) ||
      (getreg32(SF57_RCC_CFGR) & 255) > 1 ||
      hz < 2 * PANEL_HZ || hz % PANEL_HZ)
    {
      return -EINVAL;
    }

  ret = irq_attach(SF57_LCDC1_IRQ, tcon_irq, NULL);
  if (ret < 0)
    {
      return ret;
    }

  putreg32(LCDC_CLOCK, SF57_RCC_ESR1);
  modifyreg32(SF57_RCC_CSR, LCDC_CLK_MASK, 0); /* SYSCLK */
  modifyreg32(SF57_RCC, 0, LCDC_CLOCK);
  modifyreg32(SF57_RCC, LCDC_CLOCK, 0);

  /* INTF=TCON, interface divider 1, commit. Gate clock inverted,
   * always-on during a frame. LSL/LBL/LEL/GSTA = 20/48/24/3.
   */

  putreg32((8u << 2) | (1u << 21) | (1u << 25), LCD_CONF);
  modifyreg32(LCD_IF_CONF, 0, 1u << 23);
  putreg32((hz / PANEL_HZ) | (1u << 12) | (1u << 17) | (1u << 19), TCON1);
  putreg32(20u | (48u << 8) | (24u << 16) | (3u << 24), TCON2);
  putreg32(LINE_CLOCKS | (LINE_CLOCKS << 16), TCON3);
  putreg32(SF57_TCON_ROWS | (1u << 16) | (3u << 20) | (1u << 24), TCON4);

  /* F2_SWAP, line buffer bypass, layer 0 indexed L8 with 1 B/pixel. */

  putreg32(1u << 15, FLEX_SEL_H);
  putreg32(6, CONV_CFG);
  modifyreg32(GREY_CONV, 0, 1u << 30);
  putreg32(1u << 26, CANVAS_BG);
  putreg32(BOTTOM_RIGHT, CANVAS_BR);
  putreg32(BOTTOM_RIGHT, LAYER_BR);
  putreg32((uintptr_t)pixels, LAYER_SRC);
  putreg32((1u << 29) | (SF57_TCON_COLS << 13) | (255u << 4) | 6u,
           LAYER_CONFIG);
  putreg32(AUTO_GATE, SETTING);
  putreg32(CLEAR_EVENTS, IRQ_STATUS);
  up_enable_irq(SF57_LCDC1_IRQ);
  return OK;
}

int sf57_tcon_frame(uint8_t codes)
{
  int ret;

  if (getreg32(STATUS) & 1u)
    {
      return -EBUSY;
    }

  for (unsigned int i = 0; i < 4; i++)
    {
      uint32_t color = 0xff000000u | ((codes >> (2 * i)) & 3u);
      putreg32(color, PALETTE(i));
      if (getreg32(PALETTE(i)) != color)
        {
          return -EIO;
        }
    }

  nxsem_reset(&g_done, 0);
  g_events = 0;
  putreg32(CLEAR_EVENTS, IRQ_STATUS);
  putreg32(AUTO_GATE | FRAME_EVENTS, SETTING);
  UP_DSB();
  putreg32(1, COMMAND);
  ret = nxsem_tickwait_uninterruptible(&g_done, MSEC2TICK(100));
  if (ret < 0)
    {
      return ret;
    }

  return (g_events & FRAME_EVENTS) == FRAME_EOF ? OK : -EIO;
}

void sf57_tcon_end(void)
{
  /* Abort a timed-out DMA before the board changes the source again. */

  up_disable_irq(SF57_LCDC1_IRQ);
  modifyreg32(SF57_RCC, 0, LCDC_CLOCK);
  modifyreg32(SF57_RCC, LCDC_CLOCK, 0);
  putreg32(LCDC_CLOCK, SF57_RCC + 0x18); /* ECR1 */
  irq_detach(SF57_LCDC1_IRQ);
}
