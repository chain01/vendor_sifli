/* SPDX-License-Identifier: Apache-2.0 */

/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_sdmmc2.c
 *
 * Native SDIO transport for the AIC8800D40LN module.
 *
 * The LCD board routes Wi-Fi to SDMMC2, the EPD board to SDMMC1.
 * Board code powers the module before probing. DMAC1 paces transfers.
 * Probe, CMD52/53 and bus changes share one mutex. DMA buffers are private
 * and cache-line aligned, so caller buffers may be unaligned.
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/cache.h>
#include <nuttx/semaphore.h>
#include <arch/chip/peripherals.h>
#include <nuttx/irq.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>
#include <nuttx/spinlock.h>
#include <arch/chip/irq.h>
#include <arch/chip/perf.h>
#include <arch/chip/wifi.h>
#include <nuttx/mmcsd.h>

#include "arm_internal.h"
#include "sf57_regs.h"
#include "sf57_iochip.h"

#if defined(CONFIG_SF57_WIFI)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Each pin group is ordered D2, D3, CLK, CMD, D0, D1. Keep the
 * controller, DAT1 interrupt and both DMA directions on the same bus.
 */

#ifdef CONFIG_SF57_BOARD_EPD
#  define SF57_SD_PORT          1
#  define SF57_SD_BASE          0x50045000u
#  define SF57_SD_IRQ           SF57_SDMMC1_IRQ
#  define SF57_SD_RCC_BIT       SF57_RCC_SDMMC1
#  define SF57_SD_DRQ           57
#  define SF57_SD_FIRST         12u
#  define SF57_SD_FSEL          2u
#  define SF57_WIFI_WAKE_HOST   11u
#  define SF57_WIFI_WAKE_PULL   SF57_PULLDOWN
#else
#  define SF57_SD_PORT          2
#  define SF57_SD_BASE          0x50046000u
#  define SF57_SD_IRQ           SF57_SDMMC2_IRQ
#  define SF57_SD_RCC_BIT       SF57_RCC_SDMMC2
#  define SF57_SD_DRQ           59
#  define SF57_SD_FIRST         0u
#  define SF57_SD_FSEL          3u
#  define SF57_WIFI_WAKE_HOST   57u
#  define SF57_WIFI_WAKE_PULL   0u
#endif

#define SF57_SD_CLK_PIN         (SF57_SD_FIRST + 2u)
#define SF57_SD_CMD_PIN         (SF57_SD_FIRST + 3u)
#define SF57_SD_D1_PIN          (SF57_SD_FIRST + 5u)

#define SF57_SD_SR             (SF57_SD_BASE + 0x00u)
#define SF57_SD_CCR            (SF57_SD_BASE + 0x04u)
#define SF57_SD_CAR            (SF57_SD_BASE + 0x08u)
#define SF57_SD_RIR            (SF57_SD_BASE + 0x0cu)
#define SF57_SD_RAR1           (SF57_SD_BASE + 0x10u)
#define SF57_SD_TOR            (SF57_SD_BASE + 0x20u)
#define SF57_SD_DCR            (SF57_SD_BASE + 0x24u)
#define SF57_SD_DLR            (SF57_SD_BASE + 0x28u)
#define SF57_SD_IER            (SF57_SD_BASE + 0x2cu)
#define SF57_SD_PCR            (SF57_SD_BASE + 0x34u)
#define SF57_SD_CLKCR          (SF57_SD_BASE + 0x30u)
#define SF57_SD_CDR            (SF57_SD_BASE + 0x3cu)
#define SF57_SD_CEATA          (SF57_SD_BASE + 0x48u)
#define SF57_SD_FDLR           (SF57_SD_BASE + 0x50u)
#define SF57_SD_CASR           (SF57_SD_BASE + 0x5cu)
#define SF57_SD_FIFO           (SF57_SD_BASE + 0x200u)

#define SF57_SD_SR_ALL          0x3ffffu
#define SF57_SD_CMD_START       (1u << 0)
#define SF57_SD_CMD_TX_ENABLE   (1u << 8)
#define SF57_SD_CMD_RESPONSE    (1u << 16)
#define SF57_SD_CMD_INDEX_SHIFT 18
#define SF57_SD_CMD_SENT        (1u << 12)
#define SF57_SD_CMD_DONE        (1u << 1)
#define SF57_SD_CMD_CRC_ERROR   (1u << 2)
#define SF57_SD_CMD_TIMEOUT     (1u << 3)
#define SF57_SD_CLK_STOP        (1u << 0)
#define SF57_SD_CLK_VOID_FIFO   (1u << 1)
#define SF57_SD_FDLR_VALID_EN   (1u << 12)
#define SF57_SD_CDR_CMD_OPEN    (1u << 5)
#define SF57_SD_CMD_TIMEOUT_MS  500u
#define SF57_SD_DATA_DONE       (1u << 5)
#define SF57_SD_DATA_TIMEOUT    (1u << 7)
#define SF57_SD_STARTBIT_ERROR  (1u << 8)
#define SF57_SD_DATA_ERRORS     ((1u << 6) | (1u << 7) | \
                                 (1u << 9) | (1u << 10) | (1u << 17))
#define SF57_SD_COMMAND_FLAGS   (SF57_SD_CMD_SENT | SF57_SD_CMD_DONE | \
                                 SF57_SD_CMD_CRC_ERROR | SF57_SD_CMD_TIMEOUT)

/* SDIO CCCR register addresses (function 0) */

