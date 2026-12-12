"""Exercise SF57 WDT1 and IWDT with host MMIO and the NuttX watchdog API."""
import os
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"
board = src / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"


preamble = r"""
#pragma once
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CONFIG_WATCHDOG 1
#define CONFIG_WATCHDOG_DEVPATH "/dev/watchdog0"
#define _WDIOC(x) (x)
#define OK 0
#define FAR
#define CODE
typedef int (*xcpt_t)(int, void *, void *);
typedef bool mutex_t;
#define NXMUTEX_INITIALIZER false
static inline int nxmutex_lock(mutex_t *m) { assert(!*m); *m = true; return 0; }
static inline void nxmutex_unlock(mutex_t *m) { assert(*m); *m = false; }
uint32_t getreg32(uint32_t a);
void putreg32(uint32_t v, uint32_t a);
void modifyreg32(uint32_t a, uint32_t clear, uint32_t set);
void up_udelay(unsigned us);
int sf57_wdt_initialize(void);
int sf57_wdt1_initialize(void);
"""

model = r"""
#include <nuttx/timers/watchdog.h>
static struct watchdog_lowerhalf_s *wd;
#ifdef CONFIG_SF57_WDT
static struct watchdog_lowerhalf_s *iwd;
static uint32_t icontrol = 0x10, ireload, istatus, wake = 0x21;
static bool iwd_test;
#endif
static bool fail_register, fail_unlock, cal_stall, no_ack, ignore;
static unsigned writes, calibrations, cal_wait, pending, hz;
static uint32_t cal_cfg = 8, cal_result, reload, second, control = 0x1ff5;
static uint32_t status, protection, flags;
enum { RUN = 4, SYNC = 8, BUSY = 16, RC1 = 0x50000050, RC2 = 0x50000054 };
#define HIGH (1u << 31)

void *watchdog_register(const char *path, struct watchdog_lowerhalf_s *lower) {
#ifdef CONFIG_SF57_WDT
    if (iwd_test) {
        assert(!strcmp(path, "/dev/watchdog0") && lower && !iwd);
        return iwd = lower;
    }
#endif
    assert(!strcmp(path, "/dev/watchdog1") && lower && !wd);
    if (!fail_register) wd = lower;
    return wd;
}

uint32_t getreg32(uint32_t a) {
#ifdef CONFIG_SF57_WDT
    if (iwd_test && a != RC1 && a != RC2) {
        switch (a) {
            case 0x500ca004: return wake;
            case 0x500cc008: return icontrol;
            case 0x500cc014: return istatus;
            default: abort();
        }
    }
#endif
    switch (a) {
        case RC1: return cal_cfg;
        case RC2: return cal_result;
        case 0x50094000: return reload;
        case 0x50094004: return second;
        case 0x50094008: return control;
        case 0x50094014: return status;
        case 0x50094018: return protection;
        case 0x5009401c: return flags;
        default: abort();  /* no IWDT or unrelated register access */
    }
}
void putreg32(uint32_t v, uint32_t a) {
#ifdef CONFIG_SF57_WDT
    if (iwd_test && a != RC1) {
        switch (a) {
            case 0x500ca004: wake = v; break;
            case 0x500cc000: assert(v && v <= 0xffffff); ireload = v; break;
            case 0x500cc004: assert(!v); break;
            case 0x500cc008: icontrol = v; break;
            case 0x500cc00c:
                assert(v == 0x34 || v == 0x76);
                istatus = v == 0x34 ? 0 : RUN | (ireload << 3);
                break;
            case 0x500cc018: assert(v == 0x51ff8621); break;
            default: abort();
        }
        return;
    }
#endif
    ++writes;
    if (a == RC1) {
        cal_cfg = v & ~(6u << 16);
        if (v & (1u << 17)) {
            assert(!cal_wait && (v & (1u << 19)) && (v & 0xffff));
            ++calibrations;
            cal_wait = 7;
            cal_result = 0;
        }
        if (v & (1u << 18)) cal_wait = 0;
        return;
    }
    if (a == 0x50094018) {
        if (v == 0x58ab99fc) protection = HIGH;
        else {
            assert(v == 0x51ff8621);
            if (!fail_unlock) protection = 0;
        }
        return;
    }
    assert(!protection);
    switch (a) {
        case 0x50094000: assert(v && v <= 0xffffff); reload = v; break;
        case 0x50094004: second = v; break;
        case 0x50094008: control = v; break;
        case 0x5009400c:
            assert(v == 0x76 || v == 0x34);
            assert(!(flags & (SYNC | BUSY)));
            if (!no_ack) flags |= BUSY;
            pending = v;
            break;
        case 0x5009401c: assert(v == 4); flags &= ~SYNC; break;
        default: abort();
    }
}
void modifyreg32(uint32_t a, uint32_t clear, uint32_t set) {
    putreg32((getreg32(a) & ~clear) | set, a);
}
void up_udelay(unsigned us) {
    assert(us > 0);
    if (cal_wait && !cal_stall && --cal_wait == 0) {
        uint64_t cycles = (cal_cfg & 0xffff) * 48000000ull;
        cal_result = HIGH | (hz ? (cycles + hz / 2) / hz : 0);
        if (hz == 22672) cal_result = 0x80042298; /* EPD */
        if (hz == 29174) cal_result = 0x800336aa; /* LCD */
    }
    if (pending) {
        flags &= ~BUSY;
        if (!no_ack) flags |= SYNC;
        if (!ignore) status = pending == 0x76 ? RUN | (reload << 3) : 0;
        pending = 0;
    }
}
"""

