/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aic_sdio.c
 *
 * AIC8800 SDIO host callbacks backed by the board's native SDMMC2 transport.
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <string.h>

#include <nuttx/arch.h>
#include <nuttx/compiler.h>
#include <syslog.h>
#include <nuttx/semaphore.h>
#include <arch/chip/sdmmc2.h>

#include "aic_cfg.h"
#include "aic_log.h"
#include "aic_porting_types.h"
#include "rtos_port.h"
#include "sdio_port.h"
#include "sdio_def.h"
#include "sdio_api.h"
#include "sys_api.h"
#include "wifi_def.h"
#include "aic8800_wifi.h"

static struct sf57_wifi_sdio_stats_s g_sdio_stats;

struct aic_sdio_dev sdio_dev;

uint8_t config_rxtask_insdio = 0;
uint8_t config_irq_sus = 1;
unsigned char aicwifi_sdio_rxdata_mode = 0;
int msgcfm_poll_en = 0;
uint8_t sdio_unexcept_test = 0;

int aicwifi_vrf_mode = 0;
int aicwifi_wpa_log_level = 0;

/* Consumer (fhost_rx=25 -> NuttX 130) must outrank producer
 * (sdio_datrx=27 -> NuttX 128) so 24 KB aggregated RX bursts drain and
 * release sdio_rx_buf slots before the producer fetches the next burst.
 */
uint32_t sdio_datrx_priority = 27;
uint32_t sdio_oobirq_priority = 27;
uint32_t sdio_pwrclt_priority = 31;
uint32_t fhost_cntrl_priority = 25;
uint32_t fhost_wpa_priority = 29;
uint32_t fhost_tx_priority = 55;  /* NuttX 100: equal to app (100) for TX aggregation + fast TCP ACK */
uint32_t fhost_rx_priority = 25;
uint32_t fhost_tcack_priority = 29;
uint32_t cli_cmd_priority = 39;
uint32_t rwnx_timer_priority = 26;
uint32_t rwnx_wifi_priority = 27;
uint32_t rwnx_apm_priority = 30;
uint32_t tcpip_priority = 29;
uint32_t task_end_prio = 32;

uint32_t sdio_datrx_stack_size = 2048;
uint32_t sdio_oobirq_stack_size = 2048;
uint32_t sdio_pwrctl_stack_size = 1024;
uint32_t fhost_cntrl_stack_size = 3072;
uint32_t fhost_wpa_stack_size = 4096;
uint32_t fhost_tx_stack_size = 3072;
uint32_t fhost_rx_stack_size = 3072;
uint32_t fhost_tcack_stack_size = 2048;
uint32_t cli_cmd_stack_size = 2048;
uint32_t rwnx_timer_stack_size = 2048;
uint32_t rwnx_wifi_stack_size = 2048;
uint32_t rwnx_apm_stack_size = 3072;

static void (*g_aic_irq_handler)(void);

static int aic_read_f0(uint32_t address, uint8_t *value)
{
  return sf57_wifi_readb(0, address, value);
}

static int aic_write_f0(uint32_t address, uint8_t value)
{
  return sf57_wifi_writeb(0, address, value);
}

static int aic_enable_func1(void)
{
  uint8_t value;
  int ret = aic_read_f0(0x02, &value);
  if (ret < 0) return ret;

  ret = aic_write_f0(0x02, value | (1u << 1));
  if (ret < 0) return ret;

  for (unsigned int attempt = 0; attempt < 100; attempt++)
    {
      ret = aic_read_f0(0x03, &value);
      if (ret < 0) return ret;
      if (value & (1u << 1)) return 0;
      up_mdelay(1);
    }

  return -ETIMEDOUT;
}

static int aic_set_block_size(uint32_t address)
{
  int ret = aic_write_f0(address, 0x00);
  if (ret == 0) ret = aic_write_f0(address + 1, 0x02);
  return ret;
}

static void aic_rx_worker_wakeup(void)
{
  if (sdio_dev.sdio_rx_sema != NULL)
    {
      aicwf_rtos_semaphore_signal(sdio_dev.sdio_rx_sema, true);
    }
}

static void aic_dat1_handler(FAR void *arg)
{
  (void)arg;
  if (g_aic_irq_handler != NULL)
    {
      g_aic_irq_handler();
    }
}