#define SDIO_CCCR_CCCR          0x00
#define SDIO_CCCR_SDIO_REV      0x01
#define SDIO_CCCR_IOEX          0x02
#define SDIO_CCCR_IORW          0x03
#define SDIO_CCCR_IEN           0x04
#define SDIO_CCCR_BIC           0x07
#define SDIO_CCCR_CAPAB         0x08
#define SDIO_CCCR_CIS_PTR       0x09  /* 3 bytes, 0x09..0x0b */
#define SDIO_CCCR_SPEED         0x13
#define SDIO_SPEED_SHS          (1u << 0)
#define SDIO_SPEED_EHS          (1u << 1)

/* CIS tuple codes */

#define CISTPL_NULL             0x00
#define CISTPL_MANFID           0x20
#define CISTPL_END              0xff

/****************************************************************************
 * Private Data
 ****************************************************************************/

static mutex_t g_wifi_lock = NXMUTEX_INITIALIZER;
static struct sf57_wifi_info_s g_wifi_info;
static CODE void (*g_wifi_irq_handler)(FAR void *arg);
static FAR void *g_wifi_irq_arg;
static uint8_t g_wifi_cccr[16];
#define SF57_WIFI_DMA_BUFSIZE   32768u

static uint8_t g_wifi_dma_buffer[SF57_WIFI_DMA_BUFSIZE] aligned_data(32);
static FAR struct dma_chan_s *g_wifi_dma_chan;
static int g_wifi_dma_last_dir = -1;
static sem_t g_wifi_dma_sem;
static bool g_wifi_dma_sem_ready;
static bool g_wifi_card_irq_enabled;
static volatile ssize_t g_wifi_dma_result;
static volatile unsigned int g_wifi_test_interrupts;

static void wifi_host_irq(bool enable);
static int wifi_enable_irq(bool enable);
static int wifi_io_write8(uint8_t function, uint32_t addr, uint8_t value);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void wifi_clear_status(uint32_t status)
{
  putreg32(status, SF57_SD_SR);
}

static void wifi_pad(unsigned int pin)
{
  sf57_pad(pin, SF57_SD_FSEL, pin == SF57_SD_CLK_PIN ? 0 : SF57_PULLUP);
  modifyreg32(SF57_PIN_PA(pin), 1u << 14, 1u << 13); /* 8 mA */
}

static void wifi_pins(void)
{
  for (unsigned int pin = SF57_SD_FIRST; pin <= SF57_SD_D1_PIN; pin++)
    {
      wifi_pad(pin);
    }
}

static void wifi_set_clock(uint32_t hz)
{
  uint32_t source_hz = sf57_hclk_hz();
  uint32_t divider;
  uint32_t value;

  if (hz == 0)
    {
      modifyreg32(SF57_SD_CLKCR, 0, SF57_SD_CLK_STOP);
      return;
    }

  divider = source_hz / hz;
  if (source_hz % hz != 0)
    {
      divider++;
    }

  if (divider < 2)
    {
      divider = 2;
    }

  if (divider > 0x2000u)
    {
      divider = 0x2000u;
    }

  divider--;
  value = getreg32(SF57_SD_CLKCR) & ~((0x1fffu << 8) | SF57_SD_CLK_STOP);
  value |= (divider & 0x1fffu) << 8;
  value |= SF57_SD_CLK_VOID_FIFO;
  putreg32(value, SF57_SD_CLKCR);

  /* Scale hardware data timeout counter (~500 ms at active SD clock). */

  {
    uint32_t actual = source_hz / (divider + 1u);
    uint32_t timeout = actual / 2u;
    if (timeout < 400000u)
      {
        timeout = 400000u;
      }

    putreg32(timeout, SF57_SD_TOR);
  }
}

static void wifi_controller_reset(void)
{
  modifyreg32(SF57_RCC + 0x04u, 0, SF57_SD_RCC_BIT);
  up_udelay(10);
  modifyreg32(SF57_RCC + 0x04u, SF57_SD_RCC_BIT, 0);
  putreg32(511u << 16, SF57_SD_DCR);
  putreg32(0, SF57_SD_IER);
  wifi_clear_status(SF57_SD_SR_ALL);
  putreg32(SF57_SD_FDLR_VALID_EN, SF57_SD_FDLR);
  putreg32(400000u, SF57_SD_TOR);

  /* Disable card detect: the SDIO module is soldered and DAT3 (used as the
   * card-detect signal by default) is idle in 1-bit mode, which makes the
   * controller report "card exit" and hold the command path idle.
   */

  putreg32(0, SF57_SD_CDR);
}

/* Send one command and wait for completion; response (if any) in *rsp */

static int wifi_cmd(uint8_t index, uint32_t arg, bool expect_response,
                   FAR uint32_t *rsp)
{
  clock_t start;
  uint32_t ccr;

  wifi_clear_status(SF57_SD_COMMAND_FLAGS);

  /* Match the working SiFli SDMMC command path, which leaves CMD in
   * push-pull mode throughout SDIO discovery.
   */

  modifyreg32(SF57_SD_CDR, SF57_SD_CDR_CMD_OPEN, 0);
  putreg32(arg, SF57_SD_CAR);

  ccr = SF57_SD_CMD_START | SF57_SD_CMD_TX_ENABLE |
        ((uint32_t)index << SF57_SD_CMD_INDEX_SHIFT);
  if (expect_response)
    {
      ccr |= SF57_SD_CMD_RESPONSE;
    }

  putreg32(ccr, SF57_SD_CCR);

  start = clock_systime_ticks();
  while (true)
    {
      uint32_t status = getreg32(SF57_SD_SR);

      if ((status & SF57_SD_CMD_TIMEOUT) != 0)
        {
          return -ETIMEDOUT;
        }

      if (index != 5 && (status & SF57_SD_CMD_CRC_ERROR) != 0)
        {
          return -EIO;
        }

      if ((status & (expect_response ? SF57_SD_CMD_DONE : SF57_SD_CMD_SENT))
          != 0)
        {
          wifi_clear_status(status & SF57_SD_COMMAND_FLAGS);
          if (rsp != NULL)
            {
              *rsp = getreg32(SF57_SD_RAR1);
            }

          return OK;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(SF57_SD_CMD_TIMEOUT_MS))
        {
          return -ETIMEDOUT;
        }
    }
}

