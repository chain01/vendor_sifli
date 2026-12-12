/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57x LCDC1, SDR QSPI command interface and RGB565 layer DMA. */

#include <nuttx/arch.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/semaphore.h>
#include <nuttx/spinlock.h>
#include <arch/board/sf57_layout.h>
#include <arch/chip/lcdc.h>
#include <errno.h>
#include "arm_internal.h"
#include "sf57_regs.h"

#define LCDC_BASE        0x50008000u
#define REG(off)         (LCDC_BASE + (off))
#define COMMAND          REG(0x00)
#define STATUS           REG(0x04)
#define IRQ_STATUS       REG(0x08)
#define SETTING          REG(0x0c)
#define CANVAS_TL        REG(0x10)
#define CANVAS_BR        REG(0x14)
#define LAYER_CONFIG     REG(0x1c)
#define LAYER_TL         REG(0x20)
#define LAYER_BR         REG(0x24)
#define LAYER_SRC        REG(0x2c)
#define LCD_CONF         REG(0x70)
#define LCD_SINGLE       REG(0x80)
#define LCD_WR           REG(0x84)
#define LCD_RD           REG(0x88)
#define SPI_CONF         REG(0x8c)
#define SPI_EXT          REG(0x90)

#define LCDC_GATE        (1u << 7)
#define LCDC_CLK_MASK    (3u << 16)
#define LCDC_CLK_RC48    (2u << 16)
#define INTF_SPI         (1u << 2)
#define SPI_RGB565       (1u << 11)
#define INTF_DIV1        (1u << 21)
#define INTF_DIV_UPDATE  (1u << 25)
#define AUTO_GATE        (1u << 8)
#define QSPI_4LINE       (2u << 17)
#define QSPI_BASE_MODE   ((1u << 25) | (1u << 26))
#define CS_END           (1u << 27)
#define WRITE_LEN(n)     (((n) - 1u) << 22)
#define READ_LEN(n)      (((n) - 1u) << 20)
#define READ_MODE        (1u << 24)
#define SDR_DIV(n)       ((n) << 17)
#define WRITE_CLOCK      SDR_DIV(1)   /* 48 MHz pixel transfers */
#define READ_CLOCK       SDR_DIV(24)  /* 2 MHz register reads */
#define WRITE_COMMAND    4u
#define WRITE_DATA       5u
#define READ_DATA        11u
#define SINGLE_BUSY      (1u << 4)
#define FRAME_BUSY       1u
#define FRAME_EOF        1u
#define FIFO_OVERFLOW    2u
#define FRAME_EVENTS     (FRAME_EOF | FIFO_OVERFLOW)
#define EVENTS_RAW       (FRAME_EVENTS << 16)
#define LAYER_OPAQUE     ((1u << 29) | (255u << 4) | (1u << 3))
#define STRIDE_SHIFT     13

static sem_t g_done = SEM_INITIALIZER(0);
static volatile uint32_t g_events;
#ifdef CONFIG_SF57_LCD_SINGLE_DATA
static bool g_single_data = true;
#else
static bool g_single_data = false;
#endif

static inline uint32_t qspi_mode(void)
{
  return QSPI_BASE_MODE | (g_single_data ? 0u : QSPI_4LINE);
}

static void lcdc_reset(void)
{
  modifyreg32(SF57_RCC, 0, LCDC_GATE);
  modifyreg32(SF57_RCC, LCDC_GATE, 0);
  putreg32(INTF_SPI | SPI_RGB565 | INTF_DIV1 | INTF_DIV_UPDATE, LCD_CONF);
  putreg32(qspi_mode() | CS_END, SPI_CONF);
  putreg32(WRITE_CLOCK, SPI_EXT);
  putreg32(AUTO_GATE, SETTING);
}

static int lcdc_interrupt(int irq, void *context, void *arg)
{
  uint32_t events = getreg32(IRQ_STATUS) & FRAME_EVENTS;
  if (events != 0)
    {
      putreg32(AUTO_GATE, SETTING);
      putreg32(events | (events << 16), IRQ_STATUS);
      g_events = events;
      nxsem_post(&g_done);
    }

  return OK;
}

int sf57_lcdc_initialize(void)
{
  int ret;

  putreg32(LCDC_GATE | SF57_RCC_PINMUX, SF57_RCC_ESR1);
  /* An independent 48 MHz parent keeps bus timing stable across CPUFreq. */

  modifyreg32(SF57_RCC_CSR, LCDC_CLK_MASK, LCDC_CLK_RC48);
  lcdc_reset();
  ret = irq_attach(SF57_LCDC1_IRQ, lcdc_interrupt, NULL);
  if (ret == OK)
    {
      up_enable_irq(SF57_LCDC1_IRQ);
    }

  return ret;
}

