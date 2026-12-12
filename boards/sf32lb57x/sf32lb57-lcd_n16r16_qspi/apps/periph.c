/* SPDX-License-Identifier: Apache-2.0 */
#include <arch/chip/perf.h>
#include <arch/chip/peripherals.h>
#ifdef CONFIG_SF57_WIFI
#  include <arch/chip/wifi.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <nuttx/arch.h>
#include <nuttx/cache.h>
#include <nuttx/clock.h>
#include <nuttx/config.h>
#include <nuttx/crypto/crypto.h>
#include <nuttx/dma/dma.h>
#include <nuttx/fs/ioctl.h>
#include <nuttx/i2c/i2c_master.h>
#include <nuttx/ioexpander/gpio.h>
#include <nuttx/semaphore.h>
#include <nuttx/serial/serial.h>
#include <nuttx/spi/spi_transfer.h>
#include <nuttx/timers/watchdog.h>
#ifdef CONFIG_SF57_ONESHOT
#  include <nuttx/timers/oneshot.h>
#endif
#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
#  include <nuttx/timers/rtc.h>
#endif
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <arch/board/board.h>
#define AW_ADDR SF57_AW9523_ADDR
#define LED_MASK 0x0e

static int i2c_op(int fd, struct i2c_msg_s *m, unsigned n) {
  struct i2c_transfer_s x = {.msgv = m, .msgc = n};
  return ioctl(fd, I2CIOC_TRANSFER, (unsigned long)(uintptr_t)&x) < 0 ? -errno
                                                                      : 0;
}

static int aw_read(int fd, uint32_t hz, uint8_t reg, uint8_t *data,
                   size_t len) {
  struct i2c_msg_s m[] = {{.frequency = hz,
                           .addr = AW_ADDR,
                           .flags = I2C_M_NOSTOP,
                           .buffer = &reg,
                           .length = 1},
                          {.frequency = hz,
                           .addr = AW_ADDR,
                           .flags = I2C_M_READ,
                           .buffer = data,
                           .length = len}};
  return i2c_op(fd, m, 2);
}

static int aw_write(int fd, uint8_t reg, uint8_t value) {
  uint8_t bytes[] = {reg, value};
  struct i2c_msg_s m = {
      .frequency = 100000, .addr = AW_ADDR, .buffer = bytes, .length = 2};
  return i2c_op(fd, &m, 1);
}

static int check_i2c(int fd) {
  static const unsigned rates[] = {100000, 400000};
  for (unsigned r = 0; r < 2; r++) {
    for (unsigned i = 0; i < 32; i++) {
      uint8_t id = 0;
      int ret = aw_read(fd, rates[r], 0x10, &id, 1);
      if (ret < 0 || id != 0x23) {
        printf("AW9523B rate=%u read=%d id=%02x\n", rates[r], ret, id);
        return ret < 0 ? ret : -ENODEV;
      }
    }
    printf("I2C1 %u Hz repeated START, AW9523B 0x59 id=23 32/32\n", rates[r]);
  }

  uint8_t id;
  struct i2c_msg_s missing = {.frequency = 100000, .addr = 0x58, .length = 0};
  int ret = i2c_op(fd, &missing, 1);
  if (ret != -ENXIO) {
    printf("address 0x58 returned %d\n", ret);
    return -EIO;
  }
  ret = aw_read(fd, 100000, 0x10, &id, 1);
  if (ret == 0 && id != 0x23)
    ret = -EIO;
  printf("address 0x58 NACK, next read 0x59=%02x status=%d\n",
         ret == 0 ? id : 0, ret);
  return ret;
}

/* Only alter the three LED bits. In particular P1[7:4] controls resets,
 * radio power and wakeup. Preserve their values on every write. */
static int aw_bits(int fd, uint8_t reg, uint8_t val) {
  uint8_t orig, readback;
  int ret = aw_read(fd, 100000, reg, &orig, 1);
  if (ret < 0)
    return ret;
  val = (orig & ~LED_MASK) | (val & LED_MASK);
  if (val != orig) {
    ret = aw_write(fd, reg, val);
    if (ret < 0)
      return ret;
  }
  ret = aw_read(fd, 100000, reg, &readback, 1);
  return ret < 0 ? ret : (readback == val ? 0 : -EIO);
}

