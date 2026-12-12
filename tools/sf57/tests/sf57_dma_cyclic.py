"""Run the SF57 GPDMA driver against a host model of its registers and IRQs."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"


def body(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


preamble = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#define CONFIG_SF57_GPDMA 1
#define FAR
#define CODE
#define OK 0

typedef unsigned irqstate_t;
static unsigned depth;
static irqstate_t enter_critical_section(void) { return depth++; }
static void leave_critical_section(irqstate_t state) {
    assert(depth == state + 1);
    depth = state;
}
typedef bool mutex_t;
static void nxmutex_init(mutex_t *m) { *m = false; }
static int nxmutex_lock(mutex_t *m) { assert(!*m); *m = true; return 0; }
static void nxmutex_unlock(mutex_t *m) { assert(*m); *m = false; }

enum { IRQ0 = 16 + 50, CHANNELS = 8 };
typedef int (*handler_t)(int, void *, void *);
static handler_t handler[CHANNELS];
static void *cookie[CHANNELS];
static bool enabled[CHANNELS];
static int irq_attach(int irq, handler_t fn, void *arg) {
    unsigned i = irq - IRQ0;
    assert(i < CHANNELS && !handler[i]);
    handler[i] = fn;
    cookie[i] = arg;
    return 0;
}
static void up_enable_irq(int irq) {
    assert(handler[irq - IRQ0]);
    enabled[irq - IRQ0] = true;
}

/* SF32LB57x GPDMA1, UM5701 section 6.1. Register offsets and interrupt
 * flags here are independent of the implementation being tested. */
enum { GIF = 1, TC = 2, HT = 4, TE = 8, BUSERR = 1<<20, CFGERR = 1<<21 };
enum { EN = 1, TCIE = 2, HTIE = 4, TEIE = 8, DIR = 16, CIRC = 32,
       PINC = 64, MINC = 128, WORDS = (2<<8)|(2<<10), MEM2MEM = 1<<14 };
static uint32_t reg[0xb0 / 4];
static unsigned id;
static bool stuck;
#define ISR reg[0]
#define CCR reg[2 + 5*id]
#define NDT reg[3 + 5*id]
#define PAR reg[4 + 5*id]
#define MAR reg[5 + 5*id]
#define CSR reg[6 + 5*id]
#define SEL reg[0xa8/4 + id/4]
#define FLAGS(v) ((uint32_t)(v) << (4*id))
static uint32_t *mmio(uint32_t a) {
    assert(a >= 0x50081000u && a < 0x500810b0u && !(a & 3));
    return &reg[(a - 0x50081000u)/4];
}
static uint32_t getreg32(uint32_t a) { return *mmio(a); }
static void putreg32(uint32_t v, uint32_t a) {
    if (a == 0x50000010u) { assert(v == 1); return; }
    if (a == 0x50081004u) {
        /* IFCR is write-one-to-clear. CGIF clears the whole channel. */
        reg[1] = v;
        for (unsigned shift = 0; shift < 32; shift += 4) {
            uint32_t clear = (v >> shift) & 15;
            ISR &= ~((clear & GIF ? 15u : clear) << shift);
            if (!((ISR >> shift) & (HT|TC|TE))) ISR &= ~(1u << shift);
        }
        return;
    }
    uint32_t *p = mmio(a);
    assert(p != &ISR);
    if (stuck && p == &CCR && !(v & EN)) return;
    *p = v;
}
static void modifyreg32(uint32_t a, uint32_t clear, uint32_t set) {
    putreg32((getreg32(a) & ~clear) | set, a);
}
"""