periph = r"""
#ifdef CONFIG_SF57_WDT
/* Exercise the real periph wdt command, including failures after the
 * device has accepted START. NuttX close does not stop the watchdog. */
static unsigned call, fail_at, stops, pass_lines;
static bool opened, already_active;
static int test_open(const char *path) {
    assert(!opened && !strcmp(path, "/dev/watchdog0"));
    opened = true;
    return 3;
}
static void test_close(int fd) {
    assert(opened && fd == 3);
    assert(!!(istatus & RUN) == already_active);
    opened = false;
}
static int test_ioctl(int fd, int cmd, uintptr_t arg) {
    int ret;
    assert(opened && fd == 3);
    assert(!already_active || cmd == WDIOC_GETSTATUS);
    ++call;
    if (cmd == WDIOC_STOP) ++stops;
    if (fail_at == call && cmd != WDIOC_START) {
        errno = EIO;
        return -1;
    }
    switch (cmd) {
        case WDIOC_GETSTATUS:
            ret = WD_GETSTATUS(iwd, (struct watchdog_status_s *)arg);
            break;
        case WDIOC_SETTIMEOUT:
            assert(!istatus);
            ret = WD_SETTIMEOUT(iwd, arg);
            break;
        case WDIOC_START:
            ret = WD_START(iwd);
            if (fail_at == call) ret = -ETIMEDOUT;
            break;
        case WDIOC_KEEPALIVE: ret = WD_KEEPALIVE(iwd); break;
        case WDIOC_STOP: ret = WD_STOP(iwd); break;
        default: abort();
    }
    if (ret < 0) errno = -ret;
    return ret < 0 ? -1 : 0;
}
static void test_print(const char *fmt, ...) {
    char line[128];
    va_list ap;
    assert(!istatus || already_active);
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (!strcmp(line, "WDT PASS timeout=1000 active-after-stop=0\n")) ++pass_lines;
}
#define open(path, flags) test_open(path)
#define close(fd) test_close(fd)
#define ioctl(fd, op, arg) test_ioctl(fd, op, (uintptr_t)(arg))
#define printf test_print
"""

command = (board / "apps/periph.c").read_text()
start = command.index("static int wdt_test(void)")
periph += command[start:command.index("\n}", start) + 2]
periph += r"""
#undef printf
#undef ioctl
#undef close
#undef open
static void test_periph(void) {
    struct watchdog_status_s s;
    for (fail_at = 0; fail_at <= 9; ++fail_at) {
        assert(WD_SETTIMEOUT(iwd, 3456) == 0);
        call = stops = pass_lines = 0;
        assert(wdt_test() == (fail_at == 0 ? 0 : fail_at == 4 ? -ETIMEDOUT : -EIO));
        assert(!opened && !istatus && pass_lines == (fail_at == 0));
        assert(stops == (fail_at == 7 ? 2 : fail_at && fail_at < 4 ? 0 : 1));
        assert(WD_GETSTATUS(iwd, &s) == 0 && !s.flags && !s.timeleft);
        assert(s.timeout == (fail_at == 9 ? 1000 : 3456));
        assert(WD_KEEPALIVE(iwd) == -EIO && !istatus);
    }

    already_active = true;
    call = stops = pass_lines = fail_at = 0;
    assert(WD_SETTIMEOUT(iwd, 4321) == 0 && WD_START(iwd) == 0);
    istatus -= hz << 3;
    assert(wdt_test() == -EBUSY && !opened && call == 1 && !stops && !pass_lines);
    assert(WD_GETSTATUS(iwd, &s) == 0 && s.timeout == 4321 && s.timeleft == 3321);
    assert(WD_STOP(iwd) == 0);
    already_active = false;
}
#endif
"""

