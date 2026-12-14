/* SPDX-License-Identifier: Apache-2.0 */
/* NSH test command. The calling task sleeps through the normal NuttX
 * watchdog queue. It never calls the chip sleep routine directly.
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
  puts("sfpm [auto|console]");
  puts("sfpm [wait|lock|light|deep|nap ms] (1..300000, light/deep/nap >=30)");
  return 1;
}
