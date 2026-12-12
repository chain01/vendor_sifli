/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __ARCH_ARM_INCLUDE_SF32LB57X_TIMER_H
#define __ARCH_ARM_INCLUDE_SF32LB57X_TIMER_H

#include <nuttx/config.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef __ASSEMBLY__
#ifdef __cplusplus
extern "C"
{
#endif

int sf57_timer_initialize(void);
bool sf57_timer_pclk_busy(void);

/* Hardware units 0..5 are GPTIM1/2, ATIM1/2, BTIM1/2. Units 6..9
 * represent PWM1 CH1..4. Assign board-reserved pads while idle. Use
 * -1 to disconnect a channel. Only CH1 is used for PWM and capture.
 */

int sf57_timer_setpins(unsigned int unit, int ch1, int ch2);

#ifdef CONFIG_SF57_TIMER_DIAG
struct sf57_timer_status_s
{
  uint32_t hz;
  uint32_t count;
  uint32_t period;
  uint32_t compare;
  uint32_t status;
  uint32_t interrupts;
  uint32_t captured;
  uint32_t flags;
  uint8_t mode;
  int8_t ch1;
  int8_t ch2;
};

struct sf57_timer_pads_s
{
  uint8_t pins[4]; /* Output A, input A, output B, input B */
  uint32_t saved[4];
  unsigned count;
};

/* mode: 1 begin counting edges, 2 switch to gated time, 0 release */
int sf57_timer_cascade(unsigned unit, unsigned mode);
int sf57_timer_testpads(struct sf57_timer_pads_s *pads, unsigned count);
int sf57_timer_bias(struct sf57_timer_pads_s *pads, unsigned state);
void sf57_timer_restore(struct sf57_timer_pads_s *pads);
int sf57_timer_testirq(unsigned int unit, bool enable);
int sf57_timer_status(unsigned int unit, struct sf57_timer_status_s *status);
#endif

#ifdef __cplusplus
}
#endif
#endif
#endif