tests = r"""
#ifdef CONFIG_SF57_WDT1
static void check(unsigned ms, unsigned left, bool active) {
    struct watchdog_status_s s;
    assert(WD_GETSTATUS(wd, &s) == 0);
    assert(s.flags == (active ? WDFLAGS_ACTIVE : 0));
    assert(s.timeout == ms && s.timeleft == left);
}
#endif
int main(int argc, char **argv) {
    assert(argc == 2);
#ifdef CONFIG_SF57_WDT1
    status = RUN;
    assert(sf57_wdt1_initialize() == -EBUSY);
    status = 0;
    flags = BUSY;
    assert(sf57_wdt1_initialize() == -EBUSY);
    flags = SYNC;
    fail_register = true;
    assert(sf57_wdt1_initialize() == -ENOMEM);
    fail_register = false;
    assert(sf57_wdt1_initialize() == 0 && wd);
    assert(WD_GETSTATUS(wd, NULL) == -EINVAL);
    assert(WD_KEEPALIVE(wd) < 0 && WD_STOP(wd) == 0);
    assert(WD_SETTIMEOUT(wd, 0) == -EINVAL);
    check(5000, 0, false);
    assert(writes == 0);

    cal_cfg = 8 | (1u << 16);
    assert(WD_START(wd) == -EBUSY && writes == 0);
    cal_cfg = 8;
    cal_stall = true;
    assert(WD_START(wd) == -ETIMEDOUT && cal_cfg == 8 && !cal_wait);
    cal_stall = false;
    assert(WD_START(wd) == -EIO && cal_cfg == 8);
    hz = 1000;
    assert(WD_START(wd) == -EIO && cal_cfg == 8);
    assert(!status && !reload);
    hz = (unsigned)atoi(argv[1]);
    unsigned max_ms = 0xffffffull * 1000 / hz;
    assert(WD_SETTIMEOUT(wd, UINT32_MAX) == -EINVAL);
    assert(WD_SETTIMEOUT(wd, max_ms + 1) == -EINVAL);
    assert(WD_SETTIMEOUT(wd, max_ms) == 0 && !reload && cal_cfg == 8);
    check(max_ms, 0, false);
    status = RUN;  /* Another core started WDT1 after registration. */
    assert(WD_START(wd) == -EBUSY && WD_STOP(wd) == -EBUSY);
    assert(WD_KEEPALIVE(wd) == -EBUSY && !reload);
    status = 0;
    protection = HIGH;
    fail_unlock = true;
    assert(WD_START(wd) == -EACCES && !reload);
    fail_unlock = false;
    flags |= BUSY;
    assert(WD_START(wd) == -EBUSY && !reload);
    flags &= ~BUSY;
    no_ack = true;
    ignore = true;
    assert(WD_START(wd) == -ETIMEDOUT && !status && protection);
    ignore = false;
    /* On both real boards FG stays at zero across accepted WDT1 commands. */
    assert(WD_START(wd) == 0 && protection && control == 5 && !second);
    check(max_ms, max_ms, true);
    assert(WD_SETTIMEOUT(wd, 5000) == 0 && reload == 5 * hz);
    status -= hz << 3;
    check(5000, 4000, true);
    ignore = true;
    assert(WD_KEEPALIVE(wd) == -ETIMEDOUT && protection);
    assert(WD_SETTIMEOUT(wd, 1300) == -ETIMEDOUT && reload == 5 * hz);
    check(5000, 4000, true);
    ignore = false;
    assert(WD_KEEPALIVE(wd) == 0 && protection);
    check(5000, 5000, true);
    assert(WD_SETTIMEOUT(wd, 777) == 0);
    assert(reload == (777 * hz + 999) / 1000);
    assert(WD_SETTIMEOUT(wd, 0) == -EINVAL);
    check(777, 777, true);
    ignore = true;
    assert(WD_STOP(wd) == -ETIMEDOUT && protection);
    ignore = false;
    assert(WD_STOP(wd) == 0 && protection);
    check(777, 0, false);
    protection = 0;
    no_ack = false;
    assert(WD_START(wd) == 0 && WD_STOP(wd) == 0 && !protection);
    assert(calibrations == 4);
    printf("PASS WDT1 %u Hz, idle registration, timing, protection, sync and faults\n", hz);
#else
    hz = (unsigned)atoi(argv[1]);
    unsigned max_ms = 0xffffffull * 1000 / hz;
#endif
#ifdef CONFIG_SF57_WDT
    struct watchdog_status_s s;
    iwd_test = true;
    assert(sf57_wdt_initialize() == 0 && iwd && !istatus);
    assert(wake == (0x21 | 1u << 17) && icontrol == 0);
    assert(WD_KEEPALIVE(iwd) == -EIO && !ireload && !istatus);
#ifndef CONFIG_SF57_WDT1
    assert(!calibrations);
    cal_stall = true;
    assert(WD_SETTIMEOUT(iwd, 100) == -ETIMEDOUT && !istatus);
    cal_stall = false;
#endif
    assert(WD_START(iwd) == 0 && ireload == hz);
    assert(WD_SETTIMEOUT(iwd, 5000) == 0 && ireload == 5 * hz);
    istatus -= (hz / 5) << 3;
    assert(WD_GETSTATUS(iwd, &s) == 0 && s.timeleft == 4800);
    assert(s.flags == (WDFLAGS_ACTIVE | WDFLAGS_RESET));
    assert(WD_KEEPALIVE(iwd) == 0 && WD_GETSTATUS(iwd, &s) == 0);
    assert(s.timeout == 5000 && s.timeleft == 5000);
    assert(WD_SETTIMEOUT(iwd, 0) == -EINVAL);
    assert(WD_SETTIMEOUT(iwd, max_ms + 1) == -EINVAL);
    assert(WD_SETTIMEOUT(iwd, 777) == 0 && ireload == (777 * hz + 999) / 1000);
    assert(WD_STOP(iwd) == 0 && WD_GETSTATUS(iwd, &s) == 0);
    assert(!s.timeleft && !s.flags && !istatus);
    assert(WD_KEEPALIVE(iwd) == -EIO && !istatus);
    assert(WD_START(iwd) == 0);
    istatus = 0; /* The hardware stopped before the next status poll. */
    assert(WD_KEEPALIVE(iwd) == -EIO && !istatus);
    test_periph();
#ifdef CONFIG_SF57_WDT1
    assert(calibrations == 4); /* The second device reuses the calibration. */
#else
    assert(calibrations == 2);
#endif
    printf("PASS IWDT %u Hz, timing, late pings and periph cleanup\n", hz);
#endif
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    headers = root / "nuttx"
    (headers / "timers").mkdir(parents=True)
    (headers / "fs").mkdir()
    (headers / "config.h").write_text(preamble)
    (headers / "timers/watchdog.h").symlink_to(
        src / "nuttx/include/nuttx/timers/watchdog.h")
    for name in ("arch", "compiler", "irq", "fs/ioctl", "mutex"):
        (headers / f"{name}.h").touch()
    (root / "arm_internal.h").touch()
    (root / "model.c").write_text(model + periph + tests)
    wdt1 = ["-DCONFIG_SF57_WDT1=1", str(chip / "sf57_wdt1.c")]
    iwdt = ["-DCONFIG_SF57_WDT=1", str(chip / "sf57_wdt.c")]
    for drivers in (wdt1, iwdt, wdt1 + iwdt):
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I.", "model.c", *drivers,
                        "-o", "wdt"], check=True, cwd=tmp)
        for rate in (10441, 22672, 29174, 32768):
            subprocess.run(["./wdt", str(rate)], check=True, timeout=10, cwd=tmp)
