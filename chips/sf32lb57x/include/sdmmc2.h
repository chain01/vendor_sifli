/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __VENDOR_SIFLI_CHIPS_SF32LB57X_INCLUDE_SDMMC2_H
#define __VENDOR_SIFLI_CHIPS_SF32LB57X_INCLUDE_SDMMC2_H

#include <nuttx/config.h>
#include <nuttx/compiler.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Wi-Fi card/function identity discovered during SDIO enumeration. */
struct sf57_wifi_info_s
{
  uint32_t ocr;
  uint32_t cis;
  uint32_t clock;
  uint16_t rca;
  uint16_t vendor;
  uint16_t device;
  uint8_t functions;
  uint8_t width;
  bool ready;
};

/* Wi-Fi SDIO transport API (GPDMA + DAT1 interrupt).
 * The header keeps its original name for existing AIC port users.
 */
int sf57_wifi_probe(void);
int sf57_wifi_get_info(FAR struct sf57_wifi_info_s *info);
int sf57_wifi_readb(uint8_t function, uint32_t address, FAR uint8_t *value);
int sf57_wifi_writeb(uint8_t function, uint32_t address, uint8_t value);
int sf57_wifi_transfer(bool write, uint8_t function, uint32_t address,
                       bool increment, FAR uint8_t *buffer, size_t length,
                       unsigned int blocksize);
int sf57_wifi_set_bus(unsigned int width, uint32_t frequency);
int sf57_wifi_bus_test(void);

int sf57_wifi_attach_irq(CODE void (*handler)(FAR void *arg),
                         FAR void *arg);
int sf57_wifi_enable_irq(bool enable);

#endif /* __VENDOR_SIFLI_CHIPS_SF32LB57X_INCLUDE_SDMMC2_H */
