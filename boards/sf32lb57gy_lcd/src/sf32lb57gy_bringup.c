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

#include <nuttx/board.h>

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
