/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aicwifi.c
 *
 * AIC8800D40LN U02C control and platform hooks for NuttX.
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <nuttx/arch.h>
#include <nuttx/net/netdev_lowerhalf.h>
#include <nuttx/signal.h>
#include <arch/chip/sdmmc2.h>
#include "aic8800_wifi.h"

#include "aic_cfg.h"
#include "aic_log.h"
#include "plat_port.h"
#include "wifi_api.h"
#include "wifi_def.h"
#include "wifi_if.h"
#include "netif_port.h"
#include "wifi_port.h"
#include "aic_wifi_priv.h"

#ifndef CONFIG_SF57_WIFI_LOG_LEVEL
#  define CONFIG_SF57_WIFI_LOG_LEVEL 2
#endif

static bool g_aic_initialized;
static unsigned int g_aic_log_level = CONFIG_SF57_WIFI_LOG_LEVEL;
static char g_aic_ssid[IW_ESSID_MAX_SIZE + 1];

extern int aicwf_net_init(void);
extern int aicwf_sdio_drv_register(void);
extern void aic_pwrctl_enable_set(uint8_t enable);
extern void wifi_driver_init(void);
extern uint8_t GetWiFiInitStat(void);
extern int wifi_switch_mode(AIC_WIFI_MODE mode);

int sf57_aic_net_register(void);

void arm_netinitialize(void)
{
#ifdef CONFIG_SF57_WIFI_AIC
  int ret = sf57_aic_net_register();
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF57 WiFi: netdev register failed %d\n", ret);
    }
#endif
}

static void sf57_aic_status_changed(aic_wifi_mac_status_e status)
{
  sf57_aicwifi_set_link(status == WIFI_STA_STATUS_CONNECTED);
}

int sf57_aicwifi_initialize(void)
{
  int ret;

  if (g_aic_initialized)
    {
      return 0;
    }

  ret = sf57_aic_net_register();
  if (ret < 0)
    {
      return ret;
    }

  ret = aicwf_net_init();
  if (ret < 0)
    {
      return ret;
    }

  ret = aicwf_sdio_drv_register();
  if (ret < 0)
    {
      return ret;
    }

  memset(&aicwf_wifi_dev, 0, sizeof(aicwf_wifi_dev));
  aicwf_wifi_dev.wifi_mode = WIFI_MODE_UNKNOWN;

  /* Keep the SDIO bus awake while bringing up the first native NuttX port. */
  aic_pwrctl_enable_set(0);
  wifi_driver_init();

  for (unsigned int attempt = 0; attempt < 6000; attempt++)
    {
      if (GetWiFiInitStat())
        {
          break;
        }

      nxsig_usleep(10000);
    }

  if (!GetWiFiInitStat())
    {
      syslog(LOG_ERR, "AIC8800 host initialization timed out\n");
      return -ETIMEDOUT;
    }

  ret = aic_wifi_init_mac();
  if (ret < 0)
    {
      return ret;
    }

  ret = sf57_aic_load_mac();
  if (ret < 0)
    {
      syslog(LOG_ERR, "AIC8800 invalid station MAC\n");
      return ret;
    }

  ret = wifi_switch_mode(WIFI_MODE_STA);
  if (ret < 0)
    {
      return ret;
    }
  aic_wifi_sta_status_cb_set(sf57_aic_status_changed);
  g_aic_initialized = true;
  syslog(LOG_INFO, "AIC8800 host initialized for STA\n");
  return 0;
}

int sf57_wifi_sta_connect(const char *ssid, const char *password,
                          unsigned int timeout_ms)
{
  return sf57_wifi_sta_connect_bssid(ssid, password, NULL, timeout_ms);
}

int sf57_wifi_sta_connect_bssid(const char *ssid, const char *password,
                                const uint8_t *bssid, unsigned int timeout_ms)
{
  int ret;
  char passphrase[64] = {0};

  if (ssid != NULL)
    {
      size_t length = strnlen(ssid, sizeof(g_aic_ssid));
      if (length == 0 || length >= sizeof(g_aic_ssid))
        {
          return -EINVAL;
        }

      memset(g_aic_ssid, 0, sizeof(g_aic_ssid));
      memcpy(g_aic_ssid, ssid, length);
    }

  if (password != NULL)
    {
      size_t length = strnlen(password, sizeof(passphrase));
      if (length >= sizeof(passphrase))
        {
          return -EINVAL;
        }

      memcpy(passphrase, password, length);
    }

  if (g_aic_ssid[0] == '\0')
    {
      memset(passphrase, 0, sizeof(passphrase));
      return -EINVAL;
    }

  ret = sf57_aicwifi_initialize();
  if (ret < 0)
    {
      memset(passphrase, 0, sizeof(passphrase));
      return ret;
    }

  if (timeout_ms == 0 || timeout_ms > 120000)
    {
      timeout_ms = 30000;
    }

  {
    uint8_t zero_bssid[6] = {0};
    aci_wifi_set_sta_connect_bssid(bssid != NULL ? (uint8_t *)bssid : zero_bssid);
  }

  aicwf_wifi_dev.wifi_mode = WIFI_MODE_STA;
  aic_wifi_mode_set(WIFI_MODE_STA);
  ret = aic_wifi_start_sta((uint8_t *)g_aic_ssid,
                           (uint8_t *)passphrase, timeout_ms);
  memset(passphrase, 0, sizeof(passphrase));
  if (ret == 0)
    {
      sf57_aicwifi_set_link(true);
    }

  return ret;
}