#ifndef CONFIG_SF57_WIFI_SDIO_WIDTH
#  define CONFIG_SF57_WIFI_SDIO_WIDTH 4
#endif
#ifndef CONFIG_SF57_WIFI_SDIO_FREQ
#  define CONFIG_SF57_WIFI_SDIO_FREQ 48000000
#endif
#ifndef CONFIG_SF57_WIFI_SDIO_RX_BUFS
#  define CONFIG_SF57_WIFI_SDIO_RX_BUFS 64
#endif
#ifndef CONFIG_SF57_WIFI_SDIO_TX_AGGR
#  define CONFIG_SF57_WIFI_SDIO_TX_AGGR 24
#endif

uint16_t aicwf_get_runtime_chipid(void)
{
  aic_sdio_rx_buf_config(&sdio_dev, CONFIG_SF57_WIFI_SDIO_RX_BUFS);
  aic_sdio_tx_aggr_config(&sdio_dev, CONFIG_SF57_WIFI_SDIO_TX_AGGR);
  return PRODUCT_ID_AIC8800D80N;
}

int aicwf_sdio_drv_register(void)
{
  struct sf57_wifi_info_s info;
  unsigned int width = CONFIG_SF57_WIFI_SDIO_WIDTH == 1 ? 1u : 4u;
  uint32_t freq = (uint32_t)CONFIG_SF57_WIFI_SDIO_FREQ;
  uint8_t check = 0;
  int ret = sf57_wifi_probe();
  if (ret < 0) return ret;
  ret = sf57_wifi_get_info(&info);
  if (ret < 0) return ret;
  if (info.vendor != SDIO_VENDOR_ID_AIC8800D80N ||
      info.device != SDIO_DEVICE_ID_AIC8800D40LN)
    {
      return -ENODEV;
    }

  /* Switch from 1-bit 400 kHz enumeration clock to high-speed 4-bit bus
   * before firmware download and data path startup.
   */

  ret = sf57_wifi_set_bus(width, freq);
  if (ret == 0)
    {
      /* Sanity-check CMD52 at the new clock; fall back to 24 MHz if >24 MHz
       * has signal-integrity issues on a given board.
       */

      ret = sf57_wifi_readb(0, 0x00, &check);
      if (ret < 0 && freq > 24000000u)
        {
          syslog(LOG_WARNING,
                 "SF57 WiFi: %u-bit %lu Hz read check failed (%d), falling back to 24 MHz\n",
                 width, (unsigned long)freq, ret);
          ret = sf57_wifi_set_bus(width, 24000000u);
          if (ret == 0)
            {
              ret = sf57_wifi_readb(0, 0x00, &check);
            }
        }
    }

  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: SDIO bus speed switch failed (%d)\n", ret);
      return ret;
    }

  sf57_wifi_get_info(&info);
  syslog(LOG_INFO, "SF57 WiFi: SDIO bus %u-bit @ %lu Hz (rxbufs=%d txaggr=%d)\n",
         info.width, (unsigned long)info.clock,
         CONFIG_SF57_WIFI_SDIO_RX_BUFS, CONFIG_SF57_WIFI_SDIO_TX_AGGR);
  return 0;
}

void aicwf_sdio_claim_host(uint32_t func_num)
{
  (void)func_num;
}

void aicwf_sdio_release_host(uint32_t func_num)
{
  (void)func_num;
}

int aicwf_sdio_func_init(uint16_t chipid, struct aic_sdio_dev *dev)
{
  int ret;
  (void)chipid;

  ret = aic_enable_func1();
  if (ret == 0) ret = aic_set_block_size(dev->sdio_reg.fun1_blk_size_reg);
  if (ret == 0) ret = sf57_wifi_writeb(1,
                                       dev->sdio_reg.bytemode_enable_reg, 1);
  if (ret == 0) ret = sf57_wifi_writeb(1,
                                       dev->sdio_reg.intr_config_reg, 0x07);
  return ret;
}

int aicwf_sdiov3_func_init(uint16_t chipid, struct aic_sdio_dev *dev)
{
  int ret = aicwf_sdio_func_init(chipid, dev);
  if (ret == 0) ret = sf57_wifi_writeb(0, 0xf2, 0x7f);
  return ret;
}

void aicwf_sdio_release_func2(void)
{
}

/* The native driver/RT-Thread wrapper splits a bulk transfer into full
 * 512-byte block transfers followed by one byte-mode remainder: the AIC host
 * library requests lengths that are not block-aligned (RX aggregate reads in
 * particular).  The transfer DMA buffer is 4096 bytes, so at most eight blocks
 * can be issued per call.
 */

