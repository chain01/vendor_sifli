/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/signal.h>
#include <stdbool.h>
#include <arch/board/board.h>
#include <arch/chip/peripherals.h>

/* DevKit-EPD V1.1 sheets 3, 6 and 11. U13 supplies both VDD and VDDIO.
 * U4 pin 12 is PWR_EN despite the WF_PDN net name.
 */

#define WF_PWR_EN      8u
#define WF_PDN         9u
#define HST_WAK_WF    10u
#define WF_WAK_HST    11u
#define WF_SD_D2      12u
#define WF_SD_D1      17u

/* Board startup only. Disconnect the SDIO pull-ups before removing power.
 * The host reconnects all six pads in sf57_wifi_probe() after ROM boot.
 */

int sf57_epd_wifi_power(bool on)
{
  int ret = sf57_pinmux_set_output(WF_PDN, false);
  if (ret == 0)
    {
      ret = sf57_pinmux_set_output(HST_WAK_WF, false);
    }

  if (ret == 0)
    {
      ret = sf57_pinmux_set_input(WF_WAK_HST);
    }

  for (unsigned pin = WF_SD_D2; ret == 0 && pin <= WF_SD_D1; pin++)
    {
      ret = sf57_pinmux_set_input(pin);
    }

  if (ret == 0)
    {
      ret = sf57_pinmux_set_output(WF_PWR_EN, false);
    }

  if (ret < 0 || !on)
    {
      return ret;
    }

  /* Allow a warm reset to discharge the rail, then hold PDN low for
   * 10 ms with VDD present and wait 200 ms for the AIC boot ROM.
   */

  ret = nxsig_usleep(10000);
  if (ret == 0)
    {
      ret = sf57_pinmux_set_output(WF_PWR_EN, true);
    }

  if (ret == 0)
    {
      ret = nxsig_usleep(10000);
    }

  if (ret == 0)
    {
      ret = sf57_pinmux_set_output(WF_PDN, true);
    }

  if (ret == 0)
    {
      ret = nxsig_usleep(200000);
    }

  if (ret < 0)
    {
      sf57_pinmux_set_output(WF_PDN, false);
      sf57_pinmux_set_output(WF_PWR_EN, false);
    }

  return ret;
}
