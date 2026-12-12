"""Exercise the native SF57 RTC lower half using a host register/IRQ model."""
import os
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"

test = r"""
#define _POSIX_C_SOURCE 200809L
#define CONFIG_RTC 1
#define CONFIG_RTC_DRIVER 1
#define CONFIG_RTC_DATETIME 1
#define FAR
#define CODE
#define OK 0
#define MSEC2TICK(ms) (ms)
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <arch/chip/irq.h>
#include <nuttx/timers/rtc.h>

typedef int irqstate_t;
typedef int mutex_t;
static int register_error, blocked, advance;
static bool lock_fail, stuck;
#ifdef CONFIG_RTC_ALARM
static int attach_error, irqs, callbacks;
static bool enabled;
static int (*handler)(int, void *, void *);
static void *handler_arg;
#endif
static uint32_t cycles, shadow_tr, shadow_dr, regs[13];
#define CR regs[2]
#define ISR regs[3]
#define TR_MATCH regs[6]
#define DR_MATCH regs[7]
#define ALARM_BITS 0x900u

static int nxmutex_init(mutex_t *m) { *m=0; return 0; }
static int nxmutex_lock(mutex_t *m) {
    if (lock_fail) return -ECANCELED;
    assert(!*m && !blocked); *m=1; return 0;
}
static void nxmutex_unlock(mutex_t *m) { assert(*m && !blocked); *m=0; }
static uint32_t clock_systime_ticks(void) { return cycles/1000; }
uint32_t sf57_hclk_hz(void) { return 1000000; }
static int rtc_initialize(int n, struct rtc_lowerhalf_s *lower) {
    assert(!n && lower->ops); return register_error;
}

#ifdef CONFIG_RTC_ALARM
static void deliver(void) {
    assert(enabled && handler && !blocked);
    ++irqs;
    assert(!handler(65, NULL, handler_arg));
}
static int enter_critical_section(void) { return blocked++; }
static void leave_critical_section(int f) {
    assert(f==--blocked);
    if (!blocked && advance==3 && (ISR&2) && (CR&ALARM_BITS)) deliver();
}
static void up_disable_irq(int n) { assert(n==65); enabled=false; }
static void up_enable_irq(int n) {
    assert(n==65 && handler && !(ISR&2) && !(CR&ALARM_BITS)); enabled=true;
}
static int irq_attach(int n, int (*cb)(int,void *,void *), void *arg) {
    assert(n==65 && !handler && !enabled);
    if (attach_error) return attach_error;
    handler=cb; handler_arg=arg; return 0;
}
static void irq_detach(int n) { assert(n==65 && !enabled); handler=NULL; }
static void expired(void *arg, int id) {
    assert(arg==&callbacks && id==0 && !(ISR&2) && !(CR&ALARM_BITS));
    ++callbacks;
}
#endif

static uint32_t getreg32(uintptr_t a) {
    if (a==0xe0001004) return cycles+=1000;
    if (a==0x5000b014) return shadow_tr;
    if (a==0x5000b018) return shadow_dr;
    assert(a>=0x500cb000 && a<=0x500cb030 && !(a&3));
    return regs[(a-0x500cb000)/4];
}
static void putreg32(uint32_t v, uintptr_t a) {
    switch (a) {
    case 0x500cb008:
        assert((v&~ALARM_BITS)==(CR&~ALARM_BITS));
        CR=v;
        if (CR&0x100) {
            assert(!(ISR&2) && blocked);
            ISR&=~1u;
            if (advance) shadow_tr=TR_MATCH;
            if (advance>=2) ISR|=2;
        } else if (!stuck) ISR|=1;
        break;
    case 0x500cb00c:
        ISR &= v | ~0xbau; /* ALRMF, WUTF, TSF, TSOVF and RSF clear on 0 */
        ISR = (ISR&~0x400u) | (v&0x400u);
        break;
    case 0x500cb018:
    case 0x500cb01c:
        assert(!(CR&ALARM_BITS) && (ISR&1));
        regs[(a-0x500cb000)/4]=v;
        break;
    default: assert(0 && "unexpected write");
    }
}
static void modifyreg32(uintptr_t a,uint32_t mask,uint32_t v) {
    putreg32((getreg32(a)&~mask)|v,a);
}

#include "sf57_rtc.c"

int main(void) {
    struct rtc_time out;
    struct rtc_lowerhalf_s *dev=&g_rtc.lower;
    const struct rtc_ops_s *ops=&g_rtc_ops;
    assert(sf57_rtc_initialize()==-ENODEV);
    dev->ops=ops;
    nxmutex_init(&g_rtc.lock);
    CR=0x10900; ISR=0x1ba; /* warm reset: pending alarm and unrelated flags */
    shadow_dr=0x41241231; /* 2024-12-31 */
    shadow_tr=(0x23u<<25)|(0x59u<<18)|(0x58u<<11);
    assert(!ops->rdtime(dev,&out) && out.tm_year==124 && out.tm_sec==58);
#ifdef CONFIG_RTC_ALARM
    attach_error=-EIO;
    assert(sf57_rtc_initialize()==-EIO && !enabled && !handler);
    attach_error=0; register_error=-ENOMEM;
    assert(sf57_rtc_initialize()==-ENOMEM && !enabled && !handler);
    register_error=0;
#endif
    assert(!sf57_rtc_initialize() && !sf57_rtc_initialize());
#ifdef CONFIG_RTC_ALARM
    struct lower_setrelative_s rel={.cb=expired,.priv=&callbacks,.reltime=2};
    struct lower_setalarm_s abs={.cb=expired,.priv=&callbacks};
    struct lower_rdalarm_s rd={.time=&out};
    assert(CR==0x10000 && ISR==0x1b9);
    assert(!ops->setrelative(dev,&rel));
    assert(CR==0x10900 && TR_MATCH==(1u<<11) && DR_MATCH==0x20a00101);
    assert(!ops->rdalarm(dev,&rd) && out.tm_year==125 && !out.tm_mon &&
           out.tm_mday==1 && !out.tm_hour && !out.tm_min && out.tm_sec==1);
    assert(ops->settime(dev,&out)==-EBUSY);
    deliver(); /* unrelated interrupt */
    assert(!callbacks && (CR&ALARM_BITS));
    ISR|=2; deliver(); deliver();
    assert(callbacks==1 && CR==0x10000 && ISR==0x1b9);
    assert(!ops->rdalarm(dev,&rd) && out.tm_year==125);
    assert(!ops->setrelative(dev,&rel));
    ISR|=2; /* cancellation wins against an interrupt pending in the NVIC */
    assert(!ops->cancelalarm(dev,0) && !(ISR&2));
    deliver(); assert(callbacks==1 && !ops->cancelalarm(dev,0));
    puts("PASS RTC registration rollback, year boundary, IRQ and cancellation");

    abs.time=(struct rtc_time){.tm_year=128,.tm_mon=1,.tm_mday=29,
        .tm_hour=14,.tm_min=53,.tm_sec=17};
    assert(!ops->setalarm(dev,&abs));
    assert(TR_MATCH==((0x14u<<25)|(0x53u<<18)|(0x17u<<11)));
    assert(DR_MATCH==0x20a00229);
    assert(!ops->rdalarm(dev,&rd) && out.tm_year==128 && out.tm_mday==29 &&
           out.tm_mon==1 && out.tm_hour==14 && out.tm_min==53 && out.tm_sec==17);
    assert(!ops->cancelalarm(dev,0));
    abs.time.tm_year=132; assert(ops->setalarm(dev,&abs)==-ERANGE);
    abs.time.tm_year=125; assert(ops->setalarm(dev,&abs)==-EINVAL);
    abs.time.tm_year=124; assert(ops->setalarm(dev,&abs)==-ETIME);
    abs.time.tm_mon=12; assert(ops->setalarm(dev,&abs)==-EINVAL);
    assert(ops->cancelalarm(dev,1)==-EINVAL && ops->rdalarm(dev,NULL)==-EINVAL);
    rel.reltime=0; assert(ops->setrelative(dev,&rel)==-EINVAL);
    rel.reltime=INT32_MAX; assert(ops->setrelative(dev,&rel)==-ERANGE);
    rel.reltime=2; rel.id=1; assert(ops->setrelative(dev,&rel)==-EINVAL);
    rel.id=0; shadow_dr=0x41991231;
    assert(ops->setrelative(dev,&rel)==-ERANGE); /* past 2099 */
    shadow_dr=0x41400228;
    assert(!ops->setrelative(dev,&rel) && DR_MATCH==0x20a00229);
    assert(!ops->cancelalarm(dev,0));
    puts("PASS RTC absolute BCD, leap days, annual aliases and range checks");

    stuck=true; ISR&=~1u;
    assert(ops->setrelative(dev,&rel)==-ETIMEDOUT && !(CR&ALARM_BITS));
    stuck=false; shadow_dr=0xc1400228;
    assert(ops->setrelative(dev,&rel)==-EIO);
    shadow_dr=0x41400228; shadow_tr=0;
    lock_fail=true;
    assert(ops->setrelative(dev,&rel)==-ECANCELED);
    lock_fail=false;
    advance=1; /* time crossed the target before the compare became active */
    assert(ops->setrelative(dev,&rel)==-ETIME && !(CR&ALARM_BITS));
    advance=2; /* ... or an alarm is already pending */
    assert(!ops->setrelative(dev,&rel)); deliver(); assert(callbacks==2);
    advance=3; /* ... or it fired before the post-arm calendar check */
    assert(!ops->setrelative(dev,&rel) && callbacks==3 && !(CR&ALARM_BITS));
    assert(!g_rtc.lock && !blocked && irqs==6);
    puts("PASS RTC write timeout, calendar error, lost deadline and IRQ races");
#else
    assert(CR==0x10900 && ISR==0x1ba);
    puts("PASS RTC calendar without CONFIG_RTC_ALARM");
#endif
}
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "nuttx/fs").mkdir(parents=True)
    (root / "arch").mkdir()
    (root / "arch/chip").symlink_to(chip / "include", target_is_directory=True)
    (root / "nuttx/timers").symlink_to(src / "nuttx/include/nuttx/timers",
                                        target_is_directory=True)
    for header in ("config", "clock", "compiler", "fs/ioctl", "irq", "mutex",
                   "spinlock"):
        (root / f"nuttx/{header}.h").touch()
    (root / "arm_internal.h").touch()
    exe = root / "test"
    for flags in ([], ["-DCONFIG_RTC_ALARM=1"]):
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                        *flags, "-I", root, "-I", chip, "-x", "c", "-", "-o", exe],
                       input=test, text=True, check=True)
        subprocess.run([exe], check=True, timeout=5)
