/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the public NuttX device interfaces on both SF32LB57 boards. */

#include <nuttx/config.h>
#include <arch/chip/sf57_adc.h>
#include <nuttx/analog/adc.h>
#include <nuttx/analog/ioctl.h>
#include <nuttx/timers/rtc.h>
#include <nuttx/timers/watchdog.h>
#include <nuttx/uorb.h>

#include <sys/boardctl.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int adc_read_scan(int fd, bool verbose)
{
  struct adc_msg_s msg[12];
  int n = ioctl(fd, ANIOC_GET_NCHANNELS, 0);
  unsigned mask = CONFIG_SF57_GPADC_CHANMASK;
  ssize_t size;

  if (n < 0) return -errno;
  if (n < 1 || n > 12) return -ERANGE;
  if (ioctl(fd, ANIOC_TRIGGER, 0) < 0) return -errno;
  size = read(fd, msg, n * sizeof(*msg));
  if (size < 0) return -errno;
  if (size != n * sizeof(*msg)) return -EIO;
  for (int i = 0; i < n; i++)
    {
      unsigned ch = msg[i].am_channel;
      int raw = msg[i].am_data;

      if (!mask || ch != __builtin_ctz(mask)) return -EIO;
      mask &= mask - 1;
      int mv = sf57_adc_raw_to_mv(ch, raw);
      if (mv < 0) return mv;
      if (verbose)
        {
          printf("ADC ch=%u raw=%d mv=%d cal=%s\n", ch, raw, mv,
                 sf57_adc_calibrated(ch) ? "factory" : "nominal");
        }
    }

  return mask ? -EIO : 0;
}

static int sample(unsigned count, bool block, bool use_adc, bool use_tsen)
{
  struct sensor_temp t;
  uint64_t stamp = 0;
  int adc = -1;
  int tsen = -1;
  int ret = 0;

  if (use_adc)
    {
      adc = open("/dev/adc0", O_RDONLY | O_NONBLOCK);
      if (adc < 0) return -errno;
    }

  if (use_tsen)
    {
      tsen = open("/dev/uorb/sensor_temp0", O_RDONLY | (block ? 0 : O_NONBLOCK));
      if (tsen < 0)
        {
          ret = -errno;
          goto out;
        }
    }

  for (unsigned i = 0; i < count; i++)
    {
      bool show = i == 0 || i == count - 1;
      if (use_adc)
        {
          ret = adc_read_scan(adc, show);
          if (ret < 0) break;
        }

      if (use_tsen)
        {
          ssize_t n = read(tsen, &t, sizeof(t));
          if (n != sizeof(t))
            {
              ret = n < 0 ? -errno : -EIO;
              break;
            }

          if (!(t.temperature >= -40 && t.temperature <= 125) ||
              t.timestamp <= stamp)
            {
              ret = -ERANGE;
              break;
            }

          stamp = t.timestamp;
          if (show)
            {
              printf("TSEN die_mC=%ld\n", (long)(t.temperature * 1000));
            }
        }

      if (!block && i + 1 < count) usleep(10000);
    }

  if (!ret) printf("scans=%u mask=0x%x\n", count,
                   use_adc ? CONFIG_SF57_GPADC_CHANMASK : 0);

out:
  if (tsen >= 0) close(tsen);
  if (adc >= 0) close(adc);
  return ret;
}