static int leds(int fd) {
  const uint8_t regs[] = {3, 0x13, 5};
  uint8_t saved[3];
  uint8_t id;
  int ret = aw_read(fd, 100000, 0x10, &id, 1);
  if (ret < 0 || id != 0x23)
    return ret < 0 ? ret : -ENODEV;
  for (unsigned i = 0; i < 3; i++) {
    ret = aw_read(fd, 100000, regs[i], &saved[i], 1);
    if (ret < 0)
      return ret;
  }
  ret = aw_bits(fd, 3, LED_MASK);
  if (!ret)
    ret = aw_bits(fd, 0x13, LED_MASK);
  if (!ret)
    ret = aw_bits(fd, 5, 0);
  for (unsigned j = 0; j < 3 && !ret; j++)
    for (unsigned i = 0; i < 3 && !ret; i++) {
      ret = aw_bits(fd, 3, LED_MASK ^ (2u << i));
      if (!ret) {
        printf("AW9523B LED %s\n", i == 0 ? "red" : i == 1 ? "green" : "blue");
        usleep(900000);
      }
    }
  for (int i = 2; i >= 0; i--) {
    int restore = aw_bits(fd, regs[i], saved[i]);
    if (!ret)
      ret = restore;
  }
  return ret;
}

static int get_level(int fd, bool *level) {
  return ioctl(fd, GPIOC_READ, (unsigned long)(uintptr_t)level) < 0 ? -errno
                                                                    : 0;
}

static int edge(int fd, int ms, bool *level) {
  struct pollfd pfd = {.fd = fd, .events = POLLIN};
  int n = poll(&pfd, 1, ms);
  if (n <= 0)
    return n ? -errno : -ETIMEDOUT;
  if (!(pfd.revents & POLLIN))
    return -EIO;
  return get_level(fd, level);
}

static int check_gpio(bool key) {
  int fd = open(key ? "/dev/gpio34" : "/dev/gpio42", O_RDONLY);
  if (fd < 0) {
    puts(key ? "GPIO key pin is reserved for analog ADC input"
             : "GPIO loopback is assigned to USART1 RTS/CTS");
    return -ENOTSUP;
  }
  int output = -1;
  bool level = false, old = false;
  bool restore_output = false, registered = false;
  int ret = 0;
  if (!key) {
    output = open("/dev/gpio41", O_RDWR);
    if (output < 0) {
      ret = -errno;
      goto out;
    }
    ret = get_level(output, &old);
    if (ret < 0)
      goto out;
    restore_output = true;
    if (ioctl(output, GPIOC_WRITE, 0ul) < 0) {
      ret = -errno;
      goto out;
    }
    usleep(300);
  }
  ret = get_level(fd, &level);
  if (ret < 0)
    goto out;
  if (ioctl(fd, GPIOC_REGISTER, 0ul) < 0) {
    ret = -errno;
    goto out;
  }
  registered = true;
  if (key) {
    bool initial = level;
    printf("KEY1 PA34 armed, initial=%u\n", initial);
    for (unsigned i = 0; i < 2 && ret == 0; i++) {
      ret = edge(fd, 120000, &level);
      if (!ret) {
        printf("KEY1 PA34 hardware edge level=%u\n", level);
        if (level != (i == 0 ? !initial : initial))
          ret = -EIO;
        usleep(50000);
        bool stable;
        if (!ret)
          ret = get_level(fd, &stable);
        if (!ret && stable != level)
          ret = -EAGAIN;
      }
    }
  } else {
    for (unsigned i = 0; i < 32 && ret == 0; i++) {
      bool expected = !(i & 1u);
      if (ioctl(output, GPIOC_WRITE, (unsigned long)expected) < 0) {
        ret = -errno;
        break;
      }
      bool latched;
      ret = get_level(output, &latched);
      if (ret == 0 && latched != expected)
        ret = -EIO;
      if (ret == 0)
        ret = edge(fd, 150, &level);
      if (!ret && level != expected)
        ret = -EIO;
      if (ret < 0)
        printf("GPIO edge %u expected=%u sampled=%u status=%d\n", i, expected,
               level, ret);
    }
    if (!ret)
      puts("GPIO PA41 -> PA42 16 rising + 16 falling IRQs, all levels matched");
  }
out:
  if (registered)
    ioctl(fd, GPIOC_UNREGISTER, 0ul);
  if (restore_output)
    ioctl(output, GPIOC_WRITE, (unsigned long)old);
  if (output >= 0)
    close(output);
  close(fd);
  return ret;
}

