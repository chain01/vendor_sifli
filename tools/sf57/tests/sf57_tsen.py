"""Run the SF32LB57x TSEN driver with a mock uORB upper half and timed MMIO."""

import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"
inc = src / "nuttx/include/nuttx"
sensor = (inc / "sensors/sensor.h").read_text()
uorb = (inc / "uorb.h").read_text()
driver = re.sub(r'^#\s*include .*$', '', (chip / "sf57_tsen.c").read_text(), flags=re.M)

# Keep the actual lower-half callbacks and event ABI.
api = "\n".join([
    re.search(r'^#define SENSOR_TYPE_TEMPERAUTRE\s+\d+', uorb, re.M).group(),
    re.search(r'struct sensor_temp\s.*?\n};', uorb, re.S).group(),
    re.search(r'struct sensor_lowerhalf_s;\s*struct sensor_ops_s.*?'
              r'struct sensor_lowerhalf_s\s*\{.*?\n};', sensor, re.S).group(),
    re.search(r'^int sensor_register\(.*?;', sensor, re.M).group(),
])

pre = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>
#define OK 0
#define FAR
#define CODE
#define LPWORK 1
#define SEC2TICK(s) (100u * (s))
struct file;
struct sensor_device_info_s;
typedef void (*worker_t)(void *);
struct work_s { worker_t worker; void *arg; };
#define work_available(w) ((w)->worker == NULL)
"""

upper = r"""
static struct sensor_lowerhalf_s *device;
static struct work_s *pending;
static unsigned delay_ticks, events;
static int register_error, queue_error;
static bool locked;
static uint64_t now = 12345678;

static void lock(void *priv) {
    assert(priv == &device && !locked);
    locked = true;
}
static void unlock(void *priv) {
    assert(priv == &device && locked);
    locked = false;
}
static void notify(void *priv) {
    assert(priv == &device && locked);
    events++;
}
int sensor_register(struct sensor_lowerhalf_s *lower, int n) {
    assert(n == 0 && !device && lower->type == SENSOR_TYPE_TEMPERAUTRE);
    assert(lower->ops->activate && lower->ops->fetch && !lower->persist);
    if (register_error) return register_error;
    device = lower;
    lower->priv = &device;
    lower->sensor_lock = lock;
    lower->sensor_unlock = unlock;
    lower->notify_event = notify;
    return 0;
}
static int work_queue(int queue, struct work_s *w, worker_t worker,
                      void *arg, unsigned ticks) {
    assert(queue == LPWORK && locked && worker && arg == device);
    assert(!pending && work_available(w));
    if (queue_error) return queue_error;
    pending = w;
    w->worker = worker;
    w->arg = arg;
    delay_ticks = ticks;
    return 0;
}
static int work_cancel(int queue, struct work_s *w) {
    assert(queue == LPWORK && locked);
    if (!pending) return -ENOENT;
    assert(pending == w);
    pending = NULL;
    w->worker = NULL;
    return 0;
}
static struct work_s dequeue(void) {
    assert(!locked && pending && pending->worker);
    struct work_s w = *pending;
    pending->worker = NULL; /* NuttX releases the item before callback entry */
    pending = NULL;
    now += delay_ticks * 10000u;
    return w;
}
static int activate(bool on) {
    lock(&device);
    int ret = device->ops->activate(device, NULL, on);
    unlock(&device);
    return ret;
}
static uint64_t sensor_get_timestamp(void) { return now; }
"""

model = r"""
/* Addresses and IRQ masks are independent of the driver's macros. */
enum {
    CTRL = 0x50089000, HW = 0x50089004, THD = 0x50089008,
    DATA = 0x5008900c, IRQ = 0x50089010, ANAU = 0x5000b044,
    RST = 0x50000004, ESR = 0x50000014, ECR = 0x5000001c,
    CFG = 0x50000024, GATE = 1u << 23, MASKS = 0x70070,
    DONE = 1u << 8, POWER = 1, RESETB = 2, RUN = 4, ENABLE = 1u << 11,
    TRIM = 0x98, PULSES = 0x00141270, THRESHOLDS = 0x08900123,
    IRQ_MASK = 0x50030, OTHER_RESETS = 0x00080002
};
#define BUSY (1u << 31)
static unsigned hclk = 240000000, cfg = 0x6101, expected_div = 60;
static uint32_t ctrl = 0x15000 | TRIM | RESETB | 0x300, hw = PULSES | 1;
static uint32_t thd = THRESHOLDS, irq = IRQ_MASK | DONE, data = 1100;
static uint32_t anau = 0x5a, rst = OTHER_RESETS;
static bool clock_on, sticky_done, completed;
static unsigned starts, clears, resets, gates, reads, sleeps;
static unsigned result, ready_at, interrupted_at;
static uint64_t powered_at, reset_at, release_at;

