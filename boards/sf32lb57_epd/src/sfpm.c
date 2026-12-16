/* SPDX-License-Identifier: Apache-2.0 */
/* Timed sleeps use the normal NuttX watchdog queue. An explicit Hibernate
 * request instead powers off the entire system and reboots from ROM.
 */

#include <nuttx/config.h>
#include <nuttx/power/pm.h>
#include <arch/chip/sf32_pm.h>
#ifdef CONFIG_SF32_I2C
#  include <arch/chip/sf32_i2c.h>
#endif
#ifdef CONFIG_SF32_EPD_CALENDAR
#  include <nuttx/timers/rtc.h>
#  include <sys/ioctl.h>
#  include <fcntl.h>
#endif
#include <inttypes.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
#  include <nuttx/crc32.h>

/* This image reserves 1 MiB halfway through the 16 MiB chip. No external
 * heap, stacks, cache or DMA users. Never run this on a live framebuffer.
 */

#define FRAME_SIZE (1024u * 1024u)
#define FRAME_ADDR 0x60800000u

static uint32_t pixel_word(uint32_t i, uint32_t seed)
{
  return (i * 0x9e3779b9u) ^ (i >> 5) ^ seed;
}

static int frame_test(unsigned int ms)
{
  volatile uint32_t *fb = (volatile uint32_t *)FRAME_ADDR;
  uint32_t seed = (uint32_t)clock() ^ 0xa55a3cc3u;
  uint32_t before;
  uint32_t after;
  unsigned int i;
  int ret;

  if (!sf32_pm_psram_ready())
    {
      puts("PSRAM is not ready");
      return 1;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  for (i = 0; i < FRAME_SIZE / 4; i++)
    {
      fb[i] = pixel_word(i, seed);
    }

  __asm__ volatile ("dsb sy" ::: "memory");
  before = crc32((const uint8_t *)fb, FRAME_SIZE);
  for (i = 0; i < FRAME_SIZE / 4; i++)
    {
      if (fb[i] != pixel_word(i, seed))
        {
          printf("PSRAM initial mismatch word=%u expected=%08lx got=%08lx\n",
                 i, pixel_word(i, seed), fb[i]);
          pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
          return 1;
        }
    }

  printf("BEGIN frame ms=%u crc=%08lx seed=%08lx\n", ms, before, seed);
  fflush(stdout);
  usleep(20000);
  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  ret = sf32_pm_window(2);
  if (ret < 0)
    {
      return 1;
    }

  ret = usleep(ms * 1000);
  if (sf32_pm_window(0) < 0 || ret < 0 || !sf32_pm_psram_ready())
    {
      puts("Frame sleep failed");
      sf32_pm_report();
      return 1;
    }

  pm_stay(PM_IDLE_DOMAIN, PM_IDLE);
  after = crc32((const uint8_t *)fb, FRAME_SIZE);
  for (i = 0; i < FRAME_SIZE / 4; i++)
    {
      if (fb[i] != pixel_word(i, seed))
        {
          break;
        }
    }

  pm_relax(PM_IDLE_DOMAIN, PM_IDLE);
  printf("END frame words=%u crc=%08lx match=%d\n",
         i, after, before == after && i == FRAME_SIZE / 4);
  sf32_pm_report();
  return before != after || i != FRAME_SIZE / 4;
}
#endif

#ifdef CONFIG_SF32_EPD_HIBERNATE
struct veto_s
{
  struct pm_callback_s cb;
  unsigned int attempts;
  unsigned int restores;
};

static int refuse_sleep(struct pm_callback_s *cb, int domain,
                        enum pm_state_e state)
{
  struct veto_s *probe = (struct veto_s *)cb;

  if (state == PM_SLEEP)
    {
      probe->attempts++;
      return -EBUSY;
    }

  return OK;
}

static void count_restore(struct pm_callback_s *cb, int domain,
                          enum pm_state_e state)
{
  struct veto_s *probe = (struct veto_s *)cb;

  if (state == PM_RESTORE && probe->attempts != 0)
    {
      probe->restores++;
    }
}
#endif

#ifdef CONFIG_SF32_EPD_CALENDAR
/* UTC YYYYMMDDhhmmss. UTC is also what CLOCK_REALTIME is seeded from.
 * Do not silently normalize an impossible day (including Feb 29).
 */

static int rtc_parse(const char *arg, struct rtc_time *t)
{
  int pair[7];

  if (strlen(arg) != 14)
    {
      return -EINVAL;
    }

  for (unsigned int i = 0; i < 7; i++, arg += 2)
    {
      if (arg[0] < '0' || arg[0] > '9' || arg[1] < '0' || arg[1] > '9')
        {
          return -EINVAL;
        }

      pair[i] = 10 * (arg[0] - '0') + (arg[1] - '0');
    }

  memset(t, 0, sizeof(*t));
  t->tm_year = pair[0] * 100 + pair[1] - 1900;
  t->tm_mon = pair[2] - 1;
  t->tm_mday = pair[3];
  t->tm_hour = pair[4];
  t->tm_min = pair[5];
  t->tm_sec = pair[6];
  return sf32_calendar_valid(t) ? OK : -EINVAL;
}

static time_t rtc_epoch(const struct rtc_time *t)
{
  struct tm tm =
    {
      .tm_year = t->tm_year,
      .tm_mon = t->tm_mon,
      .tm_mday = t->tm_mday,
      .tm_hour = t->tm_hour,
      .tm_min = t->tm_min,
      .tm_sec = t->tm_sec
    };

  return timegm(&tm);
}

static int rtc_access(const struct rtc_time *set, struct rtc_time *t)
{
  int fd = open("/dev/rtc0", set ? O_RDWR : O_RDONLY);
  int ret = OK;

  if (fd < 0)
    {
      return -errno;
    }

  if ((set && ioctl(fd, RTC_SET_TIME, (unsigned long)set) < 0) ||
      ioctl(fd, RTC_RD_TIME, (unsigned long)t) < 0)
    {
      ret = -errno;
    }

  close(fd);
  return ret;
}

static int rtc_command(const char *arg)
{
  struct rtc_time t;
  struct rtc_time set;
  int ret = arg ? rtc_parse(arg, &set) : OK;

  if (ret == OK)
    {
      ret = rtc_access(arg ? &set : NULL, &t);
    }

  if (ret != OK)
    {
      printf("CAL rc=%d\n", ret);
      return 1;
    }

  printf("CAL rc=0 utc=%04d%02d%02d%02d%02d%02d wd=%d "
         "epoch=%ld system=%ld\n",
         t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
         t.tm_hour, t.tm_min, t.tm_sec, t.tm_wday,
         (long)rtc_epoch(&t), (long)time(NULL));
  return 0;
}

#ifdef CONFIG_SF32_EPD_HIBERNATE
static int hibernate_at(const char *arg, bool key)
{
  struct rtc_time goal;
  struct rtc_time now;
  time_t diff;
  int ret = rtc_parse(arg, &goal);

  if (ret == OK)
    {
      ret = rtc_access(NULL, &now);
    }

  if (ret == OK)
    {
      diff = rtc_epoch(&goal) - rtc_epoch(&now);
      if (diff < 1 || diff > SF32_HIBERNATE_MAX)
        {
          ret = -ERANGE;
        }
    }

  if (ret != OK)
    {
      return ret;
    }

  printf("BEGIN hibernate utc=%s reboot=1\n", arg);
  fflush(stdout);
  if (usleep(110000) < 0)
    {
      return -EINTR;
    }

  /* Re-read after draining the line. With whole-second WUT this is
   * intentionally a relative delay, not a calendar-alarm interrupt.
   */

  ret = rtc_access(NULL, &now);
  if (ret != OK)
    {
      return ret;
    }

  diff = rtc_epoch(&goal) - rtc_epoch(&now);
  if (diff < 1 || diff > SF32_HIBERNATE_MAX)
    {
      return -ERANGE;
    }

  return key ? sf32_pm_hibernate_key(diff) : sf32_pm_hibernate(diff);
}
#endif
#endif

int sfpm_main(int argc, char **argv)
{
  unsigned int mode;
  unsigned long ms;
  bool lock;
  bool nap;
  bool park;
  char *end;
  struct timespec before;
  struct timespec after;
  struct timespec wait;
  int rc;

#ifdef CONFIG_SF32_EPD_CALENDAR
  if ((argc == 2 || (argc == 4 && !strcmp(argv[2], "set"))) &&
      !strcmp(argv[1], "rtc"))
    {
      return rtc_command(argc == 4 ? argv[3] : NULL);
    }

#  ifdef CONFIG_SF32_EPD_HIBERNATE
  if ((argc == 4 || (argc == 5 && !strcmp(argv[4], "key"))) &&
      !strcmp(argv[1], "hibernate") && !strcmp(argv[2], "at"))
    {
      rc = hibernate_at(argv[3], argc == 5);
      printf("Hibernate rejected rc=%d\n", rc);
      return 1;
    }
#  endif
#endif

#ifdef CONFIG_SF32_I2C
  if (argc == 2 && !strcmp(argv[1], "sensor"))
    {
      uint8_t id = 0;
      uint8_t rev = 0;
      uint8_t ctrl = 0;
      rc = sf32_epd_i2c_read(0x19, 0x0f, &id);
      if (rc == OK)
        {
          rc = sf32_epd_i2c_read(0x19, 0x70, &rev);
        }

      if (rc == OK)
        {
          rc = sf32_epd_i2c_read(0x19, 0x20, &ctrl);
        }

      printf("I2C1 rc=%d id=%02x rev=%02x ctrl=%02x\n", rc, id, rev, ctrl);
      sf32_pm_report();
      return rc != OK;
    }
#endif

#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
  if (argc == 3 && !strcmp(argv[1], "frame"))
    {
      ms = strtoul(argv[2], &end, 10);
      if (*end || ms < 30 || ms > 300000)
        {
          goto usage;
        }

      return frame_test(ms);
    }
#endif

  if (argc == 1)
    {
      sf32_pm_report();
      return 0;
    }

  if (argc == 3 && !strcmp(argv[1], "auto") && !strcmp(argv[2], "key"))
    {
      rc = sf32_pm_auto_key();
      printf("AUTO key rc=%d (PA34 or UART BREAK)\n", rc);
      return rc != OK;
    }

#ifdef CONFIG_SF32_EPD_HIBERNATE
  if (argc == 2 && !strcmp(argv[1], "veto"))
    {
      struct pm_wakelock_s test;
      struct veto_s probe =
        {
          .cb = {.prepare = refuse_sleep, .notify = count_restore}
        };
      int driver;

      pm_wakelock_init(&test, "sfpm-test", PM_IDLE_DOMAIN, PM_IDLE);
      pm_wakelock_stay(&test);
      usleep(110000);
      rc = sf32_pm_hibernate_key(1);
      pm_wakelock_relax(&test);
      pm_wakelock_uninit(&test);
      if (pm_register(&probe.cb) < 0)
        {
          return 1;
        }

      driver = sf32_pm_hibernate_key(1);
      pm_unregister(&probe.cb);
      printf("VETO named rc=%d driver=%d attempts=%u restores=%u\n",
             rc, driver, probe.attempts, probe.restores);
      sf32_pm_report();
      return rc != -EBUSY || driver != -EBUSY || probe.attempts != 1 ||
             probe.restores == 0;
    }
#endif

  if (argc == 2 && (!strcmp(argv[1], "auto") ||
                    !strcmp(argv[1], "console")))
    {
      rc = sf32_pm_auto(!strcmp(argv[1], "auto"));
      sf32_pm_report();
      return rc != 0;
    }

#ifdef CONFIG_SF32_EPD_HIBERNATE
  if ((argc == 3 || (argc == 4 && !strcmp(argv[3], "key"))) &&
      !strcmp(argv[1], "hibernate"))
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

      rc = argc == 4 ? sf32_pm_hibernate_key(sec) : sf32_pm_hibernate(sec);
      printf("Hibernate rejected rc=%d\n", rc);
      return 1;
    }
#endif

  park = !strcmp(argv[1], "park");
  if (argc != 3 && !(park && argc == 2))
    {
      goto usage;
    }

  mode = !strcmp(argv[1], "deep") ? 2 : !strcmp(argv[1], "light") ? 1 : 0;
  nap = !strcmp(argv[1], "nap");
  lock = !strcmp(argv[1], "lock");
  ms = 0;
  if (argc == 3)
    {
      ms = strtoul(argv[2], &end, 10);
      if ((!mode && !nap && !park && !lock && strcmp(argv[1], "wait")) ||
          *end || ms < 1 || ms > 300000 || ((mode || nap || park) && ms < 30))
        {
          goto usage;
        }
    }

  wait.tv_sec = ms / 1000;
  wait.tv_nsec = (ms % 1000) * 1000000;
  printf("BEGIN %s ms=%lu\n", argv[1], ms);
  fflush(stdout);
  usleep(20000);
  if (lock || (!mode && !nap && !park))
    {
      pm_stay(PM_IDLE_DOMAIN, lock ? PM_NORMAL : PM_IDLE);
    }

  if (mode && sf32_pm_window(mode) != 0)
    {
      return 1;
    }

  clock_gettime(CLOCK_MONOTONIC, &before);
  rc = park ? sf32_pm_park(ms) :
       nap ? sf32_pm_nap(ms) : nanosleep(&wait, NULL);
  clock_gettime(CLOCK_MONOTONIC, &after);
  if (mode)
    {
      int status = sf32_pm_window(0);
      if (rc == 0)
        {
          rc = status;
        }
    }

  if (lock || (!mode && !nap && !park))
    {
      pm_relax(PM_IDLE_DOMAIN, lock ? PM_NORMAL : PM_IDLE);
    }

  printf("END %s rc=%d us=%" PRId64 "\n", argv[1], rc,
         (int64_t)(after.tv_sec - before.tv_sec) * 1000000LL +
         (after.tv_nsec - before.tv_nsec) / 1000L);
  sf32_pm_report();
  return rc != 0;

usage:
#ifdef CONFIG_SF32_EPD_CALENDAR
  puts("sfpm rtc [set YYYYMMDDhhmmss] UTC 2001..2037");
#  ifdef CONFIG_SF32_EPD_HIBERNATE
  puts("sfpm hibernate at YYYYMMDDhhmmss [key] (UTC, loses RAM)");
#  endif
#endif
#ifdef CONFIG_SF32_EPD_HIBERNATE
  printf("sfpm hibernate seconds [key] (1..%u, RTC reboot, loses RAM)\n",
         SF32_HIBERNATE_MAX);
#endif
#ifdef CONFIG_SF32_I2C
  puts("sfpm sensor (read U7 on I2C1)");
#endif
#ifdef CONFIG_SF32_EPD_PSRAM_KEEP
  puts("sfpm frame ms (30..300000, overwrites the reserved 1 MiB)");
#endif
  puts("sfpm [auto|console]");
  puts("sfpm auto key (allow untimed idle until PA34 or UART BREAK)");
#ifdef CONFIG_SF32_EPD_HIBERNATE
  puts("sfpm veto (test named lock and driver rejection of Hibernate)");
#endif
  puts("sfpm park [30..300000 ms] (PA34 or UART BREAK, no timeout if omitted)");
  puts("sfpm [wait|lock|light|deep|nap ms] (1..300000, light/deep/nap >=30)");
  return 1;
}