static int check_spi(bool internal) {
  const unsigned rates[] = {1000000, 6000000, 12000000};
  enum { COUNT = 64 };
  uint16_t tx[COUNT], rx[COUNT];
  int fd = -1, ret = 0;
  if (!internal && (fd = open("/dev/spi2", O_RDWR)) < 0)
    return -errno;
  if (!internal) {
    uint8_t dummy = 0;
    struct spi_trans_s x = {.nwords = 1, .txbuffer = &dummy, .deselect = true};
    struct spi_sequence_s seq = {.dev = SPIDEV_NONE(1),
                                 .nbits = 8,
                                 .frequency = rates[0],
                                 .ntrans = 1,
                                 .trans = &x};
    if (ioctl(fd, SPIIOC_TRANSFER, (unsigned long)(uintptr_t)&seq) >= 0 ||
        errno != ENODEV)
      ret = -EIO;
    else
      puts("SPI2 unregistered CS1 rejected with ENODEV");
  }
  for (unsigned r = 0; r < 3 && !ret; r++)
    for (unsigned m = 0; m < 4 && !ret; m++)
      for (unsigned bits = 8; bits <= 16 && !ret; bits += 8) {
        uint32_t rnd = 0x23af247du ^ (m << 20) ^ (r << 16) ^ bits;
        size_t bytes = COUNT * (bits / 8);
        for (size_t j = 0; j < bytes; j++) {
          rnd = 1664525u * rnd + 1013904223u;
          ((uint8_t *)tx)[j] = rnd >> 24;
        }
        memset(rx, 0x5a, bytes);
        if (internal)
          ret = sf57_spi2_loopback(rates[r], m, bits, tx, rx, COUNT);
        else {
          struct spi_trans_s x = {.deselect = true,
                                  .nwords = COUNT,
                                  .txbuffer = tx,
                                  .rxbuffer = rx};
          struct spi_sequence_s seq = {.dev = 0,
                                       .mode = m,
                                       .nbits = bits,
                                       .ntrans = 1,
                                       .frequency = rates[r],
                                       .trans = &x};
          if (ioctl(fd, SPIIOC_TRANSFER, (unsigned long)(uintptr_t)&seq) < 0)
            ret = -errno;
        }
        if (!ret && memcmp(tx, rx, bytes) != 0)
          ret = -EIO;
        if (ret < 0)
          printf(
              "SPI2 %s hz=%u mode=%u bits=%u first_tx=%04x rx=%04x status=%d\n",
              internal ? "internal" : "external", rates[r], m, bits, tx[0],
              rx[0], ret);
      }
  if (fd >= 0)
    close(fd);
  if (!ret)
    printf("SPI2 %s: 1/6/12 MHz, modes 0-3, 8/16 bits, 24 transfers, 2304 "
           "bytes matched\n",
           internal ? "internal" : "external");
  return ret;
}

#ifdef CONFIG_SF57_USART1
static int uart_pin_mux(unsigned pin, unsigned function) {
  if (function == 0) {
    uintptr_t reg = 0x50003000u + 4u * (26u + pin);
    volatile uint32_t *pad = (volatile uint32_t *)reg;
    *pad = (*pad & ~0x7ffu) | (1u << 10);
    return 0;
  }

  return sf57_pinmux_set_freeio(pin, function, 0);
}

static void uart_rts_gpio(unsigned pin, bool level, bool output) {
  uintptr_t bank = 0x500a0000u + (pin >> 5) * 0x80u;
  uint32_t bit = 1u << (pin & 31u);
  *(volatile uint32_t *)(bank + (level ? 0x08u : 0x0cu)) = bit;
  *(volatile uint32_t *)(bank + (output ? 0x14u : 0x18u)) = bit;
}

static int uart_flow_test(void) {
  unsigned rts_pin = CONFIG_SF57_USART1_RTS_PIN;
  unsigned cts_pin = CONFIG_SF57_USART1_CTS_PIN;
  struct termios saved;
  struct termios both;
  struct termios cts_only;
  int fd = open("/dev/ttyS0", O_RDWR);
  if (fd < 0)
    return -errno;
  int ret = tcgetattr(fd, &saved);
  if (ret < 0) {
    ret = -errno;
    goto done;
  }

  both = saved;
  cfmakeraw(&both);
  cfsetspeed(&both, 1000000);
  both.c_cflag &= ~(CRTS_IFLOW | CCTS_OFLOW);
  both.c_cflag |= CS8 | CREAD | CLOCAL | CRTS_IFLOW | CCTS_OFLOW;
  ret = uart_pin_mux(cts_pin, SF57_FREEIO_USART1_CTS);
  if (ret < 0)
    goto restore;
  ret = tcsetattr(fd, TCSANOW, &both);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  uint32_t cr3 = *(volatile uint32_t *)0x50084008u;
  if ((cr3 & ((1u << 8) | (1u << 9))) != ((1u << 8) | (1u << 9))) {
    ret = -EIO;
    goto restore;
  }

  cts_only = both;
  cts_only.c_cflag &= ~CRTS_IFLOW;
  ret = tcsetattr(fd, TCSANOW, &cts_only);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  ret = uart_pin_mux(rts_pin, 0);
  if (ret < 0)
    goto restore;
  uart_rts_gpio(rts_pin, true, true);
  usleep(1000);
  bool cts_high = (*(volatile uint32_t *)0x5008401cu & (1u << 10)) != 0;
  uart_rts_gpio(rts_pin, false, true);
  usleep(1000);
  bool cts_low = (*(volatile uint32_t *)0x5008401cu & (1u << 10)) != 0;
  uart_rts_gpio(rts_pin, false, false);
  ret = uart_pin_mux(rts_pin, SF57_FREEIO_USART1_RTS);
  if (ret == 0 && (!cts_high || cts_low))
    ret = -EIO;
restore:
  uart_pin_mux(rts_pin, SF57_FREEIO_USART1_RTS);
  if (tcsetattr(fd, TCSANOW, &saved) < 0 && ret == 0)
    ret = -errno;
  if (ret == 0)
    puts("UART_FLOW PASS RTS_PA41 -> CTS_PA42, both controls set, CTS tracks "
         "jumper");
done:
  close(fd);
  return ret;
}

