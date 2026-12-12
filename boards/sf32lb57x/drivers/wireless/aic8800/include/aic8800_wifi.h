/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H
#define __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H

#include <nuttx/config.h>
#include <nuttx/compiler.h>
#include <stdbool.h>
#include <stdint.h>

struct sf57_wifi_sta_info_s
{
  char     ssid[33];
  uint8_t  bssid[6];
  uint16_t freq_mhz;
  uint8_t  band;      /* 0: 2.4 GHz, 1: 5 GHz */
  uint8_t  width;
  uint8_t  format;    /* 0: b/g, 1: n/ac, 2: ax */
  int8_t   rssi;
  uint32_t max_rate_bps;
};

/* AIC8800 host initialization and station control API. */
int  sf57_aicwifi_initialize(void);
struct sf57_wifi_sdio_stats_s
{
  uint32_t tx_calls;
  uint32_t rx_calls;
  uint64_t tx_bytes;
  uint64_t rx_bytes;
  uint32_t tx_max_len;
  uint32_t rx_max_len;
};

int  sf57_wifi_sta_connect(FAR const char *ssid, FAR const char *password,
                           unsigned int timeout_ms);
int  sf57_wifi_sta_connect_bssid(FAR const char *ssid,
                                 FAR const char *password,
                                 FAR const uint8_t *bssid,
                                 unsigned int timeout_ms);
void sf57_wifi_get_sdio_stats(FAR struct sf57_wifi_sdio_stats_s *stats,
                              bool reset);
int  sf57_wifi_sta_disconnect(void);
int  sf57_wifi_sta_scan(void);
bool sf57_aicwifi_ready(void);
bool sf57_wifi_sta_connected(void);
int  sf57_wifi_get_sta_info(FAR struct sf57_wifi_sta_info_s *info);
void sf57_wifi_set_log_level(unsigned int level);
unsigned int sf57_wifi_get_log_level(void);

#endif /* __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H */