int sf57_wifi_sta_disconnect(void)
{
  int ret = aic_wifi_stop_sta();
  sf57_aicwifi_set_link(false);
  return ret;
}

int sf57_wifi_sta_scan(void)
{
  int ret = sf57_aicwifi_initialize();
  return ret < 0 ? ret : aic_wifi_scan();
}

bool sf57_aicwifi_ready(void)
{
  return g_aic_initialized;
}

bool sf57_wifi_sta_connected(void)
{
  return g_aic_initialized && aic_wifi_get_sta_status() != 0;
}

int sf57_wifi_get_sta_info(FAR struct sf57_wifi_sta_info_s *info)
{
  struct aic_connected_ap_info_t *ap;

  if (info == NULL)
    {
      return -EINVAL;
    }

  memset(info, 0, sizeof(*info));
  if (!sf57_wifi_sta_connected())
    {
      return -ENOTCONN;
    }

  ap = aic_wifi_get_sta_connected_ap_info();
  if (ap != NULL)
    {
      memcpy(info->ssid, ap->ssid, 32);
      info->ssid[32] = '\0';
      memcpy(info->bssid, ap->bssid, 6);
      info->freq_mhz = ap->freq;
      info->band = ap->band;
      info->width = ap->width;
      info->format = ap->format;
      info->max_rate_bps = ap->max_rate;
    }

  if (info->ssid[0] == '\0' && g_aic_ssid[0] != '\0')
    {
      strlcpy(info->ssid, g_aic_ssid, sizeof(info->ssid));
    }

  info->rssi = aic_wifi_ap_rssi_get();
  return 0;
}

void sf57_wifi_set_log_level(unsigned int level)
{
  if (level > DBG_SEV_IDX_VRB)
    {
      level = DBG_SEV_IDX_VRB;
    }

  g_aic_log_level = level;
}

unsigned int sf57_wifi_get_log_level(void)
{
  return g_aic_log_level;
}

void aicwf_platform_pwr_wifi_pin_init(void) { }
void aicwf_platform_pwr_wifi_pin_enable(void) { }
void aicwf_platform_pwr_wifi_pin_disable(void) { }
void aicwf_chip_reset(void) { }
int aicwf_bus_reset(void) { return sf57_wifi_probe(); }
void aicwf_bus_predeinit(void) { sf57_wifi_enable_irq(false); }
void aicwf_plat_gpio_trigger(uint8_t id, uint8_t value)
{
  (void)id;
  (void)value;
}
bool aicwf_platform_oob_gpio_reg(void (*callback)(void))
{
  (void)callback;
  return false;
}
void aicwf_platform_oob_gpio_unreg(void) { }
uint32_t aicwf_hal_IsInProduction_Mode(void) { return 0; }
void aicwf_hal_switchPP(uint8_t level) { (void)level; }
void aicwf_driver_unexcepted(unsigned int event)
{
  static unsigned int count;

  count++;
  if (count <= 4 || (count % 64) == 0)
    {
      syslog(LOG_WARNING, "AIC8800 host backpressure/error event %u (cnt=%u)\n",
             event, count);
    }

  /* Yield briefly so consumer tasks (fhost_rx / iperf) can drain RX pools
   * instead of allowing a high-priority producer loop to livelock.
   */

  nxsig_usleep(2000);
}
void aicwf_ATRESP(int handle, int type, int level, char *buffer)
{
  (void)handle;
  (void)type;
  (void)level;
  if (buffer) syslog(LOG_INFO, "AIC8800: %s\n", buffer);
}

int platform_test_module_severity(unsigned int module, unsigned int severity)
{
  (void)module;
  return (severity <= g_aic_log_level) ? 1 : 0;
}

int aicwf_log_printf(const char *format, ...)
{
  va_list args;
  va_start(args, format);
  int ret = vprintf(format, args);
  va_end(args);
  return ret;
}

uint32_t aicwf_dbg_snprintf(char *buffer, uint32_t size, const char *format, ...)
{
  va_list args;
  va_start(args, format);
  int ret = vsnprintf(buffer, size, format, args);
  va_end(args);
  return ret < 0 ? 0 : ret;
}

uint32_t aicwf_dbg_sprintf(char *buffer, const char *format, ...)
{
  va_list args;
  va_start(args, format);
  int ret = vsprintf(buffer, format, args);
  va_end(args);
  return ret < 0 ? 0 : ret;
}

void aicwf_dump_buffer(char *tag, uint8_t *data, uint32_t length)
{
  if (tag) printf("%s (%lu bytes)\n", tag, (unsigned long)length);
  for (uint32_t i = 0; i < length; i++) printf("%02x", data[i]);
  printf("\n");
}