#endif

#ifdef CONFIG_SF57_ONESHOT
static int test_oneshot(void) {
  struct oneshot_start_s start = {0};
  struct timespec elapsed = {0};
  struct timespec left = {0};
  struct timespec idle = {0};
  int fd = open("/dev/oneshot", O_RDONLY);
  if (fd < 0) return -errno;

  start.ts.tv_sec = 1;
  start.event.sigev_notify = SIGEV_NONE;
  int ret = ioctl(fd, OSIOC_START, (unsigned long)&start);
  if (ret == 0) {
    usleep(400000);
    ret = ioctl(fd, OSIOC_CURRENT, (unsigned long)&elapsed);
    if (ret == 0) ret = ioctl(fd, OSIOC_CANCEL, (unsigned long)&left);
    if (ret == 0) ret = ioctl(fd, OSIOC_CANCEL, (unsigned long)&idle);
  }
  if (ret < 0) {
    ret = -errno;
    ioctl(fd, OSIOC_CANCEL, (unsigned long)&idle);
  } else {
    long used = elapsed.tv_sec * 1000L + elapsed.tv_nsec / 1000000L;
    long remain = left.tv_sec * 1000L + left.tv_nsec / 1000000L;
    printf("oneshot elapsed=%ld remaining=%ld idle=%ld ms\n",
           used, remain, idle.tv_sec * 1000L + idle.tv_nsec / 1000000L);
    if (used < 300 || used > 550 || remain < 400 || remain > 700 ||
        used + remain < 960 || used + remain > 1001 ||
        idle.tv_sec || idle.tv_nsec) ret = -EIO;
  }
  close(fd);
  return ret;
}
#endif

#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
static int test_rtc(void) {
  struct rtc_time t = {0};
  int fd = open("/dev/rtc0", O_RDONLY);
  if (fd < 0) return -errno;
  int ret = ioctl(fd, RTC_RD_TIME, (unsigned long)&t);
  if (ret == 0) {
    int sec = t.tm_sec;
    usleep(1200000);
    ret = ioctl(fd, RTC_RD_TIME, (unsigned long)&t);
    if (ret == 0) {
      int delta = (t.tm_sec - sec + 60) % 60;
      printf("RTC seconds advanced=%d start=%d stop=%d\n",
             delta, sec, t.tm_sec);
      if (delta < 1 || delta > 2) ret = -EIO;
    } else ret = -errno;
  } else ret = -errno;
  close(fd);
  return ret;
}
#endif

static int rng_test(void) {
  uint8_t bytes[64];
  uint32_t words[8];
  uint32_t clock = *(volatile uint32_t *)0x50000010u;
  uint32_t enabled = *(volatile uint32_t *)0x50000008u;
  uint32_t reset = *(volatile uint32_t *)0x50000000u;
  uint32_t cfg = *(volatile uint32_t *)0x5000f008u;
  uint32_t cal = *(volatile uint32_t *)0x5000f050u;
  uint32_t ctrl = *(volatile uint32_t *)0x5000f000u;
  uint32_t stat = *(volatile uint32_t *)0x5000f004u;
  uint32_t irq = *(volatile uint32_t *)0x5000f00cu;
  printf("TRNG before ESR1=%08lx ENR1=%08lx RSTR1=%08lx CFG=%08lx CAL=%08lx "
         "CTRL=%08lx STAT=%08lx IRQ=%08lx\n",
         (unsigned long)clock, (unsigned long)enabled, (unsigned long)reset,
         (unsigned long)cfg, (unsigned long)cal, (unsigned long)ctrl,
         (unsigned long)stat, (unsigned long)irq);
  int fd = open("/dev/random", O_RDONLY);
  if (fd < 0)
    return -errno;

  ssize_t n = read(fd, bytes, sizeof(bytes));
  close(fd);
  if (n != sizeof(bytes)) {
    printf("TRNG after ESR1=%08lx ENR1=%08lx RSTR1=%08lx CFG=%08lx CAL=%08lx "
           "CTRL=%08lx STAT=%08lx IRQ=%08lx\n",
           (unsigned long)*(volatile uint32_t *)0x50000010u,
           (unsigned long)*(volatile uint32_t *)0x50000008u,
           (unsigned long)*(volatile uint32_t *)0x50000000u,
           (unsigned long)*(volatile uint32_t *)0x5000f008u,
           (unsigned long)*(volatile uint32_t *)0x5000f050u,
           (unsigned long)*(volatile uint32_t *)0x5000f000u,
           (unsigned long)*(volatile uint32_t *)0x5000f004u,
           (unsigned long)*(volatile uint32_t *)0x5000f00cu);
    return n < 0 ? -errno : -EIO;
  }

  memcpy(words, bytes, sizeof(words));
  bool different = false;
  for (unsigned i = 1; i < 8; i++) {
    if (words[i] != words[0]) {
      different = true;
      break;
    }
  }

  printf("RNG read=%u bytes first=%08lx different=%u\n", (unsigned)n,
         (unsigned long)words[0], different);
  return different ? 0 : -EIO;
}

