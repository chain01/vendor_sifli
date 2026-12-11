/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H
#define __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H

#include <nuttx/config.h>
#include <nuttx/compiler.h>
#include <stdbool.h>

/* AIC8800 host initialization and station control API. */
int sf57_aicwifi_initialize(void);
int sf57_wifi_sta_connect(FAR const char *ssid, FAR const char *password,
                          unsigned int timeout_ms);
int sf57_wifi_sta_disconnect(void);
int sf57_wifi_sta_scan(void);
bool sf57_wifi_sta_connected(void);

#endif /* __VENDOR_SIFLI_BOARDS_SF32LB57X_DRIVERS_WIRELESS_AIC8800_WIFI_H */
