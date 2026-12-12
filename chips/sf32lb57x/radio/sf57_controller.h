/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF57_CONTROLLER_H
#define __SF57_CONTROLLER_H
#include <stdint.h>
#define SF57_BT_TX_RING     0x2007fe00u
#define SF57_BT_TX_LP_ALIAS 0x2a07fe00u
#define SF57_BT_RX_RING     0x20413a00u
#define SF57_BT_RING_BYTES  512u
int sf57_radio_prepare(void);
void sf57_radio_release(void);
void sf57_radio_stop(void);
#endif