tests = r"""
enum { PERIOD = 640, RING = 2*PERIOD, RAM = 0x20010000,
       PDM = 0x5009a020, DAC = 0x50088050, OTHER_IRQ = GIF|TE };
static struct dma_chan_s *chan;
static unsigned calls;
static ssize_t result;
static bool cancel_in_callback;

static void done(struct dma_chan_s *c, void *arg, ssize_t n) {
    assert(c == chan && arg == &calls);
    assert(!(ISR & FLAGS(15)));
    assert(!!(CCR & EN) == (n == PERIOD));
    calls++;
    result = n;
    if (cancel_in_callback) assert(DMA_STOP(c) == 0);
}

/* Invoke the handler registered with NuttX, including spurious and late
 * IRQs. Channel zero has a pending error that must remain untouched. */
static void fire(unsigned flags, ssize_t expected) {
    unsigned before = calls;
    if (flags) ISR |= FLAGS(flags | GIF);
    assert(enabled[id] && !depth);
    assert(handler[id](IRQ0 + id, NULL, cookie[id]) == 0);
    assert(!depth && (ISR & 15) == OTHER_IRQ);
    assert(calls == before + (expected != 0));
    if (expected) assert(result == expected);
}

static int start(size_t size, size_t period) {
    return DMA_START_CYCLIC(chan, done, &calls, RAM, PDM, size, period);
}

static void validation(void) {
    struct dma_config_s cfg = {
        .direction = DMA_DEV_TO_MEM, .src_width = 4, .dst_width = 4,
        .dst_step = 4, .src_drq = 36, .priority = 2
    };
    assert(start(RING, PERIOD) == -EINVAL);
    assert(!DMA_CONFIG(chan, &cfg));
    assert(start(RING, 0) == -ENOTSUP);
    assert(start(RING, RING) == -ENOTSUP);
    assert(start(RING, PERIOD + 4) == -ENOTSUP);
    assert(start(RING, PERIOD / 2) == -ENOTSUP);
    assert(start(RING, SIZE_MAX/2 + 1 + PERIOD) == -ENOTSUP);
    assert(start(12, 6) == -EINVAL); /* Whole words, fractional half. */
    assert(start(1u<<22, 1u<<21) == -EINVAL); /* 20-bit item counter. */
    assert(DMA_START_CYCLIC(chan, done, &calls, RAM+1, PDM, 8, 4) == -EINVAL);
    assert(DMA_START_CYCLIC(chan, NULL, NULL, RAM, PDM, 8, 4) == -EINVAL);
    assert(!CCR && !calls && !depth);
}

static void stream(bool tx) {
    struct dma_config_s cfg = {
        .direction = tx ? DMA_MEM_TO_DEV : DMA_DEV_TO_MEM,
        .src_width = 4, .dst_width = 4, .priority = 2,
        .src_step = tx ? 4 : 0, .dst_step = tx ? 0 : 4,
        .src_drq = 36, .dst_drq = 41
    };
    unsigned shift = (id % 4)*8;
    uint32_t sel = 0xb3b3b3b3u;
    SEL = sel;
    ISR |= FLAGS(GIF|TC); /* Stale completion from a previous transfer. */
    assert(!DMA_CONFIG(chan, &cfg));
    assert(!DMA_START_CYCLIC(chan, done, &calls, tx ? DAC : RAM,
                             tx ? RAM : PDM, RING, PERIOD));
    assert(ISR == OTHER_IRQ);
    assert(SEL == ((sel & ~(127u << shift)) | ((tx ? 41u : 36u) << shift)));
    assert(PAR == (tx ? DAC : PDM) && MAR == RAM && NDT == RING/4);
    uint32_t mode = EN|TCIE|HTIE|TEIE|CIRC|MINC|WORDS|(2<<12)|(tx ? DIR : 0);
    assert(CCR == mode && DMA_RESIDUAL(chan) == RING);
    assert(DMA_CONFIG(chan, &cfg) < 0 && start(RING, PERIOD) < 0);
    fire(0, 0);
    for (unsigned i = 0; i < 16; i++) {
        unsigned flag = i % 2 ? TC : HT;
        NDT = (i % 2 ? RING : PERIOD)/4;
        fire(flag, PERIOD);
        /* Acknowledge only this edge, not a later edge in the same IRQ. */
        assert(reg[1] == FLAGS(flag) && CCR == mode);
        assert(DMA_RESIDUAL(chan) == NDT*4);
        fire(0, 0);
    }
    assert(!DMA_STOP(chan));
}

static void faults(void) {
    /* Test both halves. No callback may return an overwritten period. */
    for (unsigned second = 0; second < 2; second++) {
        unsigned ok = second ? TC : HT;
        unsigned bad[] = {HT|TC, second ? HT : TC, TE, ok|TE, HT|TC|TE,
                          ok|BUSERR, ok|CFGERR};
        for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
            assert(!start(RING, PERIOD));
            if (second) fire(HT, PERIOD);
            CSR = bad[i] & (BUSERR|CFGERR);
            fire(bad[i] & 15, -EIO);
            assert(!(CCR & EN) && !DMA_RESIDUAL(chan));
            CSR = 0;
            fire(HT|TC, 0);
        }
    }
}

static void aborts(void) {
    assert(!start(RING, PERIOD));
    fire(HT, PERIOD);
    ISR |= FLAGS(GIF|TC);
    assert(!DMA_STOP(chan));
    assert(ISR == OTHER_IRQ && !CCR && !DMA_RESIDUAL(chan));
    fire(TC, 0);
    assert(!start(RING, PERIOD));
    cancel_in_callback = true;
    fire(HT, PERIOD);
    cancel_in_callback = false;
    assert(!CCR && !DMA_RESIDUAL(chan));
    fire(TC|TE, 0);
    assert(!start(RING, PERIOD));
    stuck = true;
    assert(DMA_STOP(chan) == -ETIMEDOUT);
    assert(start(RING, PERIOD) == -EBUSY);
    fire(HT, 0);
    stuck = false;
    assert(!DMA_STOP(chan));
}

static void oneshot(void) {
    /* An odd number of words is valid for an ordinary transfer. */
    const unsigned flags[] = {TC, HT|TC, TE, HT|TC|TE};
    for (unsigned i = 0; i < sizeof(flags)/sizeof(flags[0]); i++) {
        assert(!DMA_START(chan, done, &calls, RAM, PDM, 12));
        assert(CCR == (EN|TCIE|TEIE|MINC|WORDS|(2<<12)) && NDT == 3);
        if (i == 1) fire(HT, 0);
        fire(flags[i], flags[i] & TE ? -EIO : 12);
        assert(!(CCR & EN) && !DMA_RESIDUAL(chan));
        fire(TC, 0);
    }
    struct dma_config_s copy = {
        .direction = DMA_MEM_TO_MEM, .src_width = 1, .dst_width = 1,
        .src_step = 1, .dst_step = 1
    };
    assert(!DMA_CONFIG(chan, &copy));
    assert(DMA_START_CYCLIC(chan, done, &calls, RAM, RAM+64, 16, 8) < 0);
    assert(!DMA_START(chan, done, &calls, RAM, RAM+64, 17));
    assert(CCR == (EN|TCIE|TEIE|MINC|PINC|MEM2MEM) && NDT == 17);
    fire(HT|TC, 17);
}

int main(void) {
    sf57_dma_initialize();
    struct dma_dev_s *dev = sf57_dma_get_device();
    ISR = OTHER_IRQ;
    id = 7;
    chan = DMA_GET_CHAN(dev, id);
    assert(chan);
    validation();
    stream(false);
    faults();
    aborts();
    oneshot();
    DMA_PUT_CHAN(dev, chan);
    puts("PASS GPDMA cyclic RX, validation, IRQ order, overrun, errors and stop");
    id = 2;
    chan = DMA_GET_CHAN(dev, id);
    assert(chan);
    stream(true);
    assert(!DMA_START_CYCLIC(chan, done, &calls, DAC, RAM, RING, PERIOD));
    DMA_PUT_CHAN(dev, chan);
    assert(!CCR);
    fire(HT, 0);
    chan = DMA_GET_CHAN(dev, id);
    assert(chan && start(RING, PERIOD) < 0);
    DMA_PUT_CHAN(dev, chan);
    puts("PASS cyclic TX, channel release, one-shot HT+TC and memory copy");
    return 0;
}
"""

# Keep the compiler barrier while omitting the ARM-only instruction.
driver = body(chip / "sf57_dma.c").replace('"dsb sy"', '""')
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "dma_cyclic.c"
    source.write_text("\n".join([
        preamble, body(src / "nuttx/include/nuttx/dma/dma.h"),
        body(chip / "sf57_regs.h"), driver, tests]))
    exe = source.with_suffix("")
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    str(source), "-o", str(exe)], check=True, cwd=tmp)
    subprocess.run([str(exe)], check=True, timeout=10, cwd=tmp)