static int test_watchdog(bool independent, bool expire)
{
  const char *path = independent ? CONFIG_WATCHDOG_DEVPATH : "/dev/watchdog1";
  struct watchdog_status_s orig;
  struct watchdog_status_s before;
  struct watchdog_status_s after;
  struct watchdog_status_s changed;
  struct watchdog_status_s end;
  int fd = open(path, O_RDWR);
  int ret = 0;

  if (fd < 0) return -errno;
  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&orig) < 0)
    {
      ret = -errno;
      goto out;
    }

  if (orig.flags & WDFLAGS_ACTIVE)
    {
      ret = -EBUSY;
      goto out;
    }

  if (ioctl(fd, WDIOC_SETTIMEOUT, 5000) < 0)
    {
      ret = -errno;
      goto out;
    }

  /* Never log or wait for console I/O while the watchdog is running. */

  if (expire)
    {
      /* Explicit destructive test only. If reset fails, disarm and
       * report an error. Do not rely on close() stopping the timer.
       */

      puts("IWDT expiry requested, expecting a board reset in 5000 ms");
      fflush(stdout);
      sync();
      if (ioctl(fd, WDIOC_START, 0) < 0)
        {
          ret = -errno;
        }
      else
        {
          sleep(7);
          ret = -ETIMEDOUT;
        }
    }
  else if (ioctl(fd, WDIOC_START, 0) < 0 || usleep(200000) < 0 ||
      ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&before) < 0 ||
      ioctl(fd, WDIOC_KEEPALIVE, 0) < 0 || usleep(5000) < 0 ||
      ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&after) < 0 ||
      ioctl(fd, WDIOC_SETTIMEOUT, 4000) < 0 || usleep(5000) < 0 ||
      ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&changed) < 0)
    {
      ret = -errno;
    }

  if (ioctl(fd, WDIOC_STOP, 0) < 0)
    {
      ret = -errno;
      if (ioctl(fd, WDIOC_STOP, 0) < 0) goto out;
    }

  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&end) < 0)
    {
      ret = -errno;
      goto out;
    }

  if ((end.flags & WDFLAGS_ACTIVE) || end.timeleft)
    {
      ret = -EIO;
      goto out;
    }

  if (ioctl(fd, WDIOC_SETTIMEOUT, orig.timeout) < 0) ret = -errno;
  if (ret < 0) goto out;
  printf("%s left_ms=%lu fed_ms=%lu changed_ms=%lu stopped=%lu flags=%lu\n",
         path, (unsigned long)before.timeleft, (unsigned long)after.timeleft,
         (unsigned long)changed.timeleft, (unsigned long)end.timeleft,
         (unsigned long)before.flags);
  if (!(before.flags & after.flags & changed.flags & WDFLAGS_ACTIVE) ||
      !!(before.flags & WDFLAGS_RESET) != independent ||
      before.timeout != 5000 || before.timeleft < 4500 ||
      before.timeleft > 4900 || after.timeleft <= before.timeleft ||
      after.timeleft > 5001 || changed.timeout != 4000 ||
      changed.timeleft < 3900 || changed.timeleft > 4001)
    {
      ret = -EIO;
    }

out:
  close(fd);
  return ret;
}

static int alarm_case(int fd, const sigset_t *set, bool absolute, bool cancel)
{
  struct rtc_setrelative_s rel = {0};
  struct rtc_setalarm_s abs = {0};
  struct rtc_rdalarm_s query = {0};
  struct timespec limit = {cancel ? 3 : 5, 0};
  struct timespec start;
  struct timespec end;
  struct tm tm;
  time_t target = 0;
  int ret;
  long elapsed;

  rel.event.sigev_notify = SIGEV_SIGNAL;
  rel.event.sigev_signo = SIGUSR1;
  rel.reltime = cancel ? 1 : 2;
  clock_gettime(CLOCK_MONOTONIC, &start);
  if (absolute)
    {
      abs.event = rel.event;
      if (ioctl(fd, RTC_RD_TIME, (unsigned long)&abs.time) < 0) return -errno;
      memcpy(&tm, &abs.time, sizeof(tm));
      target = timegm(&tm);
      if (target == (time_t)-1 || target > INT32_MAX - 3) return -ERANGE;
      target += 3;
      if (!gmtime_r(&target, &tm)) return -ERANGE;
      memcpy(&abs.time, &tm, sizeof(tm));
      ret = ioctl(fd, RTC_SET_ALARM, (unsigned long)&abs);
    }
  else
    {
      ret = ioctl(fd, RTC_SET_RELATIVE, (unsigned long)&rel);
    }

  if (ret < 0) return -errno;
  if (ioctl(fd, RTC_RD_ALARM, (unsigned long)&query) < 0) return -errno;
  if (!query.active) return -EIO;
  if (absolute)
    {
      memcpy(&tm, &query.time, sizeof(tm));
      if (timegm(&tm) != target) return -EIO;
    }

  if (cancel && ioctl(fd, RTC_CANCEL_ALARM, 0) < 0) return -errno;
  ret = sigtimedwait(set, NULL, &limit);
  if (cancel ? (ret >= 0 || errno != EAGAIN) : ret != SIGUSR1)
    {
      return ret < 0 ? -errno : -EIO;
    }

  clock_gettime(CLOCK_MONOTONIC, &end);
  elapsed = (end.tv_sec - start.tv_sec) * 1000L +
            (end.tv_nsec - start.tv_nsec) / 1000000L;
  if (ioctl(fd, RTC_RD_ALARM, (unsigned long)&query) < 0) return -errno;
  printf("RTC %s elapsed_ms=%ld active=%d\n",
         cancel ? "cancel" : absolute ? "absolute" : "relative",
         elapsed, query.active);
  return query.active || elapsed < 1800 || elapsed > 3600 ? -EIO : 0;
}