static unsigned sf57_hclk_hz(void) { return hclk; }
static uint32_t getreg32(uint32_t a) {
    assert(locked);
    if (a == CFG) return cfg;
    if (a == ANAU) return anau;
    if (a == RST) return rst;
    assert(clock_on && !(rst & GATE));
    switch (a) {
        case CTRL: return ctrl;
        case HW: return hw;
        case THD: return thd;
        case IRQ: return irq;
        case DATA:
            assert(completed && (ctrl & RUN) && (irq & DONE));
            reads++;
            return data;
        default: assert(0); return 0;
    }
}
static void putreg32(uint32_t v, uint32_t a) {
    assert(locked);
    if (a == ESR) {
        assert(!clock_on && v == GATE);
        clock_on = true;
        gates++;
        return;
    }
    assert(clock_on);
    if (a == ANAU) {
        assert(v == (anau | 1)); /* Leave VBAT, EFUSE and trim untouched */
        anau = v;
        return;
    }
    if (a == RST) {
        assert((v & ~GATE) == OTHER_RESETS && ((rst ^ v) == GATE));
        if (v & GATE) {
            assert(!(ctrl & (ENABLE | POWER | RUN)));
            resets++;
            sticky_done = false;
            ctrl = 0x3004a; hw = 0x90920; thd = 0x0fff0000;
            irq = data = 0; /* Simulate actual loss of masks on reset. */
        }
        rst = v;
        return;
    }
    assert(!(rst & GATE));
    switch (a) {
        case ECR:
            assert(v == GATE && (ctrl & (POWER | RUN | ENABLE | RESETB)) == RESETB);
            assert((ctrl & 0xf8u) == TRIM && (hw & ~3u) == PULSES);
            assert(thd == THRESHOLDS && (irq & MASKS) == IRQ_MASK);
            assert(!(irq & DONE));
            clock_on = false;
            break;
        case THD: thd = v; break;
        case HW: hw = v; break;
        case IRQ:
            assert((v & MASKS) == IRQ_MASK);
            irq = (irq & ~MASKS) | (v & MASKS);
            if (v & 7) {
                irq &= ~((v & 7u) << 8);
                if (sticky_done) irq |= DONE;
                clears++;
            }
            break;
        case CTRL:
            if (v & ENABLE) {
                assert((anau & 1) && !(hw & 3) && (hw & ~3u) == PULSES);
                assert((v & 0x300u) == 0 && (v & 0xf8u) == TRIM);
                assert(((v >> 12) & 63) == expected_div);
            }
            if ((v & POWER) && !(ctrl & POWER)) {
                assert((ctrl & ENABLE) && (v & RESETB) && !(v & RUN));
                powered_at = now;
            }
            if ((v & POWER) && (ctrl & RESETB) && !(v & RESETB)) {
                assert(now > powered_at);
                reset_at = now;
            }
            if ((v & POWER) && !(ctrl & RESETB) && (v & RESETB)) {
                assert(reset_at > powered_at && now - reset_at >= 20);
                release_at = now;
                irq |= DONE;   /* spurious power-up completion */
                data = 1000;   /* plausible but stale temperature */
            }
            if ((v & RUN) && !(ctrl & RUN)) {
                assert(release_at > reset_at && now - release_at >= 20);
                assert((v & (RESETB | POWER | ENABLE)) == (RESETB | POWER | ENABLE));
                assert(!(irq & DONE) && (irq & MASKS) == IRQ_MASK);
                starts++;
                irq |= BUSY;
            }
            if (!(v & RUN) && completed) irq &= ~BUSY;
            ctrl = v;
            break;
        default: assert(0);
    }
}
static void modifyreg32(uint32_t a, uint32_t clear, uint32_t set) {
    putreg32((getreg32(a) & ~clear) | set, a);
}
static void up_udelay(unsigned us) {
    assert(locked && clock_on && !(ctrl & RUN) && us <= 500);
    now += us;
}
static int nxsig_usleep(unsigned us) {
    assert(locked && clock_on && (ctrl & RUN) && us == 1000 && sleeps < 12);
    now += us;
    if (++sleeps == interrupted_at) return -EINTR;
    if (sleeps == 1) irq |= 0x600; /* unrelated threshold-crossing flags */
    if (sleeps == ready_at) {
        completed = true;
        data = 0xabcd0000u | result;
        irq |= DONE; /* BUSY may stay set until RUN is deasserted. */
    }
    return 0;
}
"""

checks = r"""
static void schedule(void) {
    register_error = -EEXIST;
    assert(sf57_tsen_initialize() == -EEXIST && !device);
    register_error = 0;
    assert(sf57_tsen_initialize() == 0 && device);
    queue_error = -ENOMEM;
    assert(activate(true) == -ENOMEM && !pending);
    queue_error = 0;
    assert(activate(true) == 0 && pending && !delay_ticks);
    for (unsigned i = 0; i < 3; i++) {
        struct work_s w = dequeue();
        w.worker(w.arg);
        assert(!locked && pending && events == i + 1 && delay_ticks == SEC2TICK(1));
    }
    /* Stop while a callback is waiting on the upper-half lock. */
    struct work_s old = dequeue();
    assert(activate(false) == 0);
    old.worker(old.arg);
    assert(!pending && events == 3);
    /* Reopening must not let that old callback queue a second work item. */
    assert(activate(true) == 0);
    old = dequeue();
    assert(activate(false) == 0 && activate(true) == 0);
    old.worker(old.arg);
    assert(pending && !delay_ticks && events == 3);
    assert(activate(false) == 0 && !pending && !locked);
    assert(!clock_on && !gates && !starts); /* notifications consume no samples */
}

