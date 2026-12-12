/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_SRC_SF32LB57X_AUDIO_HW_H
#define __ARCH_ARM_SRC_SF32LB57X_AUDIO_HW_H

#include <stdint.h>

/* Configure with requests disabled. Enable only after the DMA ring is
 * armed. Disable requests before stopping DMA and shutting clocks down.
 */

int sf57_dac_prepare(unsigned int rate);
void sf57_dac_enable(void);
void sf57_dac_disable(void);
void sf57_dac_shutdown(void);
uintptr_t sf57_dac_fifo(void);
unsigned int sf57_dac_drq(void);

int sf57_pdm_prepare(unsigned int rate);
void sf57_pdm_enable(void);
void sf57_pdm_disable(void);
void sf57_pdm_shutdown(void);
uintptr_t sf57_pdm_fifo(void);
unsigned int sf57_pdm_drq(void);

#endif
