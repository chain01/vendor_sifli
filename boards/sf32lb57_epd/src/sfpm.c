/* SPDX-License-Identifier: Apache-2.0 */
/* Timed sleeps use the normal NuttX watchdog queue. An explicit Hibernate
 * request instead powers off the entire system and reboots from ROM.
 */

#include <nuttx/config.h>
#include <nuttx/power/pm.h>
#include <arch/chip/sf32_pm.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int sfpm_main(int argc, char **argv)
{
  unsigned int mode;
  unsigned long ms;
  bool lock;
  bool nap;
  char *end;
  struct timespec before;
  struct timespec after;
  struct timespec wait;
  int rc;

  if (argc == 1)
    {
      sf32_pm_report();
      return 0;
    }

  if (argc == 2 && (!strcmp(argv[1], "auto") ||
                    !strcmp(argv[1], "console")))
    {
      rc = sf32_pm_auto(!strcmp(argv[1], "auto"));
      sf32_pm_report();
      return rc != 0;
    }

  if (argc != 3)
    {
      goto usage;
    }

#ifdef CONFIG_SF32_EPD_HIBERNATE
  if (!strcmp(argv[1], "hibernate"))
    {
      unsigned long sec = strtoul(argv[2], &end, 10);
      if (argv[2][0] < '0' || argv[2][0] > '9' || *end ||
          sec < 1 || sec > SF32_HIBERNATE_MAX)
        {
          goto usage;
        }

      printf("BEGIN hibernate sec=%lu reboot=1\n", sec);
      fflush(stdout);

      /* Flush the console and respect the SDK's >=100 ms low interval
       * for HIBER_EN, already cleared in sf32_rtc_boot().
       */

      if (usleep(110000) < 0)
        {
          return 1;
        }

      rc = sf32_pm_hibernate(sec);
      printf("Hibernate rejected rc=%d\n", rc);
      return 1;
    }
#endif

  mode = !strcmp(argv[1], "deep") ? 2 : !strcmp(argv[1], "light") ? 1 : 0;
  nap = !strcmp(argv[1], "nap");
  lock = !strcmp(argv[1], "lock");
  ms = strtoul(argv[2], &end, 10);
  if ((!mode && !nap && !lock && strcmp(argv[1], "wait") != 0) ||
      *end || ms < 1 || ms > 300000 || ((mode || nap) && ms < 30))
    {
      goto usage;
    }

  wait.tv_sec = ms / 1000;
  wait.tv_nsec = (ms % 1000) * 1000000;
  printf("BEGIN %s ms=%lu\n", argv[1], ms);
  fflush(stdout);
  usleep(20000);
  if (lock || (!mode && !nap))
    {
      pm_stay(PM_IDLE_DOMAIN, lock ? PM_NORMAL : PM_IDLE);
    }

  if (mode && sf32_pm_window(mode) != 0)
    {
      return 1;
    }

  clock_gettime(CLOCK_MONOTONIC, &before);
  rc = nap ? sf32_pm_nap(ms) : nanosleep(&wait, NULL);
  clock_gettime(CLOCK_MONOTONIC, &after);
  if (mode)
    {
      int status = sf32_pm_window(0);
      if (rc == 0)
        {
          rc = status;
        }
    }

  if (lock || (!mode && !nap))
    {
      pm_relax(PM_IDLE_DOMAIN, lock ? PM_NORMAL : PM_IDLE);
    }

  printf("END %s rc=%d us=%ld\n", argv[1], rc,
         (long)(after.tv_sec - before.tv_sec) * 1000000L +
         (after.tv_nsec - before.tv_nsec) / 1000L);
  sf32_pm_report();
  return rc != 0;

usage:
#ifdef CONFIG_SF32_EPD_HIBERNATE
  printf("sfpm hibernate seconds (1..%u, RTC reboot, loses RAM)\n",
         SF32_HIBERNATE_MAX);
#endif
  puts("sfpm [auto|console]");
  puts("sfpm [wait|lock|light|deep|nap ms] (1..300000, light/deep/nap >=30)");
  return 1;
}