/* CMD52: read one byte from an SDIO function register */

static int wifi_io_read8(uint8_t function, uint32_t addr, FAR uint8_t *value)
{
  /* CMD52 read: bit31 = 0 (1 means write), bits30:28 function,
   * bits25:9 register address.
   */

  uint32_t arg = ((uint32_t)(function & 0x7u) << 28) |
                 ((addr & 0x1ffffu) << 9);
  uint32_t rsp = 0;
  int ret;

  ret = wifi_cmd(52, arg, true, &rsp);
  if (ret < 0)
    {
      return ret;
    }

  /* R5 state bits 13:12 are informational. Bits 15 and 14 report CRC
   * and illegal-command errors in addition to the function/range flags.
   */

  if ((rsp & 0x0000cb00u) != 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD52 read f=%u addr=%05lx R5=%08lx\n",
             function, (unsigned long)addr, (unsigned long)rsp);
      return -EIO;
    }

  *value = (uint8_t)(rsp & 0xffu);
  return OK;
}

static int wifi_io_read(uint8_t function, uint32_t addr, FAR uint8_t *buf,
                       size_t len)
{
  size_t i;
  int ret;

  for (i = 0; i < len; i++)
    {
      ret = wifi_io_read8(function, addr + i, &buf[i]);
      if (ret < 0)
        {
          return ret;
        }
    }

  return OK;
}

