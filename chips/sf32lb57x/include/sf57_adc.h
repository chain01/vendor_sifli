/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_ADC_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_ADC_H

#include <nuttx/config.h>
#include <stdbool.h>

#if defined(CONFIG_SF57_BOARD_INPUT) || defined(CONFIG_SF57_EPD_INPUT)
#  define SF57_ADC_KEYS 1
#endif

#ifdef CONFIG_SF57_GPADC
/* ANIOC_TRIGGER returns raw 12-bit readings in ascending channel order.
 * CH0..10 map to PA28..38. CH11 is the internal VBAT divider.
 * The conversion helper returns mV or negative errno. When no valid ATE
 * data was found, the result is only an estimate using SDK defaults.
 */

int sf57_adc_initialize(void);
int sf57_adc_raw_to_mv(unsigned int channel, unsigned int raw);
bool sf57_adc_calibrated(unsigned int channel);
#endif

#if defined(CONFIG_SF57_BLUETOOTH) && \
    (defined(CONFIG_SF57_GPADC) || defined(SF57_ADC_KEYS))
#  define SF57_ADC_SHARED_RF 1
int sf57_adc_rf_acquire(void);
void sf57_adc_rf_release(void);
#endif

#endif