static int test_alarm(void)
{
  struct rtc_rdalarm_s query = {0};
  sigset_t set;
  sigset_t old;
  int fd = open("/dev/rtc0", O_RDWR);
  int ret;

  if (fd < 0) return -errno;
  ret = ioctl(fd, RTC_RD_ALARM, (unsigned long)&query);
  if (ret < 0 || query.active)
    {
      ret = ret < 0 ? -errno : -EBUSY;
      goto out;
    }

  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  if (sigprocmask(SIG_BLOCK, &set, &old) < 0)
    {
      ret = -errno;
      goto out;
    }

  ret = alarm_case(fd, &set, false, true);
  if (!ret) ret = alarm_case(fd, &set, false, false);
  if (!ret) ret = alarm_case(fd, &set, true, false);
  if (ret < 0) ioctl(fd, RTC_CANCEL_ALARM, 0);
  sigprocmask(SIG_SETMASK, &old, NULL);
out:
  close(fd);
  return ret;
}

int main(int argc, char *argv[])
{
  int ret;

#ifdef CONFIG_BOARDCTL_RESET_CAUSE
  if (argc == 2 && !strcmp(argv[1], "reason"))
    {
      struct boardioc_reset_cause_s cause;
      ret = boardctl(BOARDIOC_RESET_CAUSE, (uintptr_t)&cause);
      if (ret < 0)
        {
          ret = -errno;
        }
      else
        {
          printf("reset cause=%d iwdt=%d flags=0x%08lx\n", cause.cause,
                 cause.cause == BOARDIOC_RESETCAUSE_SYS_RWDT,
                 (unsigned long)cause.flag);
        }
    }
  else if (argc == 3 && !strcmp(argv[1], "iwdt") &&
           !strcmp(argv[2], "--reset-board"))
    {
      ret = test_watchdog(true, true);
    }
  else
#endif
  if (argc == 2 && !strcmp(argv[1], "alarm"))
    {
      ret = test_alarm();
    }
  else if (argc == 2 && (!strcmp(argv[1], "wdt1") || !strcmp(argv[1], "iwdt")))
    {
      ret = test_watchdog(!strcmp(argv[1], "iwdt"), false);
    }
  else if (argc == 2 && !strcmp(argv[1], "blocking"))
    {
      ret = sample(2, true, false, true);
    }
  else if ((argc == 2 || argc == 3) &&
           (!strcmp(argv[1], "sample") || !strcmp(argv[1], "adc") ||
            !strcmp(argv[1], "temp")))
    {
      char *end = NULL;
      long n = argc == 3 ? strtol(argv[2], &end, 10) : 1;
      if (n < 1 || n > 1000 || (end && *end)) return EXIT_FAILURE;
      ret = sample(n, false, strcmp(argv[1], "temp") != 0,
                   strcmp(argv[1], "adc") != 0);
    }
  else
    {
      puts("socctl adc|temp|sample [1..1000] | blocking | alarm | wdt1 | "
           "iwdt | reason");
      return EXIT_FAILURE;
    }

  printf("socctl %s %s ret=%d\n", argv[1], ret ? "FAIL" : "PASS", ret);
  return ret ? EXIT_FAILURE : EXIT_SUCCESS;
}