#ifdef CONFIG_SF57_WDT
static int wdt_test(void) {
  struct watchdog_status_s orig;
  struct watchdog_status_s before;
  struct watchdog_status_s active;
  struct watchdog_status_s stopped;
  const char *stage = "status-initial";
  int fd = open(CONFIG_WATCHDOG_DEVPATH, O_RDWR);
  int ret = 0;
  if (fd < 0)
    return -errno;

  /* A second open does not grant exclusive ownership. Never change
   * the timeout of an already-running system watchdog. */
  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)(uintptr_t)&orig) < 0) {
    ret = -errno;
    goto done;
  }
  if (orig.flags & WDFLAGS_ACTIVE) {
    ret = -EBUSY;
    goto done;
  }

  stage = "settimeout";
  if (ioctl(fd, WDIOC_SETTIMEOUT, 1000) < 0) {
    ret = -errno;
    goto done;
  }
  stage = "status-before-start";
  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)(uintptr_t)&before) < 0) {
    ret = -errno;
    goto restore;
  }
  if (before.flags & WDFLAGS_ACTIVE) {
    ret = -EBUSY;
    goto done;
  }
  if (before.timeout != 1000) {
    ret = -EIO;
    goto restore;
  }

  /* Even a failed START can leave the hardware running. close() does
   * not stop it. Keep console I/O outside the armed interval. */
  stage = "start";
  if (ioctl(fd, WDIOC_START, 0) < 0) {
    ret = -errno;
    goto stop;
  }
  stage = "keepalive";
  if (ioctl(fd, WDIOC_KEEPALIVE, 0) < 0) {
    ret = -errno;
    goto stop;
  }
  stage = "status-after-start";
  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)(uintptr_t)&active) < 0) {
    ret = -errno;
  } else if (!(active.flags & WDFLAGS_ACTIVE)) {
    ret = -EIO;
  }

stop:
  if (ioctl(fd, WDIOC_STOP, 0) < 0) {
    stage = "stop";
    ret = -errno;
    /* Do not change the timeout if a second stop attempt fails. */
    if (ioctl(fd, WDIOC_STOP, 0) < 0)
      goto done;
  }
  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)(uintptr_t)&stopped) < 0) {
    stage = "status-after-stop";
    ret = -errno;
    goto restore;
  }
  if ((stopped.flags & WDFLAGS_ACTIVE) || stopped.timeleft) {
    stage = "status-after-stop";
    ret = -EIO;
    goto done;
  }

restore:
  if (ioctl(fd, WDIOC_SETTIMEOUT, orig.timeout) < 0) {
    stage = "restore";
    ret = -errno;
  }
  if (ret < 0)
    goto done;
  printf("WDT pre-start flags=%08lx timeout=%lu left=%lu\n",
         (unsigned long)before.flags, (unsigned long)before.timeout,
         (unsigned long)before.timeleft);
  printf("WDT active flags=%08lx timeout=%lu left=%lu\n",
         (unsigned long)active.flags, (unsigned long)active.timeout,
         (unsigned long)active.timeleft);
  printf("WDT stopped flags=%08lx timeout=%lu left=%lu\n",
         (unsigned long)stopped.flags, (unsigned long)stopped.timeout,
         (unsigned long)stopped.timeleft);
  printf("WDT PASS timeout=%lu active-after-stop=%u\n",
         (unsigned long)stopped.timeout, (stopped.flags & WDFLAGS_ACTIVE) != 0);

done:
  if (ret < 0)
    printf("WDT stage=%s error=%d\n", stage, ret);
  close(fd);
  return ret;
}

#endif