static void wifi_dump_identity(void)
{
  uint8_t cccr_rev = g_wifi_cccr[SDIO_CCCR_CCCR] & 0x0f;
  uint8_t sdio_rev = g_wifi_cccr[SDIO_CCCR_CCCR] >> 4;
  uint8_t sd_spec  = g_wifi_cccr[SDIO_CCCR_SDIO_REV];
  uint8_t ioen     = g_wifi_cccr[SDIO_CCCR_IOEX];
  uint8_t bic      = g_wifi_cccr[SDIO_CCCR_BIC];
  uint8_t caps     = g_wifi_cccr[SDIO_CCCR_CAPAB];
  uint32_t cis     = (uint32_t)g_wifi_cccr[SDIO_CCCR_CIS_PTR] |
                     ((uint32_t)g_wifi_cccr[SDIO_CCCR_CIS_PTR + 1] << 8) |
                     ((uint32_t)g_wifi_cccr[SDIO_CCCR_CIS_PTR + 2] << 16);

  syslog(LOG_INFO,
         "SF57 WiFi: SDIO CCCR=%02x rev=%02x sd=%02x ioen=%02x "
         "bic=%02x caps=%02x RCA=%04lx\n",
         cccr_rev, sdio_rev, sd_spec, ioen, bic, caps,
         (unsigned long)g_wifi_info.rca);
  syslog(LOG_INFO, "SF57 WiFi: CIS pointer=%06lx\n", (unsigned long)cis);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: wifi_probe
 *
 * Description:
 *   Configure the host at 400 kHz and enumerate the SDIO card.
 *   The module must already be powered by the board.
 *
 * Returned Value:
 *   Zero on success; a negated errno value on failure.
 *
 ****************************************************************************/

static int wifi_probe(void)
{
  uint32_t rsp = 0;
  uint32_t rca = 0;
  uint32_t ocr;
  uint32_t cis;
  uint32_t offset;
  uint8_t tuple;
  uint8_t length;
  uint8_t manf[4];
  int ret;
  int tries;

  /* 1. Controller and pads. */

  putreg32(SF57_SD_RCC_BIT, SF57_RCC_ESR2);
  up_udelay(100);

  syslog(LOG_INFO, "SF57 WiFi: RCC ENR2=%08lx ESR2=%08lx\n",
         (unsigned long)getreg32(SF57_RCC_ENR2),
         (unsigned long)getreg32(SF57_RCC_ESR2));

  wifi_pins();
  wifi_controller_reset();
  wifi_set_clock(400000u);
  up_mdelay(10);

  /* Sample the module's wake-host and DAT1 input levels for diagnostics. */

  sf57_pad(SF57_WIFI_WAKE_HOST, 0u, SF57_WIFI_WAKE_PULL);
  sf57_pad(SF57_SD_D1_PIN, 0u, 0);
  syslog(LOG_INFO, "SF57 WiFi: PA%02u level=%u PA%02u level=%u\n",
         SF57_WIFI_WAKE_HOST,
         !!(getreg32(sf57_bank(SF57_WIFI_WAKE_HOST)) &
            sf57_bit(SF57_WIFI_WAKE_HOST)),
         SF57_SD_D1_PIN,
         !!(getreg32(sf57_bank(SF57_SD_D1_PIN)) & sf57_bit(SF57_SD_D1_PIN)));

  /* Power the SD bus: PCR.PWR = 3 (ON), same value the vendor SDIO driver
   * programs (drv_sdio.c: hwp_sdmmc1->PCR = 0x03).
   */

  putreg32(0x03u, SF57_SD_PCR);
  up_mdelay(2);

  syslog(LOG_INFO, "SF57 WiFi: SD%d PCR=%08lx SR=%08lx "
         "CLKCR=%08lx CDR=%08lx\n", SF57_SD_PORT,
         (unsigned long)getreg32(SF57_SD_PCR),
         (unsigned long)getreg32(SF57_SD_SR),
         (unsigned long)getreg32(SF57_SD_CLKCR),
         (unsigned long)getreg32(SF57_SD_CDR));

  wifi_pad(SF57_SD_D1_PIN);

  /* 2. CMD0: reset the card into the idle state. */

  ret = wifi_cmd(0, 0, false, NULL);
  syslog(LOG_INFO, "SF57 WiFi: CMD0 -> %d\n", ret);
  if (ret < 0)
    {
      return ret;
    }

  up_mdelay(5);

  putreg32(1u, SF57_SD_CASR);
  up_mdelay(1);
  syslog(LOG_INFO, "SF57 WiFi: CASR=%08lx pads CLK=%08lx CMD=%08lx\n",
         (unsigned long)getreg32(SF57_SD_CASR),
         (unsigned long)getreg32(SF57_PIN_PA(SF57_SD_CLK_PIN)),
         (unsigned long)getreg32(SF57_PIN_PA(SF57_SD_CMD_PIN)));

  /* Query the card voltage window before waiting for its power-up bit.
   * CMD5 with argument zero is an inquiry, not a power-up request.
   */

  ret = wifi_cmd(5, 0, true, &rsp);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD5 inquiry failed %d SR=%08lx\n",
             ret, (unsigned long)getreg32(SF57_SD_SR));
      return ret;
    }

  ocr = rsp & 0x00300000u;
  if (ocr == 0 || (rsp & 0x70000000u) == 0)
    {
      return -ENODEV;
    }

  for (tries = 0; tries < 100; tries++)
    {
      rsp = 0;
      ret = wifi_cmd(5, ocr, true, &rsp);
      if (ret < 0)
        {
          return ret;
        }

      if ((rsp & 0x80000000u) != 0)
        {
          break;
        }

      up_mdelay(10);
    }

  g_wifi_info.ocr = rsp;
  g_wifi_info.functions = (rsp >> 28) & 7u;
  syslog(LOG_INFO, "SF57 WiFi: CMD5 OCR=%08lx tries=%d\n",
         (unsigned long)rsp, tries);

  if ((rsp & 0x80000000u) == 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: SDIO card not ready (no R4 response)\n");
      return -ETIMEDOUT;
    }

  /* 4. CMD3: ask for a relative card address. */

  rsp = 0;
  ret = wifi_cmd(3, 0, true, &rsp);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD3 failed %d\n", ret);
      return ret;
    }

  rca = rsp & 0xffff0000u;
  if (rca == 0 || (rsp & 0xe000u) != 0)
    {
      return -EIO;
    }

  g_wifi_info.rca = rca >> 16;
  syslog(LOG_INFO, "SF57 WiFi: CMD3 R6=%08lx RCA=%04lx\n",
         (unsigned long)rsp, (unsigned long)(rca >> 16));

  /* 5. CMD7: select the card. */

  ret = wifi_cmd(7, rca, true, NULL);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD7 failed %d\n", ret);
      return ret;
    }

  syslog(LOG_INFO, "SF57 WiFi: card selected\n");

  /* 6. Read the CCCR identity registers with CMD52. */

  ret = wifi_io_read(0, SDIO_CCCR_CCCR, g_wifi_cccr,
                    SDIO_CCCR_CIS_PTR + 3);
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD52 CCCR read failed %d\n", ret);
      return ret;
    }

  wifi_dump_identity();

  cis = (uint32_t)g_wifi_cccr[9] |
        ((uint32_t)g_wifi_cccr[10] << 8) |
        ((uint32_t)g_wifi_cccr[11] << 16);
  if (cis == 0 || cis > 0x1ffff)
    {
      return -EPROTO;
    }

  g_wifi_info.cis = cis;
  offset = 0;
  while (offset < 4096 && cis + offset < 0x1fffe)
    {
      ret = wifi_io_read8(0, cis + offset, &tuple);
      if (ret < 0)
        {
          return ret;
        }

      if (tuple == CISTPL_END)
        {
          break;
        }

      if (tuple == CISTPL_NULL)
        {
          offset++;
          continue;
        }

      ret = wifi_io_read8(0, cis + offset + 1, &length);
      if (ret < 0)
        {
          return ret;
        }

      if (length == 0xff || offset + length + 2 > 4096 ||
          cis + offset + length + 2 > 0x20000)
        {
          return -EPROTO;
        }

      if (tuple == CISTPL_MANFID && length >= sizeof(manf))
        {
          ret = wifi_io_read(0, cis + offset + 2, manf, sizeof(manf));
          if (ret < 0)
            {
              return ret;
            }

          g_wifi_info.vendor = manf[0] | ((uint16_t)manf[1] << 8);
          g_wifi_info.device = manf[2] | ((uint16_t)manf[3] << 8);
          syslog(LOG_INFO, "SF57 WiFi: VID=%04x PID=%04x functions=%u\n",
                 g_wifi_info.vendor, g_wifi_info.device,
                 g_wifi_info.functions);
          break;
        }

      offset += length + 2;
    }

  if (g_wifi_info.vendor != 0xc8a1 ||
      (g_wifi_info.device != 0x9084 && g_wifi_info.device != 0x9085 &&
       g_wifi_info.device != 0x9086))
    {
      return -ENODEV;
    }

  /* An independent controller reset need not reset the soldered card.
   * Restore the card's bus width before publishing the new host state.
   */

  ret = wifi_io_write8(0, SDIO_CCCR_BIC,
                      g_wifi_cccr[SDIO_CCCR_BIC] & ~3u);
  if (ret < 0)
    {
      return ret;
    }

  syslog(LOG_INFO, "SF57 WiFi: SDMMC%d enumeration done\n", SF57_SD_PORT);
  return OK;
}