#define AIC_SDIO_MAX_BLK 64

static int aic_sdio_bulk(bool write, void *buffer, unsigned int address,
                         int count)
{
  uint8_t *next = buffer;
  int left = count;
  int ret;

  while (left > SDIOWIFI_FUNC_BLOCKSIZE)
    {
      int blocks = left / SDIOWIFI_FUNC_BLOCKSIZE;
      int length;

      if (blocks > AIC_SDIO_MAX_BLK)
        {
          blocks = AIC_SDIO_MAX_BLK;
        }

      length = blocks * SDIOWIFI_FUNC_BLOCKSIZE;
      ret = sf57_wifi_transfer(write, FUNC_1, address, false, next, length,
                               SDIOWIFI_FUNC_BLOCKSIZE);
      if (ret < 0)
        {
          return ret;
        }

      left -= length;
      next += length;
    }

  if (left > 0)
    {
      ret = sf57_wifi_transfer(write, FUNC_1, address, false, next, left, 0);
      if (ret < 0)
        {
          return ret;
        }
    }

  return 0;
}

void sf57_wifi_get_sdio_stats(FAR struct sf57_wifi_sdio_stats_s *stats,
                              bool reset)
{
  if (stats != NULL)
    {
      *stats = g_sdio_stats;
    }

  if (reset)
    {
      memset(&g_sdio_stats, 0, sizeof(g_sdio_stats));
    }
}

int aicwf_sdio_readsb(uint32_t function, void *destination,
                      unsigned int address, int count)
{
  int ret;
  if (function != FUNC_1 || destination == NULL || count <= 0)
    {
      return -EINVAL;
    }

  ret = aic_sdio_bulk(false, destination, address, count);
  if (ret == 0)
    {
      g_sdio_stats.rx_calls++;
      g_sdio_stats.rx_bytes += (uint32_t)count;
      if ((uint32_t)count > g_sdio_stats.rx_max_len)
        {
          g_sdio_stats.rx_max_len = (uint32_t)count;
        }
    }

  return ret;
}

int aicwf_sdio_writesb(uint32_t function, unsigned int address,
                       void *source, int count)
{
  int ret;
  if (function != FUNC_1 || source == NULL || count <= 0)
    {
      return -EINVAL;
    }

  ret = aic_sdio_bulk(true, source, address, count);
  if (ret == 0)
    {
      g_sdio_stats.tx_calls++;
      g_sdio_stats.tx_bytes += (uint32_t)count;
      if ((uint32_t)count > g_sdio_stats.tx_max_len)
        {
          g_sdio_stats.tx_max_len = (uint32_t)count;
        }
    }

  return ret;
}

int aicwf_sdio_writesb_msg(uint32_t function, unsigned int address,
                           void *source, int count)
{
  return aicwf_sdio_writesb(function, address, source, count);
}

bool aicwf_sdio_readb_cmd52(uint32_t address, uint8_t *value)
{
  return sf57_wifi_readb(FUNC_1, address, value) == 0;
}

bool aicwf_sdio_writeb_cmd52(uint32_t address, uint8_t value)
{
  return sf57_wifi_writeb(FUNC_1, address, value) == 0;
}

bool aicwf_sdio_readb_cmd52_func2(uint32_t address, uint8_t *value)
{
  (void)address;
  if (value) *value = 0;
  return false;
}

bool aicwf_sdio_writeb_cmd52_func2(uint32_t address, uint8_t value)
{
  (void)address;
  (void)value;
  return false;
}

int aicwf_sdio_enable_irq_after_fw_boot(void)
{
  return sf57_wifi_writeb(FUNC_1, sdio_dev.sdio_reg.intr_config_reg, 0x07);
}

bool aicwf_sdio_host_enable_isr(bool enable)
{
  return sf57_wifi_enable_irq(enable) == 0;
}

void aicwf_sdio_set_irq_handler(void (*handler)(void))
{
  g_aic_irq_handler = handler;
}

int aicwf_sdio_interrupt_init(void)
{
  aicwf_sdio_set_irq_handler(aic_rx_worker_wakeup);
  return sf57_wifi_attach_irq(aic_dat1_handler, NULL);
}

void aicwf_sdio_isr(uint8_t enable)
{
  sf57_wifi_enable_irq(enable != 0);
}

void aicwf_sdio_oob_fw_config(void)
{
}

void aicwf_sdio_oob_enable(void)
{
}

void aicwf_sdio_oob_disable(void)
{
}

