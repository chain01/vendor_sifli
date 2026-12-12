/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aicwifi.h
 ****************************************************************************/

#ifndef __ARCH_ARM_SRC_SF32LB57X_SF57_AICWIFI_H
#define __ARCH_ARM_SRC_SF32LB57X_SF57_AICWIFI_H

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef CONFIG_SF57_WIFI_AIC
struct netdev_lowerhalf_s;
int sf57_aic_net_register(void);
int sf57_aicwifi_initialize(void);




int sf57_aic_load_mac(void);
void sf57_aicwifi_set_link(bool connected);
struct netdev_lowerhalf_s *sf57_aicwifi_netdev(void);
void sf57_aicwifi_rx_frame(const uint8_t *frame, uint16_t length);
#endif

#endif