static int wifi_io_write8(uint8_t function, uint32_t addr, uint8_t value)
{
  uint32_t response;
  uint32_t arg = (1u << 31) | ((uint32_t)function << 28) |
                 (addr << 9) | value;
  int ret;

  ret = wifi_cmd(52, arg, true, &response);
  if (ret < 0)
    {
      return ret;
    }

  if ((response & 0xcb00u) != 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD52 write f=%u addr=%05lx R5=%08lx\n",
             function, (unsigned long)addr, (unsigned long)response);
      return -EIO;
    }

  return OK;
}

static int wifi_set_bus(unsigned int width, uint32_t frequency)
{
  uint8_t original;
  uint8_t check = 0;
  uint8_t desired;
  uint32_t target_freq = frequency;
  int ret;

  if ((width != 1 && width != 4) ||
      frequency < 400000u || frequency > 48000000u)
    {
      return -EINVAL;
    }

  ret = wifi_io_read8(0, SDIO_CCCR_BIC, &original);
  if (ret < 0)
    {
      return ret;
    }

  desired = (original & ~3u) | (width == 4 ? 2u : 0u);
  ret = wifi_io_write8(0, SDIO_CCCR_BIC, desired);
  if (ret < 0)
    {
      return ret;
    }

  modifyreg32(SF57_SD_DCR, 3u << 11, width == 4 ? 1u << 11 : 0);
  ret = wifi_io_read8(0, SDIO_CCCR_BIC, &check);
  if (ret < 0 || (check & 3u) != (desired & 3u))
    {
      syslog(LOG_ERR, "SF57 WiFi: width %u write=%02x read=%02x ret=%d\n",
             width, desired, check, ret);
      wifi_io_write8(0, SDIO_CCCR_BIC, original);
      modifyreg32(SF57_SD_DCR, 3u << 11,
                  g_wifi_info.width == 4 ? 1u << 11 : 0);
      return ret < 0 ? ret : -EIO;
    }

  wifi_set_clock(target_freq);
  g_wifi_info.width = width;
  g_wifi_info.clock = sf57_hclk_hz() /
    (((getreg32(SF57_SD_CLKCR) >> 8) & 0x1fffu) + 1);
  return OK;
}

static void wifi_dma_done(FAR struct dma_chan_s *channel,
                         FAR void *arg, ssize_t length)
{
  (void)channel;
  (void)arg;
  g_wifi_dma_result = length;
  nxsem_post(&g_wifi_dma_sem);
}

