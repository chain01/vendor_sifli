/* SPDX-License-Identifier: Apache-2.0 */
/* SF32LB57 HCPU AON and timer registers. Offsets from sf32lb57x
 * hpsys_aon.h, hpsys_rcc.h and cmsis/Include/lptim.h.
 */

#ifndef __SF32LB57_PM_H
#define __SF32LB57_PM_H

#include <stdint.h>
#include <stdbool.h>

#define HP_RCC             0x50000000u
#define HP_ENR1            (HP_RCC + 0x08)
#define HP_ENR2            (HP_RCC + 0x0c)
#define HP_ECR1            (HP_RCC + 0x18)
#define HP_ECR2            (HP_RCC + 0x1c)
#define HP_CSR             (HP_RCC + 0x20)
#define HP_CFGR            (HP_RCC + 0x24)
#define HP_DLL1            (HP_RCC + 0x2c)
#define HP_DLL2            (HP_RCC + 0x30)
#define HP_DWCFGR          (HP_RCC + 0x44)

#define HP_AON             0x500c0000u
#define HP_PMR             (HP_AON + 0x00)
#define HP_CR              (HP_AON + 0x04)
#define HP_ACR             (HP_AON + 0x08)
#define HP_WER             (HP_AON + 0x18)
#define HP_WSR             (HP_AON + 0x1c)
#define HP_WCR             (HP_AON + 0x20)
#define HP_ISSR            (HP_AON + 0x24)
#define HP_ANACR           (HP_AON + 0x28)
#define HP_GTIM            (HP_AON + 0x2c)
#define HP_GTIM_ENABLE     (1u << 31)
#define HP_WAKE_TIMER      (1u << 19)
#define HP_WAKE_CLEAR      (1u << 31)
#define HP_ACTIVE          (1u << 4)
#define LP_ACTIVE          (1u << 5)

#define LP_PMR             0x40040000u
#define LP_WER             0x40040018u
#define PMUC_CR            0x500ca000u
#define PMUC_LXT_CR        0x500ca020u

/* UM5701 3.4, SF32LB57X PMUC. Retain the SFBL's factory trim fields. */

#define PMUC_VRET          (PMUC_CR + 0x14u)
#define PMUC_VRET_MASK     (15u << 2)
#define PMUC_VRET_RUN      (1u << 2)
#define PMUC_BUCK2         (PMUC_CR + 0x30u)
#define PMUC_BUCK_AUTO     0x0fu
#define PMUC_BUCK_CNT      (0xfffu << 4)
#define PMUC_BUCK_L_MASK   (31u << 23)
#define PMUC_BUCK_MASK     (PMUC_BUCK_AUTO | PMUC_BUCK_CNT | PMUC_BUCK_L_MASK)
#define PMUC_BUCK_LOW      (PMUC_BUCK_AUTO | (0x777u << 4) | (6u << 23))
#define PMUC_HP_LDO        (PMUC_CR + 0x50u)
#define PMUC_LP_LDO        (PMUC_CR + 0x54u)
#define PMUC_LDO_DELAY     (63u << 10)
#define PMUC_PERI_LDO      (PMUC_CR + 0x60u)
#define PMUC_LDO18_EN      (1u << 0)
#define PMUC_LDO18_PD      (1u << 2)
#define PMUC_LDO18_RDY     (1u << 7)
#define PMUC_HXT3          (PMUC_CR + 0x74u)
#define PMUC_HXT_DELAY     (63u << 4)

#define HP_MPI1_GATE       (1u << 1)
#define MPI1_CR            0x50041000u
#define MPI1_SR            (MPI1_CR + 0x10u)
#define MPI1_EN            (1u << 0)
#define MPI1_BUSY          (1u << 31)

#define LP_TIMER           0x500c1000u
#define LP_ISR             (LP_TIMER + 0x00)
#define LP_ICR             (LP_TIMER + 0x04)
#define LP_IER             (LP_TIMER + 0x08)
#define LP_CFGR            (LP_TIMER + 0x0c)
#define LP_CR              (LP_TIMER + 0x10)
#define LP_ARR             (LP_TIMER + 0x18)
#define LP_CNT             (LP_TIMER + 0x1c)
#define LP_RESET           (1u << 3)
#define LP_ENABLE          (1u << 0)
#define LP_SINGLE          (1u << 1)
#define LP_OF              (1u << 1)
#define LP_OF_WAKE         (1u << 9)
#define LP_CLEAR           0x10fu
#define LP_MAX             0xff0000u

uint32_t sf32_pm_margin(uint32_t cycles, uint32_t hz);
bool sf32_alarm_active(void);
uint32_t sf32_timer_hz(void);
uint32_t sf32_timer_irqs(void);

#endif
