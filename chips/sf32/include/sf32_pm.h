/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __SF32_PM_H
#define __SF32_PM_H

#include <nuttx/config.h>
#include <stdint.h>
#include <stdbool.h>

int sf32_pm_prepare(void);
int sf32_pm_window(unsigned int mode);
int sf32_pm_auto(bool enable);
int sf32_pm_nap(unsigned int ms);
#ifdef CONFIG_SF32_EPD_HIBERNATE
#define SF32_HIBERNATE_MAX 262144u
int sf32_pm_hibernate(unsigned int seconds);
#endif
void sf32_pm_report(void);

#endif