static int uart_termios_test(void) {
  struct termios saved, changed, check;
  int fd = open("/dev/ttyS0", O_RDWR | O_NONBLOCK);
  if (fd < 0)
    return -errno;
  int ret = tcgetattr(fd, &saved);
  if (ret < 0) {
    ret = -errno;
    goto done;
  }
  changed = saved;
  cfmakeraw(&changed);
  cfsetspeed(&changed, 115200);
  changed.c_cflag &= ~(CSIZE | CSTOPB | PARENB | PARODD);
  changed.c_cflag |= CS7 | PARENB | PARODD | CREAD | CLOCAL;
  ret = tcsetattr(fd, TCSANOW, &changed);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  ret = tcgetattr(fd, &check);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  if (cfgetispeed(&check) != 115200 ||
      (check.c_cflag & (CSIZE | PARENB | PARODD | CSTOPB)) !=
          (CS7 | PARENB | PARODD)) {
    ret = -EIO;
    goto restore;
  }
  changed.c_cflag &= ~(CSIZE | CSTOPB | PARENB | PARODD);
  changed.c_cflag |= CS8 | CREAD | CLOCAL;
  cfsetspeed(&changed, 1000000);
  ret = tcsetattr(fd, TCSANOW, &changed);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  ret = tcgetattr(fd, &check);
  if (ret < 0) {
    ret = -errno;
    goto restore;
  }
  if (cfgetispeed(&check) != 1000000 ||
      (check.c_cflag & (CSIZE | PARENB | CSTOPB)) != CS8)
    ret = -EIO;
restore:
  if (tcsetattr(fd, TCSANOW, &saved) < 0 && ret == 0)
    ret = -errno;
  if (ret == 0)
    puts("TERMIOS PASS 115200 7O1 -> 1000000 8N1, get/set verified");
done:
  close(fd);
  return ret;
}

#ifdef CONFIG_SF57_SDCARD
static int check_sdcard(void) {
  struct geometry geometry;
  uint8_t first[512];
  uint8_t compare[512];
  uint8_t p0 = 0;
  int i2c_fd = open("/dev/i2c1", O_RDWR);
  int fd;
  int ret = 0;

  if (i2c_fd >= 0) {
    ret = aw_read(i2c_fd, 100000, 0x00, &p0, 1);
    if (ret == 0) {
      printf("AW9523 TF_DET P0_1=%u P0=%02x\n", (p0 >> 1) & 1u, p0);
    } else {
      printf("AW9523 TF_DET read failed %d\n", ret);
    }

    close(i2c_fd);
    ret = 0;
  }

  fd = open("/dev/mmcsd0", O_RDONLY);
  if (fd < 0) {
    return -errno;
  }

  memset(&geometry, 0, sizeof(geometry));
  if (ioctl(fd, BIOC_GEOMETRY, (unsigned long)(uintptr_t)&geometry) < 0) {
    ret = -errno;
    goto done;
  }

  if (!geometry.geo_available || geometry.geo_sectorsize != sizeof(first) ||
      geometry.geo_nsectors == 0 || geometry.geo_writeenabled) {
    ret = -EIO;
    goto done;
  }

  if (read(fd, first, sizeof(first)) != sizeof(first)) {
    ret = errno == 0 ? -EIO : -errno;
    goto done;
  }

  for (unsigned int attempt = 0; attempt < 16; attempt++) {
    if (lseek(fd, 0, SEEK_SET) < 0) {
      ret = -errno;
      break;
    }

    if (read(fd, compare, sizeof(compare)) != sizeof(compare)) {
      ret = errno == 0 ? -EIO : -errno;
      break;
    }

    if (memcmp(first, compare, sizeof(first)) != 0) {
      ret = -EIO;
      break;
    }
  }

  if (ret == 0) {
    printf("SD1 read-only %llu sectors x %lu bytes, sector 0 stable 17/17, "
           "prefix=%02x%02x%02x%02x\n",
           (unsigned long long)geometry.geo_nsectors,
           (unsigned long)geometry.geo_sectorsize, first[0], first[1], first[2],
           first[3]);
  }

done:
  close(fd);
  return ret;
}

#endif

#ifdef CONFIG_SF57_GPDMA
struct dma_test_result_s {
  sem_t sem;
  ssize_t result;
};

static uint32_t g_dma_source[64] aligned_data(32);
static uint32_t g_dma_destination[64] aligned_data(32);

static void dma_test_callback(FAR struct dma_chan_s *chan, FAR void *arg,
                              ssize_t len) {
  FAR struct dma_test_result_s *result = (FAR struct dma_test_result_s *)arg;

  (void)chan;
  result->result = len;
  nxsem_post(&result->sem);
}

