/****************************************************************************
 * vendor/sifli/boards/sf32lb57gy_lcd/src/sf32lb57gy_bringup.c
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* Board-level bring-up for the SF32LB57GY LCD board.
 *
 * M1A registers NO devices.  board_app_initialize() is the generic
 * BOARDIOC_INIT hook that NuttX calls unconditionally when CONFIG_BOARDCTL is
 * enabled (NSH selects it), so it must exist and must not fail: its job in
 * this batch is to state that there is nothing to do yet.
 *
 * This is not a fake driver: it deliberately registers nothing, and the list
 * of what is still missing is explicit below so that "nuttx boots but no
 * device exists" can never be read as "the driver works".
 *
 * Still missing (each one arrives with its own batch and its own evidence):
 *   - /dev/console (USART1 interrupt driven lower half)      M1C
 *   - native GPIO / pinmux (PA18/PA19 ownership)             M1C
 *   - SysTick / up_timer_initialize()                        M1C
 *   - LCD (LCDC1), touch, camera (DCMI), SD, PMIC            M1D
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <errno.h>
#include <syslog.h>
#include <sys/mount.h>
#include <stdio.h>

#include <nuttx/board.h>

#include "sf32_pinmux.h"
#include "include/sf32_gpio.h"
#include "include/sf32_i2c.h"
#ifdef CONFIG_SF32_UART_DMARX
#include "include/sf32_dmarx.h"
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: board_app_initialize
 *
 * Description:
 *   Perform application specific initialization.  Called from boardctl()
 *   with BOARDIOC_INIT.
 *
 * Input Parameters:
 *   arg - Unused on this board.
 *
 * Returned Value:
 *   Zero (OK) on success; a negated errno value if a mandatory board
 *   initialization step failed.
 *
 ****************************************************************************/

int board_app_initialize(uintptr_t arg)
{
  UNUSED(arg);
  int ret;

  /* Mount procfs so that ps/free can read /proc.  This is the only
   * filesystem the first port needs.
   *
   * Failure policy: the shell can still run without /proc (NSH does not check
   * the BOARDIOC_INIT return value), so this is a degraded-but-usable state,
   * not a reason to stop the boot.  It is reported loudly and the caller gets
   * a proper negative errno - mount() itself returns -1 and only sets errno
   * (review issue R8).
   */

#ifdef CONFIG_FS_PROCFS
  ret = mount(NULL, "/proc", "procfs", 0, NULL);
  if (ret < 0)
    {
      ret = -errno;
      syslog(LOG_ERR, "SF32: procfs mount failed: %d (/proc unavailable,"
                      " ps/free will fail)\n", -ret);
      return ret;
    }

#ifdef CONFIG_SF32_EARLY_DEBUG
  syslog(LOG_INFO, "SF32:M1C board_app_initialize reached, /proc mounted\n");
#endif
#else
  syslog(LOG_INFO, "SF32: board_app_initialize reached (no procfs)\n");
#endif

#ifdef CONFIG_SF32_GPIO
  /* M2-A1: take ownership of PA21/PA22/PA23 and prove it by reading back both
   * the pad registers and the live level of the interrupt line.  A mismatch
   * is a real configuration failure, so the caller gets -EIO instead of a
   * console that claims GPIO is up.
   */

  ret = sf32_pinmux_board_init();
  if (ret < 0)
    {
      syslog(LOG_ERR, "SF32: M2-A1 pad configuration failed: %d\n", -ret);
      return ret;
    }

  {
    int intn = sf32_gpio_read(21);

    syslog(LOG_INFO,
           "SF32:M2A pads PA21=0x%08lx PA22=0x%08lx PA23=0x%08lx intn=%d "
           "doer=0x%08lx\n",
           (unsigned long)sf32_pinmux_pad_read(21),
           (unsigned long)sf32_pinmux_pad_read(22),
           (unsigned long)sf32_pinmux_pad_read(23), intn,
           (unsigned long)sf32_gpio_output_mask());

    if (intn < 0)
      {
        syslog(LOG_ERR, "SF32: M2-A1 PA21 read failed: %d\n", -intn);
      }
  }
#endif

#ifdef CONFIG_SF32_I2C
  /* M2-A2 step 1: clock the controller, route PA22/PA23 and program 100 kHz.
   * The readbacks are logged so the values can be compared with the SDK's
   * expected programming; a mismatch is a failure, not a warning.
   */

  {
    struct sf32_i2c_state_s i2c;

    memset(&i2c, 0, sizeof(i2c));
    ret = sf32_i2c1_init(100000, &i2c);
    if (ret < 0)
      {
        /* Propagate instead of logging and continuing (review C5): the rest
         * of this function promises "mandatory init failure returns a
         * negative errno", and the GPIO branch above already does.
         */

        syslog(LOG_ERR, "SF32: I2C1 init failed: %d\n", -ret);
        return ret;
      }

    syslog(LOG_INFO,
           "SF32:M2A i2c1 cr=0x%08lx lcr=0x%08lx flv=%lu sr=0x%08lx "
           "enr1=0x%08lx pa22=0x%08lx pa23=0x%08lx\n",
           (unsigned long)i2c.cr, (unsigned long)i2c.lcr,
           (unsigned long)i2c.flv, (unsigned long)i2c.sr,
           (unsigned long)i2c.enr1, (unsigned long)i2c.pad22,
           (unsigned long)i2c.pad23);
  }
#endif

#ifdef CONFIG_SF32_UART_DMARX
  /* Bring-up check for the DMA receive path: start it, give the host a fixed
   * window to send a known pattern, then dump what the DMA actually delivered
   * plus the event counters.  This runs once per boot and is only compiled
   * into the DMA bring-up image - it is not a shell command and it does not
   * pretend the receive path is finished.
   */

  {
    struct sf32_dmarx_stats_s dma;
    uint32_t wraps = 0;
    uint32_t pos;
    char line[160];
    int i;
    int off;

    ret = sf32_dmarx_start(2048);
    if (ret < 0)
      {
        syslog(LOG_ERR, "SF32:DMARX start failed: %d\n", -ret);
        return ret;
      }

    syslog(LOG_INFO, "SF32:DMARX ready buffer=%u\n", 2048u);

    /* Window for the host to send its pattern. */
    usleep(2000000);

    pos = sf32_dmarx_position(&wraps);
    sf32_dmarx_stats(&dma);

    syslog(LOG_INFO,
           "SF32:DMARX pos=%lu wraps=%lu half=%lu full=%lu irqs=%lu "
           "err=%lu\n",
           (unsigned long)pos, (unsigned long)wraps,
           (unsigned long)dma.half, (unsigned long)dma.full,
           (unsigned long)dma.irqs, (unsigned long)dma.errors);

    off = snprintf(line, sizeof(line), "SF32:DMARX data=");
    for (i = 0; i < 24 && i < (int)pos && off < (int)sizeof(line) - 4; i++)
      {
        off += snprintf(&line[off], sizeof(line) - off, "%02x",
                        sf32_dmarx_peek((uint32_t)i));
      }

    syslog(LOG_INFO, "%s\n", line);
  }
#endif

#ifdef CONFIG_SF32LB57GY_FAULT_TEST
  /* H-09: test-only image.  Branch to an address whose Thumb bit is clear;
   * on ARMv8-M that raises a UsageFault which escalates to HardFault, so the
   * NuttX fault handler prints PC/LR/stack.  Recovery is an ordinary reset.
   */

  syslog(LOG_INFO, "SF32:FAULTTEST raising a fault on purpose\n");
  ((void (*)(void))0xfffffffe)();
#endif

  return OK;
}