static int wifi_transfer(bool write, uint8_t function, uint32_t address,
                         bool increment, FAR uint8_t *buffer, size_t length,
                         unsigned int blocksize)
{
  struct dma_config_s config =
    {
      .direction = write ? DMA_MEM_TO_DEV : DMA_DEV_TO_MEM,
      .priority = 1,
      .src_width = 4,
      .dst_width = 4,
      .src_drq = SF57_SD_DRQ,
      .dst_drq = SF57_SD_DRQ,
      .src_step = write ? 4 : 0,
      .dst_step = write ? 0 : 4
    };

  FAR struct dma_dev_s *device = sf57_dma_get_device();
  FAR struct dma_chan_s *channel;
  FAR uint8_t *dma_buf;
  bool direct_dma;
  uint32_t response = 0;
  uint32_t arg;
  uint32_t dcr;
  unsigned int count;
  size_t dma_length;
  clock_t start;
  int ret;
  int stopped;

  if (buffer == NULL || length == 0 ||
      length > 65024u ||
      function > g_wifi_info.functions || address > 0x1ffff ||
      (increment && length > 0x20000u - address) ||
      (blocksize == 0 && length > 512) ||
      (blocksize != 0 && (blocksize > 512 ||
                         length % blocksize != 0 ||
                         length / blocksize > 511)))
    {
      return -EINVAL;
    }

  dma_length = (length + 3) & ~3u;
  /* Use caller buffer directly when 32-byte cache-line aligned (zero copy);
   * fall back to internal SRAM staging buffer for short/unaligned transfers.
   */

  direct_dma = (((uintptr_t)buffer >= 0x20000000u) &&
                ((uintptr_t)buffer + length <= 0x20080000u) &&
                (((uintptr_t)buffer & 31u) == 0) &&
                ((length & 31u) == 0));
  if (!direct_dma && length > sizeof(g_wifi_dma_buffer))
    {
      return -EINVAL;
    }

  dma_buf = direct_dma ? buffer : g_wifi_dma_buffer;

  if (g_wifi_dma_chan == NULL)
    {
      g_wifi_dma_chan = DMA_GET_CHAN(device, 2);
      if (g_wifi_dma_chan == NULL)
        {
          return -EBUSY;
        }

      g_wifi_dma_last_dir = -1;
    }

  channel = g_wifi_dma_chan;
  if (g_wifi_dma_last_dir != (int)write)
    {
      ret = DMA_CONFIG(channel, &config);
      if (ret < 0)
        {
          return ret;
        }

      g_wifi_dma_last_dir = (int)write;
    }

  if (!g_wifi_dma_sem_ready)
    {
      nxsem_init(&g_wifi_dma_sem, 0, 0);
      g_wifi_dma_sem_ready = true;
    }
  else
    {
      while (nxsem_trywait(&g_wifi_dma_sem) == OK)
        {
        }
    }

  g_wifi_dma_result = -EINPROGRESS;
  if (write)
    {
      if (!direct_dma)
        {
          memcpy(dma_buf, buffer, length);
          if (dma_length > length)
            {
              memset(dma_buf + length, 0, dma_length - length);
            }
        }

      up_clean_dcache((uintptr_t)dma_buf,
                      (uintptr_t)dma_buf + dma_length);
    }
  else
    {
      up_invalidate_dcache((uintptr_t)dma_buf,
                           (uintptr_t)dma_buf + dma_length);
    }

  count = blocksize == 0 ? length & 0x1ffu : length / blocksize;
  arg = ((uint32_t)write << 31) | ((uint32_t)function << 28) |
        ((uint32_t)(blocksize != 0) << 27) |
        ((uint32_t)increment << 26) | (address << 9) | count;
  dcr = (g_wifi_info.width == 4 ? 1u << 11 : 0) |
        (1u << 8) |
        ((uint32_t)((blocksize == 0 ? length : blocksize) - 1) << 16);
  if (!write)
    {
      dcr |= (1u << 9) | 1u;
    }

  if (!write && g_wifi_irq_handler != NULL)
    {
      /* Mask host DAT1 IRQ detection during the 4-bit read phase without
       * issuing CMD52 traffic to CCCR_IEN. Upper driver rearms after drain.
       */

      wifi_host_irq(false);
    }

  wifi_clear_status(SF57_SD_DATA_ERRORS | SF57_SD_DATA_DONE);
  putreg32(length - 1, SF57_SD_DLR);
  putreg32(dcr, SF57_SD_DCR);
  ret = DMA_START(channel, wifi_dma_done, NULL,
                  write ? SF57_SD_FIFO : (uintptr_t)dma_buf,
                  write ? (uintptr_t)dma_buf : SF57_SD_FIFO,
                  dma_length);
  if (ret < 0)
    {
      goto stop;
    }

  ret = wifi_cmd(53, arg, true, &response);
  if (ret < 0 || (response & 0xcb00u) != 0)
    {
      ret = ret < 0 ? ret : -EIO;
      goto stop;
    }

  if (write)
    {
      modifyreg32(SF57_SD_DCR, 0, 1u);
    }

  ret = nxsem_tickwait_uninterruptible(&g_wifi_dma_sem, MSEC2TICK(1000));
  if (ret == OK && g_wifi_dma_result != dma_length)
    {
      ret = g_wifi_dma_result < 0 ? g_wifi_dma_result : -EIO;
    }

  if (ret < 0)
    {
      goto stop;
    }

  start = clock_systime_ticks();
  while (true)
    {
      uint32_t status = getreg32(SF57_SD_SR);
      if (status & SF57_SD_DATA_ERRORS)
        {
          ret = (status & SF57_SD_DATA_TIMEOUT) != 0 ?
                -ETIMEDOUT : -EIO;
          break;
        }

      if ((status & SF57_SD_DATA_DONE) != 0)
        {
          ret = OK;
          break;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(1000))
        {
          ret = -ETIMEDOUT;
          break;
        }
    }

stop:
  stopped = DMA_STOP(channel);
  if (ret == OK && stopped < 0)
    {
      ret = stopped;
    }

  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: CMD53 %s len=%u ret=%d DMA=%ld "
             "SR=%08lx DCR=%08lx\n", write ? "write" : "read",
             (unsigned int)length, ret, (long)g_wifi_dma_result,
             (unsigned long)getreg32(SF57_SD_SR),
             (unsigned long)getreg32(SF57_SD_DCR));
    }
  else if (!write)
    {
      up_invalidate_dcache((uintptr_t)dma_buf,
                           (uintptr_t)dma_buf + dma_length);
      if (!direct_dma)
        {
          memcpy(buffer, dma_buf, length);
        }
    }

  putreg32(g_wifi_info.width == 4 ? 1u << 11 : 0, SF57_SD_DCR);
  wifi_clear_status(SF57_SD_DATA_DONE | SF57_SD_DATA_ERRORS | SF57_SD_STARTBIT_ERROR);
  if (ret < 0)
    {
      wifi_host_irq(false);
      g_wifi_card_irq_enabled = false;
      wifi_io_write8(0, 0x06, function);
      g_wifi_info.ready = false;
      if (g_wifi_dma_chan != NULL)
        {
          DMA_PUT_CHAN(device, g_wifi_dma_chan);
          g_wifi_dma_chan = NULL;
          g_wifi_dma_last_dir = -1;
        }
    }

  return ret;
}

static int wifi_irq(int irq, FAR void *context, FAR void *arg)
{
  uint32_t status = getreg32(SF57_SD_SR);

  (void)irq;
  (void)context;
  (void)arg;

  if ((status & (1u << 16)) != 0)
    {
      modifyreg32(SF57_SD_IER, 1u << 16, 0);
      putreg32(1u << 16, SF57_SD_SR);
      if (g_wifi_irq_handler != NULL)
        {
          g_wifi_irq_handler(g_wifi_irq_arg);
        }
    }

  return OK;
}

static void wifi_host_irq(bool enable)
{
  irqstate_t flags = enter_critical_section();
  modifyreg32(SF57_SD_IER, 1u << 16, 0);
  if (enable)
    {
      putreg32((1u << 1) | (1u << 2) | (1u << 3), SF57_SD_CEATA);
      putreg32(1u << 16, SF57_SD_SR);
      modifyreg32(SF57_SD_IER, 0, 1u << 16);
    }
  else
    {
      putreg32(0, SF57_SD_CEATA);
    }

  leave_critical_section(flags);
}

static int wifi_set_card_irq(bool enable)
{
  uint8_t original;
  uint8_t value;
  int ret;

  ret = wifi_io_read8(0, SDIO_CCCR_IEN, &original);
  if (ret < 0)
    {
      return ret;
    }

  value = enable ? (original | 3u) : (original & ~2u);
  if ((value & 0xfeu) == 0)
    {
      value &= ~1u;
    }

  ret = wifi_io_write8(0, SDIO_CCCR_IEN, value);
  if (ret == OK)
    {
      g_wifi_card_irq_enabled = enable;
    }

  return ret;
}