static int dma_test_run(void) {
  FAR struct dma_dev_s *device = sf57_dma_get_device();
  struct dma_config_s config = {.direction = DMA_MEM_TO_MEM,
                                .priority = 1,
                                .src_width = sizeof(uint32_t),
                                .dst_width = sizeof(uint32_t),
                                .src_step = sizeof(uint32_t),
                                .dst_step = sizeof(uint32_t)};
  unsigned int completed = 0;
  int ret = OK;

  for (unsigned int channel_id = 0; channel_id < 8 && ret == OK; channel_id++) {
    FAR struct dma_chan_s *channel = DMA_GET_CHAN(device, channel_id);
    struct dma_test_result_s result;

    if (channel == NULL) {
      ret = -EBUSY;
      break;
    }

    nxsem_init(&result.sem, 0, 0);
    result.result = -EINPROGRESS;
    ret = DMA_CONFIG(channel, &config);
    for (unsigned int i = 0; i < 64 && ret == OK; i++) {
      g_dma_source[i] = 0x57a50000u ^ (channel_id << 24) ^ (i * 0x9e3779b9u);
      g_dma_destination[i] = 0;
    }

    if (ret == OK) {
      up_clean_dcache((uintptr_t)g_dma_source, (uintptr_t)(g_dma_source + 64));
      up_clean_dcache((uintptr_t)g_dma_destination,
                      (uintptr_t)(g_dma_destination + 64));
      ret = DMA_START(channel, dma_test_callback, &result,
                      (uintptr_t)g_dma_destination, (uintptr_t)g_dma_source,
                      sizeof(g_dma_source));
    }

    if (ret == OK) {
      ret = nxsem_tickwait(&result.sem, MSEC2TICK(1000));
      if (ret == OK) {
        ret = result.result == sizeof(g_dma_source) ? OK : -EIO;
      } else {
        DMA_STOP(channel);
      }
    }

    if (ret == OK) {
      up_invalidate_dcache((uintptr_t)g_dma_destination,
                           (uintptr_t)(g_dma_destination + 64));
      for (unsigned int i = 0; i < 64; i++) {
        if (g_dma_destination[i] != g_dma_source[i]) {
          ret = -EIO;
          break;
        }
      }
    }

    if (ret == OK) {
      completed++;
    }

    DMA_PUT_CHAN(device, channel);
    nxsem_destroy(&result.sem);
  }

  printf("GPDMA memory copy %s channels=%u bytes=%u (%d)\n",
         ret == OK ? "PASS" : "FAIL", completed,
         completed * sizeof(g_dma_source), ret);
  return ret;
}

#endif

#if defined(CONFIG_CRYPTO_AES) && defined(CONFIG_CRYPTO_ALGTEST)
static int aes_partial_ctr_test(void) {
  static const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
                                  0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
                                  0x0c, 0x0d, 0x0e, 0x0f};
  static const uint8_t iv[16] = {0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5,
                                 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xfb,
                                 0xfc, 0xfd, 0xfe, 0xff};
  uint8_t input_storage[48] aligned_data(32);
  uint8_t full_output_storage[48] aligned_data(32);
  uint8_t partial_output_storage[32] aligned_data(32);
  uint8_t *input = input_storage + 1;
  uint8_t *full_output = full_output_storage + 1;
  uint8_t *partial_output = partial_output_storage + 1;
  const size_t partial_size = 19;
  const size_t padded_size = 32;
  int ret;

  memset(input_storage, 0, sizeof(input_storage));
  memset(full_output_storage, 0, sizeof(full_output_storage));
  memset(partial_output_storage, 0, sizeof(partial_output_storage));
  for (size_t i = 0; i < partial_size; i++) {
    input[i] = (uint8_t)(i * 37u + 11u);
  }

  ret = aes_cypher(full_output, input, padded_size, iv, key, sizeof(key),
                   AES_MODE_CTR, CYPHER_ENCRYPT);
  if (ret < 0) {
    return ret;
  }

  ret = aes_cypher(partial_output, input, partial_size, iv, key, sizeof(key),
                   AES_MODE_CTR, CYPHER_ENCRYPT);
  if (ret < 0) {
    return ret;
  }

  if (memcmp(partial_output, full_output, partial_size) != 0) {
    return -EIO;
  }

  ret = aes_cypher(partial_output, input, partial_size, iv, key, sizeof(key),
                   AES_MODE_CTR, CYPHER_DECRYPT);
  if (ret < 0) {
    return ret;
  }

  return memcmp(partial_output, full_output, partial_size) == 0 ? OK : -EIO;
}

static int crypto_test_run(void) {
  int ret = crypto_test();

  if (ret == 0) {
    ret = aes_partial_ctr_test();
  }

  printf("AES known-answer and CTR partial-block tests %s (%d)\n",
         ret == 0 ? "PASS" : "FAIL", ret);
  return ret;
}

#endif

