"""Run the native SF57 TCON driver against a host LCDC/IRQ/timeout model."""
import os
from pathlib import Path
import subprocess
import tempfile

chip = Path(__file__).resolve().parents[5] / "vendor/sifli/chips/sf32lb57x"

test = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arch/chip/irq.h>
#include <arch/chip/perf.h>

#define OK 0
#define SEM_INITIALIZER(n) (n)
#define MSEC2TICK(ms) ((ms)/10u)
#define UP_DSB() (++barriers)
typedef int sem_t;

enum { lcdc_irq = 16+63, pixel_addr = 0x60004000, base = 0x50008000 };
static const uint8_t *pixels = (const uint8_t *)(uintptr_t)pixel_addr;
static uint32_t rcc[16], lcd[0x800/4], hz, response;
#define L(off) lcd[(off)/4]
static bool enabled, running, immediate;
static unsigned starts, resets, waits, posts, barriers, acked, cleaned;
static int attach_result, bad_slot = -1;
static int (*isr)(int, void *, void *);
uint32_t sf57_hclk_hz(void) { return hz; }

static int irq_attach(int n, int (*f)(int,void *,void *), void *p) {
    assert(n==lcdc_irq && !isr && !enabled && f && !p);
    if (attach_result) return attach_result;
    isr=f;
    return 0;
}
static void up_enable_irq(int n) {
    assert(n==lcdc_irq && isr && running && !enabled);
    assert(!L(8) && L(12)==0x100);
    enabled=true;
}
static void up_disable_irq(int n) {
    assert(n==lcdc_irq && enabled);
    enabled=false;
}
static int irq_detach(int n) {
    assert(n==lcdc_irq && isr && !enabled);
    isr=NULL;
    return 0;
}
static void up_clean_dcache(uintptr_t begin,uintptr_t end) {
    assert(begin==pixel_addr && end==pixel_addr+1216*684);
    ++cleaned;
}
static int nxsem_reset(sem_t *sem,int n) {
    assert(!n); *sem=n; return 0;
}
static int nxsem_post(sem_t *sem) {
    assert(enabled && !L(8) && L(12)==0x100);
    ++posts; ++*sem; return 0;
}
static void deliver(uint32_t status) {
    assert(enabled && isr);
    L(8)=status;
    if (status & 3) L(4)=0;
    assert(!isr(lcdc_irq,NULL,NULL));
}
static int nxsem_tickwait_uninterruptible(sem_t *sem,unsigned ticks) {
    ++waits;
    assert(ticks==10); /* 100 ms with a simulated 10 ms tick */
    if (!immediate) {
        assert(*sem==0 && L(4)==1);
        deliver(0x00400040); /* unrelated interrupt must not release waiter */
        assert(*sem==0 && L(12)==0x103);
        if (response) deliver(response);
    }
    if (!*sem) return -ETIMEDOUT;
    assert(*sem==1);
    --*sem;
    return 0;
}
static uint32_t getreg32(uint32_t a) {
    assert(!(a&3));
    if (a>=0x50000000 && a<0x50000040) return rcc[(a-0x50000000)/4];
    assert(running && a>=base && a<base+0x800);
    if (bad_slot>=0 && a==base+0x400+4u*bad_slot) return L(a-base)^1u;
    return L(a-base);
}
static void putreg32(uint32_t v,uint32_t a) {
    assert(!(a&3));
    switch (a) {
    case 0x50000010: assert(v==128); running=true; return;
    case 0x50000018:
        assert(v==128 && !enabled && running && !L(4));
        running=false; return;
    case 0x50000000:
        assert(running && !enabled);
        if (v&128) { memset(lcd,0,sizeof(lcd)); ++resets; }
        rcc[0]=v; return;
    case 0x50000020: rcc[8]=v; return;
    }
    assert(running && a>=base && a<base+0x800);
    if (a==base+8) { /* write-one-to-clear, raw and masked status */
        assert(v==0x30003); L(8)&=~v; ++acked; return;
    }
    if (a==base) {
        assert(enabled && v==1 && L(4)==0 && !(L(8)&0x30003));
        assert(L(12)==0x103 && barriers && cleaned);
        barriers=0; L(4)=1; ++starts;
        if (immediate) deliver(response); /* before the caller enters wait */
        return;
    }
    L(a-base)=v;
}
static void modifyreg32(uint32_t a,uint32_t mask,uint32_t set) {
    putreg32((getreg32(a)&~mask)|set,a);
}

#include "sf57_tcon.c"