void sf57_lcdc_set_single_data(bool single)
{
  g_single_data = single;
  putreg32(qspi_mode() | CS_END, SPI_CONF);
}

bool sf57_lcdc_is_single_data(void)
{
  return g_single_data;
}

static int lcdc_wait_idle(void)
{
  clock_t start = clock_systime_ticks();

  while ((getreg32(LCD_SINGLE) & SINGLE_BUSY) ||
         (getreg32(STATUS) & FRAME_BUSY))
    {
      if (clock_systime_ticks() - start >= MSEC2TICK(50))
        {
          lcdc_reset();
          return -ETIMEDOUT;
        }
    }

  return OK;
}

static int lcdc_single(uint32_t spi, uint32_t type, uint32_t value)
{
  putreg32(qspi_mode() | spi, SPI_CONF);
  if (type != READ_DATA)
    {
      putreg32(value, LCD_WR);
    }

  putreg32(type, LCD_SINGLE);
  return lcdc_wait_idle();
}

int sf57_lcdc_write(uint32_t command, uint32_t value, unsigned int bytes)
{
  int ret;

  if (bytes > 4)
    {
      return -EINVAL;
    }

  ret = lcdc_single(WRITE_LEN(4) | (bytes ? 0 : CS_END), WRITE_COMMAND,
                    command);
  if (ret == OK && bytes != 0)
    {
      ret = lcdc_single(CS_END | WRITE_LEN(bytes), WRITE_DATA, value);
    }

  return ret;
}

int sf57_lcdc_read(uint32_t command, unsigned int bytes, uint32_t *value)
{
  int ret;

  if (bytes == 0 || bytes > 4 || value == NULL)
    {
      return -EINVAL;
    }

  putreg32(READ_CLOCK, SPI_EXT);
  ret = lcdc_single(WRITE_LEN(4), WRITE_COMMAND, command);
  if (ret == OK)
    {
      ret = lcdc_single(CS_END | READ_MODE | READ_LEN(bytes), READ_DATA, 0);
      if (ret == OK)
        {
          *value = getreg32(LCD_RD);
        }
    }

  putreg32(WRITE_CLOCK, SPI_EXT);
  return ret;
}

int sf57_lcdc_blit(uint32_t command, const uint16_t *src, unsigned int width,
                   unsigned int height, unsigned int stride)
{
  uintptr_t start = (uintptr_t)src;
  uint32_t end;
  int ret;

  if (!src || width == 0 || height == 0 || width > 1024 || height > 1024 ||
      stride < width * 2 || stride > SF57_LCDC_MAX_STRIDE ||
      ((start | stride) & 3) != 0)
    {
      return -EINVAL;
    }

  end = (width - 1) | ((height - 1) << 16);
  /* Internal SRAM is non-cacheable; only clean cached external memory. */
  if (start < SF57_SRAM_BASE || start - SF57_SRAM_BASE >= SF57_SRAM_SIZE)
    {
      up_clean_dcache(start, start + (height - 1) * stride + width * 2);
    }

  UP_DSB();

  ret = lcdc_single(WRITE_LEN(4), WRITE_COMMAND, command);
  if (ret < 0)
    {
      return ret;
    }

  putreg32(qspi_mode() | CS_END, SPI_CONF);
  putreg32(0, CANVAS_TL);
  putreg32(end, CANVAS_BR);
  putreg32(0, LAYER_TL);
  putreg32(end, LAYER_BR);
  putreg32(start, LAYER_SRC);
  putreg32(LAYER_OPAQUE | (stride << STRIDE_SHIFT), LAYER_CONFIG);

  nxsem_reset(&g_done, 0);
  g_events = 0;
  putreg32(FRAME_EVENTS | EVENTS_RAW, IRQ_STATUS);
  putreg32(AUTO_GATE | FRAME_EVENTS, SETTING);
  putreg32(1, COMMAND);
  ret = nxsem_tickwait_uninterruptible(&g_done, MSEC2TICK(200));
  if (ret < 0 || (g_events & FIFO_OVERFLOW))
    {
      /* Stop DMA before releasing the source buffer on an error. */
      irqstate_t flags = enter_critical_section();
      lcdc_reset();
      leave_critical_section(flags);
      return ret < 0 ? ret : -EIO;
    }

  /* EOF reports frame completion. Retain ownership of the interface
   * until the serial engine is idle before issuing the next command.
   */

  return lcdc_wait_idle();
}