static void fetch(size_t len, int expected, unsigned code, unsigned after) {
    struct sensor_temp out, sentinel;
    unsigned count = gates, run = starts, errors = resets, ack = clears, rd = reads;
    uint32_t shared = anau;
    bool preflight = expected == -EINVAL || (expected == -ERANGE && !after);
    memset(&out, 0xba, sizeof(out));
    memcpy(&sentinel, &out, sizeof(out));
    completed = false;
    powered_at = reset_at = release_at = sleeps = 0;
    ready_at = after;
    result = code;
    sticky_done = expected == -EIO;
    interrupted_at = expected == -EINTR ? 2 : 0;
    lock(&device);
    int ret = device->ops->fetch(device, NULL, (char *)&out, len);
    unlock(&device);
    assert(ret == (expected ? expected : (int)sizeof(out)));
    assert(!clock_on && rst == OTHER_RESETS);
    if (expected) assert(!memcmp(&out, &sentinel, sizeof(out)));
    if (preflight) {
        assert(gates == count && !sleeps && starts == run && rd == reads);
        assert(anau == shared && resets == errors && clears == ack);
        return;
    }
    assert(gates == count + 1 && anau == (shared | 1));
    assert((irq & (MASKS | BUSY | DONE)) == IRQ_MASK);
    assert(ctrl == ((expected_div << 12) | TRIM | RESETB));
    assert(hw == PULSES && thd == THRESHOLDS);
    assert(starts == run + (expected != -EIO));
    assert(resets == errors + (expected != 0) && clears >= ack + 2);
    assert(reads == rd + (expected == 0 || expected == -ERANGE));
    if (expected == -ETIMEDOUT) assert(sleeps == 12);
    else if (expected == -EINTR) assert(sleeps == 2);
    else if (expected == -EIO) assert(sleeps == 0);
    else assert(sleeps == after);
    if (!expected) {
        double c = (code + 3000) * 749.2916 / 10100 - 277.5391;
        assert(out.temperature > c - 0.0001 && out.temperature < c + 0.0001);
        assert(out.timestamp == now);
    }
}

int main(void) {
    size_t len = sizeof(struct sensor_temp);
    schedule();
    fetch(len - 1, -EINVAL, 0, 0);
    hclk = 1000000;
    fetch(len, -ERANGE, 0, 0); /* divider zero */
    hclk = 256000000;
    fetch(len, -ERANGE, 0, 0); /* divider 64 */
    hclk = 240000000;
    fetch(len, -ETIMEDOUT, 1100, 13); /* stale DONE and unrelated IRQs only */
    fetch(len, 0, 1100, 12);
    fetch(len, -EIO, 1100, 0);       /* uncleared DONE prevents RUN */
    fetch(len, 0, 1123, 1);
    fetch(len, -EINTR, 1123, 5);
    fetch(len, 0, 1211, 3);
    anau &= ~2u; /* GPADC no longer monitoring VBAT */
    hclk = 48000000; expected_div = 24;
    fetch(len, -ERANGE, 0, 1);
    fetch(len, -ERANGE, 201, 1);
    fetch(len, 0, 202, 1);
    fetch(len, 0, 2425, 2);
    fetch(len, -ERANGE, 2426, 2);
    fetch(len, -ERANGE, 4095, 2);
    cfg = 0x6201; hclk = 192000000; expected_div = 48;
    assert(activate(true) == 0);
    fetch(len, 0, 1000, 4);
    assert(activate(false) == 0 && !pending && !locked);
    assert(events == 3 && !clock_on);
    return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    test = Path(directory) / "tsen.c"
    binary = Path(directory) / "tsen"
    test.write_text("\n".join([pre, api, upper, model, (chip / "sf57_regs.h").read_text(),
                               driver, checks]))
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", "-Wno-unused-parameter", test, "-o", binary], check=True)
    subprocess.run([binary], cwd=directory, check=True, timeout=5)

print("SF57 TSEN: uORB scheduling, fresh DONE, temperature limits, timeout, reset and power OK")