int main(int argc, char **argv) {
  int ret;
#ifdef CONFIG_SF57_WIFI
  if (argc >= 2 && !strcmp(argv[1], "wifi")) {
    struct sf57_wifi_info_s info;
    if (argc == 3 && !strcmp(argv[2], "probe"))
      ret = sf57_wifi_probe();
    else if (argc == 3 && !strcmp(argv[2], "test"))
      ret = sf57_wifi_bus_test();
    else if (argc == 3 && !strcmp(argv[2], "status"))
      ret = 0;
    else
      goto usage;

    if (sf57_wifi_get_info(&info) == 0)
      printf("WiFi SDMMC2 ready=%u VID=%04x PID=%04x RCA=%04x "
             "functions=%u width=%u clock=%lu\n",
             info.ready, info.vendor, info.device, info.rca,
             info.functions, info.width, (unsigned long)info.clock);
    printf("periph wifi %s %s (%d)\n", argv[2], ret == 0 ? "PASS" : "FAIL", ret);
    return ret < 0;
  }
#endif
  if (argc != 2)
    goto usage;
#if defined(CONFIG_SF57_NOR) && defined(CONFIG_SF57_CPUFREQ)
  if (!strcmp(argv[1], "nor-timing")) {
    struct sf57_nor_stats_s s;
    ret = sf57_nor_stats(&s);
    if (ret == 0)
      printf("NOR masked erase=%lu max_us=%lu program=%lu max_us=%lu\n",
             (unsigned long)s.erases, (unsigned long)s.erase_us,
             (unsigned long)s.programs, (unsigned long)s.program_us);
    return ret < 0;
  }
#endif
  if (!strcmp(argv[1], "blank-check")) {
#ifdef CONFIG_SF57_NOR
    bool blank = false;
    ret = sf57_nor_is_blank(&blank);
    if (ret == 0)
      printf("NOR data %s\n",
             blank ? "blank and safe to format" : "nonblank and preserve");
#else
    ret = -ENOTSUP;
#endif
  } else if (!strcmp(argv[1], "gpio") || !strcmp(argv[1], "key")) {
    ret = check_gpio(!strcmp(argv[1], "key"));
    if (ret == -ENOTSUP) {
      printf("periph %s SKIP (pin is assigned to another interface)\n",
             argv[1]);
      return 0;
    }
  } else if (!strcmp(argv[1], "spi"))
    ret = check_spi(false);
  else if (!strcmp(argv[1], "spi-internal"))
    ret = check_spi(true);
#ifdef CONFIG_SF57_USART1
  else if (!strcmp(argv[1], "uart-flow"))
    ret = uart_flow_test();
#endif
  else if (!strcmp(argv[1], "termios"))
    ret = uart_termios_test();
#ifdef CONFIG_SF57_ONESHOT
  else if (!strcmp(argv[1], "oneshot"))
    ret = test_oneshot();
#endif
#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
  else if (!strcmp(argv[1], "rtc"))
    ret = test_rtc();
#endif
  else if (!strcmp(argv[1], "rng"))
    ret = rng_test();
#ifdef CONFIG_SF57_WDT
  else if (!strcmp(argv[1], "wdt"))
    ret = wdt_test();
#endif
#ifdef CONFIG_SF57_SDCARD
  else if (!strcmp(argv[1], "sdio"))
    ret = check_sdcard();
#endif
#if defined(CONFIG_CRYPTO_AES) && defined(CONFIG_CRYPTO_ALGTEST)
  else if (!strcmp(argv[1], "crypto"))
    ret = crypto_test_run();
#endif
#ifdef CONFIG_SF57_GPDMA
  else if (!strcmp(argv[1], "dma"))
    ret = dma_test_run();
#endif
  else if (!strcmp(argv[1], "i2c") || !strcmp(argv[1], "leds")) {
    int fd = open("/dev/i2c1", O_RDWR);
    if (fd < 0)
      ret = -errno;
    else {
      ret = !strcmp(argv[1], "i2c") ? check_i2c(fd) : leds(fd);
      close(fd);
    }
  } else
    goto usage;
  printf("periph %s %s (%d)\n", argv[1], ret == 0 ? "PASS" : "FAIL", ret);
  return ret != 0;
usage:
#ifdef CONFIG_SF57_WIFI
  puts("       periph wifi probe|status|test");
#endif
  puts("usage: periph "
       "gpio|key|spi|spi-internal|i2c|leds|termios|rng"
#ifdef CONFIG_SF57_NOR
       "|blank-check"
#  ifdef CONFIG_SF57_CPUFREQ
       "|nor-timing"
#  endif
#endif
#ifdef CONFIG_SF57_USART1
       "|uart-flow"
#endif
#ifdef CONFIG_SF57_WDT
       "|wdt"
#endif
#ifdef CONFIG_SF57_ONESHOT
       "|oneshot"
#endif
#if defined(CONFIG_SF57_RTC) && defined(CONFIG_RTC_DRIVER)
       "|rtc"
#endif
#ifdef CONFIG_SF57_SDCARD
       "|sdio"
#endif
#if defined(CONFIG_CRYPTO_AES) && defined(CONFIG_CRYPTO_ALGTEST)
       "|crypto"
#endif
#ifdef CONFIG_SF57_GPDMA
       "|dma"
#endif
      );
  return 1;
}