static void begin(void) {
    rcc[0]=8; rcc[8]=0x31003; rcc[9]=1;
    unsigned prev=resets;
    assert(!sf57_tcon_begin(pixels));
    assert(enabled && running && resets==prev+1);
    assert(rcc[0]==8 && rcc[8]==0x1003);
    /* Derived independently from the E0470A03 DFU and SF32LB57x lcd_if.h. */
    assert(L(0x70)==0x02200020 && (L(0x74)&0x800000));
    assert(L(0x108)==(0xa1000u | (hz/48000000u)));
    assert(L(0x10c)==0x03183014 && L(0x110)==0x01300130);
    assert(L(0x114)==0x013102ac && L(0x60)==6 && L(0x6c)==0x8000);
    assert((L(0x64)&0x40000000) && (L(0x18)&0x4000000));
    assert(L(0x10)==0 && L(0x14)==0x02ab04bf);
    assert(L(0x20)==0 && L(0x24)==0x02ab04bf);
    assert(L(0x1c)==0x20980ff6 && L(0x2c)==pixel_addr && !L(0x40));
    cleaned=barriers=0;
    sf57_tcon_clean(pixels);
    assert(cleaned==1 && barriers);
    barriers=0;
}
static void finish(void) {
    unsigned prev=resets;
    sf57_tcon_end();
    assert(!enabled && !running && !isr && resets==prev+1 && rcc[0]==8);
}
static void frame(uint8_t codes,uint32_t events,bool early,int expected) {
    unsigned prev=starts, oldacks=acked, oldposts=posts;
    response=events; immediate=early;
    L(8)=0x30003; /* a stale EOF must not satisfy the next transfer */
    assert(sf57_tcon_frame(codes)==expected);
    assert(starts==prev+1 && waits==starts);
    for (unsigned i=0;i<4;i++)
        assert(L(0x400+4*i)==(0xff000000u|((codes>>(i*2))&3)));
    if (events) {
        assert(acked==oldacks+2 && posts==oldposts+1 && L(12)==0x100);
    } else {
        assert(acked==oldacks+1 && posts==oldposts && L(4)==1);
    }
}
int main(void) {
    hz=48000000;
    assert(sf57_tcon_begin(pixels)==-EINVAL);
    hz=120000000;
    assert(sf57_tcon_begin(pixels)==-EINVAL);
    hz=240000000;
    assert(sf57_tcon_begin((const uint8_t *)(uintptr_t)(pixel_addr+1))==-EINVAL);
    assert(sf57_tcon_begin(NULL)==-EINVAL);
    rcc[9]=2; /* CPU divider would make HCLK differ from LCDC SYSCLK */
    assert(sf57_tcon_begin(pixels)<0);
    rcc[9]=1;
    attach_result=-ENOMEM;
    assert(sf57_tcon_begin(pixels)==-ENOMEM);
    assert(!running && !isr && !resets);
    attach_result=0;
    for (hz=96000000;hz<=240000000;hz+=48000000) {
        begin(); finish();
    }
    puts("PASS TCON 48 MHz divider, 1216x684 timing, L8/F2_SWAP, cache, IRQ setup");
    hz=240000000;
    begin();
    L(4)=1;
    assert(sf57_tcon_frame(0)==-EBUSY);
    L(4)=0;
    for (bad_slot=0;bad_slot<4;bad_slot++)
        assert(sf57_tcon_frame(0x18)==-EIO);
    bad_slot=-1;
    assert(!starts && !waits && !posts);
    frame(0x55,0x10001,true,0);
    frame(0x00,0x10001,false,0);
    frame(0xaa,0x10001,true,0);
    frame(0x18,0x10001,false,0);
    assert(L(0x400)==0xff000000 && L(0x404)==0xff000002);
    assert(L(0x408)==0xff000001 && L(0x40c)==0xff000000);
    puts("PASS TCON busy, LUT readback, INIT/DU, early and deferred EOF");
    frame(0x18,0x20002,false,-EIO);
    finish(); begin();
    frame(0x18,0x30001,true,-EIO); /* masked EOF plus raw FIFO overflow */
    finish(); begin();
    frame(0x18,0,false,-ETIMEDOUT);
    finish(); begin(); /* end must reset a still-active transfer */
    frame(0x18,0,false,-ETIMEDOUT);
    deliver(0x10001); /* late EOF between timeout and abort */
    finish(); begin();
    frame(0x18,0x10001,false,0);
    finish();
    puts("PASS TCON overflow, timeout, DMA abort, late IRQ and recovery");
}
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "nuttx").mkdir()
    (root / "arch").mkdir()
    (root / "arch/chip").symlink_to(chip / "include", target_is_directory=True)
    for header in ("config", "irq", "clock", "cache", "semaphore"):
        (root / f"nuttx/{header}.h").touch()
    (root / "arm_internal.h").touch()
    exe = root / "test"
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                    "-I", root, "-I", chip, "-x", "c", "-", "-o", exe],
                   input=test, text=True, check=True)
    subprocess.run([exe], check=True, timeout=5)
