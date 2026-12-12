/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_LCDC_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_LCDC_H

#include <stdbool.h>
#include <stdint.h>

/* LCDC1 QSPI. The panel owner serializes complete command/window sequences.
 * Commands and up to four parameter bytes are sent most-significant first.
 * The pixel source and byte stride must be word aligned and DMA accessible.
 */

#define SF57_LCDC_MAX_STRIDE 0x7fffu

int sf57_lcdc_initialize(void);
void sf57_lcdc_set_single_data(bool single);
bool sf57_lcdc_is_single_data(void);
int sf57_lcdc_write(uint32_t command, uint32_t value, unsigned int bytes);
int sf57_lcdc_read(uint32_t command, unsigned int bytes, uint32_t *value);
int sf57_lcdc_blit(uint32_t command, const uint16_t *src, unsigned int width,
                   unsigned int height, unsigned int stride);
#endif