static int wifi_enable_irq(bool enable)
{
  if (enable)
    {
      if (!g_wifi_info.ready || g_wifi_irq_handler == NULL)
        {
          return -ENODEV;
        }

      if (!g_wifi_card_irq_enabled)
        {
          int ret = wifi_set_card_irq(true);
          if (ret < 0)
            {
              return ret;
            }
        }
    }

  wifi_host_irq(enable);
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int sf57_wifi_probe(void)
{
  int ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_wifi_info.ready)
    {
      nxmutex_unlock(&g_wifi_lock);
      return OK;
    }

  memset(&g_wifi_info, 0, sizeof(g_wifi_info));
  g_wifi_card_irq_enabled = false;
  g_wifi_info.width = 1;
  g_wifi_info.clock = 400000;
  ret = wifi_probe();
  if (ret == OK)
    {
      g_wifi_info.ready = true;
    }
  else
    {
      putreg32(0, SF57_SD_IER);
      putreg32(0, SF57_SD_DCR);
      wifi_set_clock(0);
    }

  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

int sf57_wifi_get_info(FAR struct sf57_wifi_info_s *info)
{
  int ret;

  if (info == NULL)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  *info = g_wifi_info;
  nxmutex_unlock(&g_wifi_lock);
  return OK;
}

int sf57_wifi_readb(uint8_t function, uint32_t address, FAR uint8_t *value)
{
  int ret;

  if (value == NULL || function > 7 || address > 0x1ffff)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = g_wifi_info.ready ?
        wifi_io_read8(function, address, value) : -ENODEV;
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

int sf57_wifi_writeb(uint8_t function, uint32_t address, uint8_t value)
{
  int ret;

  if (function > 7 || address > 0x1ffff)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = g_wifi_info.ready ?
        wifi_io_write8(function, address, value) : -ENODEV;
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

int sf57_wifi_transfer(bool write, uint8_t function, uint32_t address,
                       bool increment, FAR uint8_t *buffer, size_t length,
                       unsigned int blocksize)
{
  int ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = g_wifi_info.ready ?
        wifi_transfer(write, function, address, increment,
                     buffer, length, blocksize) : -ENODEV;
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

int sf57_wifi_set_bus(unsigned int width, uint32_t frequency)
{
  int ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = g_wifi_info.ready ? wifi_set_bus(width, frequency) : -ENODEV;
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

static int wifi_attach_irq(CODE void (*handler)(FAR void *arg), FAR void *arg)
{
  irqstate_t flags;
  int ret;

  wifi_host_irq(false);
  if (handler == NULL && g_wifi_card_irq_enabled && g_wifi_info.ready)
    {
      wifi_set_card_irq(false);
    }

  up_disable_irq(SF57_SD_IRQ);
  ret = irq_attach(SF57_SD_IRQ, wifi_irq, NULL);
  if (ret == OK)
    {
      flags = enter_critical_section();
      g_wifi_irq_handler = handler;
      g_wifi_irq_arg = arg;
      leave_critical_section(flags);
      if (handler != NULL)
        {
          up_enable_irq(SF57_SD_IRQ);
        }
    }

  return ret;
}

int sf57_wifi_attach_irq(CODE void (*handler)(FAR void *arg), FAR void *arg)
{
  int ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = wifi_attach_irq(handler, arg);
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

int sf57_wifi_enable_irq(bool enable)
{
  int ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  ret = g_wifi_info.ready ? wifi_enable_irq(enable) : -ENODEV;
  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

static uint8_t wifi_crc8(FAR const uint8_t *bytes, size_t length)
{
  uint8_t crc = 0;

  for (size_t i = 0; i < length; i++)
    {
      crc ^= bytes[i];
      for (unsigned int bit = 0; bit < 8; bit++)
        {
          crc = (crc & 0x80) != 0 ? (crc << 1) ^ 0x07 : crc << 1;
        }
    }

  return crc;
}

static int wifi_bootrom_read(uint32_t address, FAR uint32_t *value)
{
  uint8_t packet[512];
  uint8_t status;
  uint8_t words;
  uint32_t returned;
  uint16_t id;
  clock_t start;
  size_t length;
  int ret;

  /* AIC V3 carries the LMAC header after a four-byte reserved word.
   * Header length includes that word. Debug task ID is 1, host ID is 100.
   */

  memset(packet, 0, sizeof(packet));
  packet[0] = 16;
  packet[2] = 0x11;
  packet[3] = wifi_crc8(packet, 3);
  packet[8] = 0;
  packet[9] = 4;
  packet[10] = 1;
  packet[12] = 100;
  packet[14] = 4;
  memcpy(packet + 16, &address, sizeof(address));

  ret = wifi_transfer(true, 1, 0x10, false, packet, sizeof(packet), 512);
  if (ret < 0)
    {
      return ret;
    }

  start = clock_systime_ticks();
  do
    {
      ret = wifi_io_read8(1, 0x04, &status);
      if (ret < 0)
        {
          return ret;
        }

      if ((status & 0x7f) != 0)
        {
          break;
        }

      nxsig_usleep(1000);
    }
  while (clock_systime_ticks() - start < MSEC2TICK(1000));

  status &= 0x7f;
  if (status == 0)
    {
      return -ETIMEDOUT;
    }

  if (status == 120)
    {
      ret = wifi_io_read8(1, 0x05, &words);
      if (ret < 0)
        {
          return ret;
        }

      length = (size_t)words * 4;
    }
  else
    {
      length = (size_t)status * 512;
    }

  if (length < 24 || length > sizeof(packet))
    {
      return -EPROTO;
    }

  memset(packet, 0, sizeof(packet));
  ret = wifi_transfer(false, 1, 0x0f, false, packet, length,
                      status == 120 ? 0 : 512);
  if (ret < 0)
    {
      return ret;
    }

  /* The E2A message includes its 0xaddede2a validity pattern before
   * the parameters. Validate all lengths and the matching confirmation.
   */

  id = packet[4] | ((uint16_t)packet[5] << 8);
  length = packet[0] | ((size_t)(packet[1] & 0x0f) << 8);
  memcpy(&returned, packet + 12, sizeof(returned));
  if (packet[2] != 0x11 || length < 20 || length > sizeof(packet) - 4 ||
      id != 0x0401 || packet[10] != 8 || packet[11] != 0 ||
      returned != 0xaddede2a)
    {
      return -EPROTO;
    }

  memcpy(&returned, packet + 16, sizeof(returned));
  if (returned != address)
    {
      return -EPROTO;
    }

  memcpy(value, packet + 20, sizeof(*value));
  return OK;
}

static void wifi_test_irq(FAR void *arg)
{
  (void)arg;
  g_wifi_test_interrupts++;
}

int sf57_wifi_bus_test(void)
{
  uint8_t ioen;
  uint8_t ready;
  unsigned int completed = 0;
  bool irq_attached = false;
  uint32_t value;
  clock_t start;
  int ret;

  ret = nxmutex_lock(&g_wifi_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (!g_wifi_info.ready)
    {
      ret = -ENODEV;
      goto out;
    }

  if (g_wifi_irq_handler != NULL)
    {
      ret = -EBUSY;
      goto out;
    }

  ret = wifi_io_read8(0, SDIO_CCCR_IOEX, &ioen);
  if (ret == OK)
    {
      ret = wifi_io_write8(0, SDIO_CCCR_IOEX, ioen | 2);
    }

  if (ret < 0)
    {
      goto out;
    }

  start = clock_systime_ticks();
  do
    {
      ret = wifi_io_read8(0, SDIO_CCCR_IORW, &ready);
      if (ret < 0 || (ready & 2) != 0)
        {
          break;
        }

      nxsig_usleep(1000);
    }
  while (clock_systime_ticks() - start < MSEC2TICK(1000));

  if (ret < 0 || (ready & 2) == 0)
    {
      ret = ret < 0 ? ret : -ETIMEDOUT;
      goto out;
    }

  ret = wifi_io_write8(0, 0x110, 0);
  if (ret == OK)
    {
      ret = wifi_io_write8(0, 0x111, 2);
    }

  if (ret == OK)
    {
      ret = wifi_io_write8(0, 0xf2, 0x7f);
    }

  if (ret == OK)
    {
      ret = wifi_io_write8(1, 0x07, 1);
    }

  if (ret == OK)
    {
      ret = wifi_io_write8(1, 0x00, 7);
    }

  if (ret < 0)
    {
      goto out;
    }

  syslog(LOG_INFO, "SF57 WiFi: CMD52 function 1 enabled, block size 512\n");
  ret = wifi_attach_irq(wifi_test_irq, NULL);
  if (ret < 0)
    {
      goto out;
    }

  irq_attached = true;
  g_wifi_test_interrupts = 0;

  for (unsigned int mode = 0; mode < 5; mode++)
    {
      unsigned int width = mode == 0 ? 1 : 4;
      uint32_t frequency = mode < 2 ? 400000 :
                           mode == 2 ? 12000000 :
                           mode == 3 ? 24000000 : 48000000;
      uint32_t reference = 0;

      ret = wifi_set_bus(width, frequency);
      if (ret < 0)
        {
          goto out;
        }

      for (unsigned int repeat = 0; repeat < 16; repeat++)
        {
          ret = wifi_enable_irq(true);
          if (ret == OK)
            {
              ret = wifi_bootrom_read(0x40500000u, &value);
            }

          if (ret < 0 || (repeat > 0 && value != reference))
            {
              ret = ret < 0 ? ret : -EIO;
              syslog(LOG_ERR, "SF57 WiFi: bootrom %u-bit %lu Hz "
                     "failed %d\n", width,
                     (unsigned long)g_wifi_info.clock, ret);
              goto out;
            }

          reference = value;
          completed++;
        }

      syslog(LOG_INFO, "SF57 WiFi: bootrom %u-bit %lu Hz 16/16 "
             "chip=%08lx\n", width, (unsigned long)g_wifi_info.clock,
             (unsigned long)reference);
    }

  if (g_wifi_test_interrupts < completed)
    {
      syslog(LOG_ERR, "SF57 WiFi: DAT1 %u/%u interrupts\n",
             g_wifi_test_interrupts, completed);
      ret = -EIO;
      goto out;
    }

  syslog(LOG_INFO, "SF57 WiFi: DAT1 interrupts %u/%u PASS\n",
         g_wifi_test_interrupts, completed);
  ret = wifi_bootrom_read(0x00000004u, &value);
  if (ret == OK)
    {
      syslog(LOG_INFO, "SF57 WiFi: chip revision[4]=%08lx\n",
             (unsigned long)value);
    }

  if (ret == OK)
    {
      ret = wifi_bootrom_read(0x00000020u, &value);
      if (ret == OK)
        {
          syslog(LOG_INFO, "SF57 WiFi: chip revision[20]=%08lx\n",
                 (unsigned long)value);
        }
    }

  if (ret == OK)
    {
      syslog(LOG_INFO, "SF57 WiFi: native SDIO data test %u requests PASS\n",
             completed + 2);
    }

out:
  if (irq_attached)
    {
      int disabled = wifi_enable_irq(false);
      modifyreg32(SF57_SD_IER, 1u << 16, 0);
      wifi_attach_irq(NULL, NULL);
      if (ret == OK)
        {
          ret = disabled;
        }
    }

  nxmutex_unlock(&g_wifi_lock);
  return ret;
}

#endif /* CONFIG_SF57_WIFI */
