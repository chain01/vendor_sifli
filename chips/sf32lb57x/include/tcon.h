/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_TCON_H
#define __SF57_TCON_H

#include <stdint.h>

/* Native landscape scan geometry for E0470A03. Each L8 index selects
 * one of four old/new pixel transitions in the F2_SWAP palette.
 */

#define SF57_TCON_COLS 1216u
#define SF57_TCON_ROWS 684u

int sf57_tcon_begin(const uint8_t *pixels);
void sf57_tcon_clean(const uint8_t *pixels);
int sf57_tcon_frame(uint8_t codes);
void sf57_tcon_end(void);

#endif
