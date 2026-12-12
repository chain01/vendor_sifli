/* SPDX-License-Identifier: Apache-2.0 */
/* Pin-free timer diagnostics and explicit LCD J3 jumper checks. */

#include <nuttx/config.h>
#include <nuttx/mutex.h>
#include <nuttx/timers/timer.h>
#include <nuttx/timers/pwm.h>
#include <nuttx/timers/capture.h>
#include <nuttx/sensors/qencoder.h>
#include <arch/chip/sf57_timer.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *const names[] =
{
  "GPTIM1", "GPTIM2", "ATIM1", "ATIM2", "BTIM1", "BTIM2",
  "PWM1.1", "PWM1.2", "PWM1.3", "PWM1.4"
};

static uint64_t now_us(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int open_unit(const char *name, unsigned i)
{
  char path[24];
  snprintf(path, sizeof(path), "/dev/%s%u", name, i);
  int fd = open(path, O_RDWR);
  return fd < 0 ? -errno : fd;
}

static int check_counter(unsigned i)
{
  struct sf57_timer_status_s s;
  struct timer_status_s ts;
  bool armed = false;
  uint32_t previous = 0;
  int fd = open_unit("timer", i);
  if (fd < 0) return fd;
  int ret = -EBUSY;
  if (ioctl(fd, TCIOC_GETSTATUS, (unsigned long)&ts) < 0) goto error;
  if (ts.flags & (TCFLAGS_ACTIVE | TCFLAGS_HANDLER)) goto out;
  previous = ts.timeout;
  if (sf57_timer_testirq(i, true) < 0) goto out;
  armed = true;
  if (ioctl(fd, TCIOC_SETTIMEOUT, 2000) < 0) goto error;
  uint64_t start = now_us();
  if (ioctl(fd, TCIOC_START, 0) < 0) goto error;
  usleep(30000);
  sf57_timer_status(i, &s);
  unsigned elapsed = now_us() - start;
  ret = ioctl(fd, TCIOC_GETSTATUS, (unsigned long)&ts) < 0 ? -errno : 0;
  if (ioctl(fd, TCIOC_STOP, 0) < 0) ret = -errno;
  printf("%s hz=%lu elapsed_us=%u irq=%lu left=%lu\n", names[i],
         (unsigned long)s.hz, elapsed, (unsigned long)s.interrupts,
         (unsigned long)ts.timeleft);
  if (!ret && (!(ts.flags & TCFLAGS_ACTIVE) || ts.timeleft > 2000 ||
               s.interrupts < 3 || s.interrupts + 2 < elapsed / 2000 ||
               s.interrupts > elapsed / 2000 + 2)) ret = -EIO;
  goto out;
error:
  ret = -errno;
out:
  if (armed)
    {
      if (sf57_timer_testirq(i, false) < 0) ret = -EBUSY;
      if (ioctl(fd, TCIOC_SETTIMEOUT, previous) < 0) ret = -errno;
    }
  close(fd);
  return ret;
}

static int pwm_start_fd(int fd, unsigned hz, unsigned duty)
{
  struct pwm_info_s info = {0};
  info.frequency = hz;
  info.duty = duty * 65536 / 100;
  if (ioctl(fd, PWMIOC_SETCHARACTERISTICS, (unsigned long)&info) < 0 ||
      ioctl(fd, PWMIOC_START, 0) < 0) return -errno;
  return 0;
}

static int check_pwm(unsigned i)
{
  struct sf57_timer_status_s s;
  unsigned unit = i < 4 ? i : i + 2;
  int fd = open_unit("pwm", i);
  if (fd < 0) return fd;
  int ret = pwm_start_fd(fd, 1000, 25);
  if (ret == OK)
    {
      usleep(6000);
      sf57_timer_status(unit, &s);
      unsigned flags = i < 4 ? 3 : 0x101;
      printf("%s period=%lu compare=%lu status=%lx\n", names[unit],
             (unsigned long)s.period, (unsigned long)s.compare,
             (unsigned long)s.status);
      if (!s.period || s.compare * 4 != s.period ||
          (s.status & flags) != flags) ret = -EIO;
      if (ioctl(fd, PWMIOC_STOP, 0) < 0) ret = -errno;
    }
  close(fd);
  return ret;
}

static int check_cascade(unsigned master)
{
  unsigned slave = master ^ 1;
  struct sf57_timer_status_s edges;
  struct sf57_timer_status_s gate;
  int fd = open_unit("pwm", master);
  if (fd < 0) return fd;
  int ret = pwm_start_fd(fd, 1000, 25);
  if (ret < 0) goto out;

  uint64_t start = now_us();
  ret = sf57_timer_cascade(slave, 1);
  if (ret < 0) goto stop;
  usleep(30000);
  sf57_timer_status(slave, &edges);
  unsigned window = now_us() - start;

  start = now_us();
  ret = sf57_timer_cascade(slave, 2);
  if (ret < 0) goto release;
  usleep(30000);
  sf57_timer_status(slave, &gate);
  unsigned duration = now_us() - start;
  unsigned duty = duration ? (gate.count * 100 + duration / 2) / duration : 0;
  printf("%s -> %s ITR0 edges=%lu/%uus high=%lu/%uus duty=%u irq=%lu\n",
         names[master], names[slave], (unsigned long)edges.count, window,
         (unsigned long)gate.count, duration, duty,
         (unsigned long)gate.interrupts);
  if (window < 10000 || duration < 10000 || duration >= 200000 ||
      edges.count + 2 < window / 1000 || edges.count > window / 1000 + 2 ||
      duty < 23 || duty > 27 || gate.interrupts) ret = -EIO;
release:
  sf57_timer_cascade(slave, 0);
stop:
  if (ioctl(fd, PWMIOC_STOP, 0) < 0) ret = -errno;
out:
  close(fd);
  return ret;
}

static int check_encoder(unsigned i)
{
  int fd = open_unit("qe", i);
  if (fd < 0) return fd;
  int32_t pos = -1;
  int ret = OK;
  if (ioctl(fd, QEIOC_SETPOSMAX, 4095) < 0 ||
      ioctl(fd, QEIOC_RESET, 0) < 0 ||
      ioctl(fd, QEIOC_POSITION, (unsigned long)&pos) < 0) ret = -errno;
  else if (pos) ret = -EIO;
  printf("%s encoder reset=%ld (no input edges)\n", names[i], (long)pos);
  close(fd);
  return ret;
}

static int run(const char *name, int (*fn)(unsigned), unsigned count)
{
  int first = 0;
  for (unsigned i = 0; i < count; i++)
    {
      int ret = fn(i);
      if (ret < 0)
        {
          printf("%s%u error=%d\n", name, i, ret);
          if (!first) first = ret;
        }
    }
  return first;
}

#if defined(CONFIG_SF57_BOARD_DISPLAY) && !defined(CONFIG_SF57_BOARD_EPD)
/* LCD J3 32-31 (PA47 to PA48) and 36-33 (PA50 to PA49).
 * Never use this on EPD: those pins are dedicated to its TF slot.
 */

static int check_capture(unsigned master, unsigned slave,
                         unsigned hz, unsigned duty)
{
  unsigned index = master < 4 ? master : master - 2;
  int in = open_unit("cap", slave);
  if (in < 0) return in;
  int out = open_unit("pwm", index);
  uint64_t start = now_us();
  int ret = out < 0 ? out : pwm_start_fd(out, hz, duty);
  if (ret == OK)
    {
      struct cap_all_s p = {0};
      struct sf57_timer_status_s s;
      usleep(25000);
      unsigned expected = (now_us() - start) * hz / 1000000;
      if (ioctl(in, CAPIOC_ALL, (unsigned long)&p) < 0) ret = -errno;
      if (ret < 0) ioctl(in, CAPIOC_EDGES, (unsigned long)&p.edges);
      sf57_timer_status(slave, &s);
      printf("%s -> %s freq=%lu duty=%u edges=%lu irq=%lu SR=%lx flags=%lx CCR=%lu/%lu\n",
             names[master], names[slave], (unsigned long)p.freq, p.duty,
             (unsigned long)p.edges, (unsigned long)s.interrupts,
             (unsigned long)s.status, (unsigned long)s.flags,
             (unsigned long)s.captured, (unsigned long)s.compare);
      if (ret == OK && (p.freq < hz - hz / 100 || p.freq > hz + hz / 100 ||
                        p.duty < duty - 1 || p.duty > duty + 1 ||
                        p.edges < 5 || p.edges + 3 < expected ||
                        p.edges > expected + 3 || s.interrupts > p.edges + 3))
        ret = -EIO;
      if (ioctl(out, PWMIOC_STOP, 0) < 0) ret = -errno;
    }

  if (out >= 0) close(out);
  close(in);
  return ret;
}

static int step_encoder(struct sf57_timer_pads_s *pads, unsigned unit)
{
  static const unsigned path[] = {1, 3, 2, 0};
  int fd = open_unit("qe", unit);
  if (fd < 0) return fd;
  int ret = 0;
  int32_t position[2] = {0};
  usleep(2000);
  if (ioctl(fd, QEIOC_SETPOSMAX, 4095) < 0 || ioctl(fd, QEIOC_RESET, 0) < 0)
    {
      ret = -errno;
      goto out;
    }

  for (unsigned dir = 0; dir < 2; dir++)
    {
      for (unsigned step = 0; step < 32; step++)
        {
          unsigned state = path[step % 4];
          if (dir) state = ((state & 1) << 1) | (state >> 1);
          ret = sf57_timer_bias(pads, state);
          if (ret < 0) goto out;
          usleep(1000);
        }

      if (ioctl(fd, QEIOC_POSITION, (unsigned long)&position[dir]) < 0)
        {
          ret = -errno;
          goto out;
        }
    }

  printf("%s encoder 8 cycles forward=%ld reverse=%ld modulo=4096\n",
         names[unit], (long)position[0], (long)position[1]);
  if ((position[0] != 32 && position[0] != 4096 - 32) || position[1] != 0)
    ret = -EIO;
out:
  close(fd);
  return ret;
}

static int wired(bool quad)
{
  struct sf57_timer_pads_s pads = {.pins = {47, 48, 50, 49}};
  static const unsigned check[] = {0, 1, 3, 2, 0};
  int ret = sf57_timer_testpads(&pads, quad ? 4 : 2);
  if (ret < 0) return ret;
  for (unsigned i = 0; i < sizeof(check) / sizeof(check[0]); i++)
    {
      ret = sf57_timer_bias(&pads, check[i]);
      if (ret < 0)
        {
          puts("LCD J3 weak-pull check failed, no PWM enabled");
          goto out;
        }
    }

  /* Retain the same jumper direction for every pair. Each route
   * exercises a distinct PWM output. PA48 is always an input.
   */

  static const struct
  {
    unsigned master;
    unsigned hz;
    unsigned duty;
  } route[] =
    {
      {1, 1000, 25}, {0, 2000, 50}, {3, 500, 75}, {2, 1000, 25},
      {6, 2000, 75}, {7, 500, 25}, {8, 1000, 50}, {9, 2000, 25}
    };

  for (unsigned i = 0; i < (quad ? 4 : 8); i++)
    {
      unsigned slave = i % 4;
      unsigned master = route[i].master;
      ret = sf57_timer_setpins(slave, 48, quad ? 49 : -1);
      if (ret < 0) break;
      if (quad) ret = step_encoder(&pads, slave);
      else
        {
          ret = sf57_timer_setpins(master, 47, -1);
          if (ret == OK)
            {
              ret = check_capture(master, slave, route[i].hz, route[i].duty);
              if (sf57_timer_setpins(master, -1, -1) < 0) ret = -EBUSY;
            }
        }

      if (sf57_timer_setpins(slave, -1, -1) < 0) ret = -EBUSY;
      if (ret < 0) break;
    }
out:
  sf57_timer_restore(&pads);
  return ret;
}
#  define EXTRA_USAGE " | wire | quad"
#else
#  define EXTRA_USAGE ""
#endif

static int timer_command(int argc, char **argv)
{
  bool status = argc == 2 && !strcmp(argv[1], "status");
  bool external = false;
#if defined(CONFIG_SF57_BOARD_DISPLAY) && !defined(CONFIG_SF57_BOARD_EPD)
  external = argc == 2 && (!strcmp(argv[1], "wire") || !strcmp(argv[1], "quad"));
#endif
  if (argc != 2 || (!status && !external && strcmp(argv[1], "selftest")))
    {
      puts("timerctl status | selftest" EXTRA_USAGE);
      return 1;
    }

  for (unsigned i = 0; i < 10; i++)
    {
      struct sf57_timer_status_s s;
      if (sf57_timer_status(i, &s) < 0) return 1;
      if (status)
        printf("%s hz=%lu mode=%u count=%lu irq=%lu pins=%d,%d\n",
               names[i], (unsigned long)s.hz, s.mode, (unsigned long)s.count,
               (unsigned long)s.interrupts, s.ch1, s.ch2);
      else if (s.mode || s.ch1 >= 0 || s.ch2 >= 0)
        {
          printf("%s busy or pads assigned\n", names[i]);
          return 1;
        }
    }

  if (status) return 0;
#if defined(CONFIG_SF57_BOARD_DISPLAY) && !defined(CONFIG_SF57_BOARD_EPD)
  if (external)
    {
      int ret = wired(!strcmp(argv[1], "quad"));
      printf("timerctl %s %s ret=%d\n", argv[1], ret ? "FAIL" : "PASS", ret);
      return ret != OK;
    }
#endif
  int timers = run("timer", check_counter, 6);
  int pwm = run("pwm", check_pwm, 8);
  int cap = run("itr", check_cascade, 2);
  int qe = run("qe", check_encoder, 4);
  int fail = timers || pwm || cap || qe;
  printf("timerctl %s timer=%d pwm=%d itr=%d encoder=%d\n",
         fail ? "FAIL" : "PASS", timers, pwm, cap, qe);
  return fail;
}

int main(int argc, char **argv)
{
  static mutex_t lock = NXMUTEX_INITIALIZER;
  if (nxmutex_trylock(&lock) < 0)
    {
      puts("timerctl busy");
      return 1;
    }

  int ret = timer_command(argc, argv);
  nxmutex_unlock(&lock);
  return ret;
}
