"""SF57 lower-half tests with real NuttX interfaces, simulated IRQ and MMIO."""

import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"
inc = src / "nuttx/include/nuttx"


def body(path):
    return re.sub(r"^#\s*include .*$", "", path.read_text(), flags=re.M)


headers = "\n".join(body(inc / f"{api}.h") for api in
                    ("timers/timer", "timers/pwm", "timers/capture",
                     "sensors/qencoder"))
driver = "\n".join(body(chip / f) for f in
                   ("sf57_regs.h", "sf57_iochip.h", "include/sf57_timer.h",
                    "sf57_timer.c"))

pre = r"""
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define OK 0
#define FAR
#define CODE
#define CONFIG_TIMER 1
#define CONFIG_PWM 1
#define CONFIG_CAPTURE 1
#define CONFIG_SENSORS_QENCODER 1
#define CONFIG_SF57_TIMER 1
#define CONFIG_SF57_PWM 1
#define CONFIG_SF57_CAPTURE 1
#define CONFIG_SF57_QENCODER 1
#define CONFIG_SF57_TIMER_DIAG 1
#define TICK2USEC(n) ((n)*1000)
#define USEC2TICK(n) (((n)+999)/1000)
#define MSEC2TICK(n) (n)
typedef uint32_t ub16_t;
typedef unsigned irqstate_t;
"""

model = r"""
static struct timer_lowerhalf_s *timers[6];
static struct pwm_lowerhalf_s *pwm[8];
static struct cap_lowerhalf_s *caps[4];
static struct qe_lowerhalf_s *qe[4];
static int index_of(const char *s, const char *base, unsigned limit) {
    unsigned i = strlen(base);
    assert(!strncmp(s, base, i) && strlen(s) == i+1);
    unsigned unit = s[i] - '0';
    assert(unit < limit);
    return unit;
}
void *timer_register(const char *name,struct timer_lowerhalf_s *l) {
    return timers[index_of(name,"/dev/timer",6)] = l;
}
int pwm_register(const char *name, struct pwm_lowerhalf_s *l) {
    pwm[index_of(name,"/dev/pwm",8)] = l;
    return 0;
}
int qe_register(const char *name, struct qe_lowerhalf_s *l) {
    qe[index_of(name,"/dev/qe",4)] = l;
    return 0;
}
int cap_register(const char *name, struct cap_lowerhalf_s *l) {
    caps[index_of(name,"/dev/cap",4)] = l;
    return 0;
}
static unsigned locks;
static unsigned enter_critical_section(void) { return locks++; }
static void leave_critical_section(unsigned flags) { assert(--locks == flags); }
static uint32_t hclk = 240000000;
static uint32_t sf57_hclk_hz(void) { return hclk; }
static clock_t tick;
static clock_t clock_systime_ticks(void) { return tick; }
static void up_udelay(unsigned us) { assert(us >= 20); }
static int (*handlers[160])(int,void *,void *);
static void *args[160];
static bool irqs[160];
static int irq_attach(unsigned irq, int(*isr)(int,void*,void*), void *arg) {
    assert(!handlers[irq]);
    handlers[irq] = isr;
    args[irq] = arg;
    return 0;
}
static void up_enable_irq(unsigned irq) {
    assert(handlers[irq]);
    irqs[irq] = true;
}
static void up_disable_irq(unsigned irq) { irqs[irq] = false; }
static void fire_irq(unsigned irq) {
    assert(handlers[irq] && irqs[irq]);
    assert(handlers[irq](irq, NULL, args[irq]) == 0);
}
enum {
    GPIO_HI = 0x500a0080, PA47 = 0x50003124, PA48 = 0x50003128,
    PA49 = 0x5000312c, PA50 = 0x50003130,
    RCC = 0x50000000, PWM1 = 0x500b3000
};
static uint32_t regs[0xc0000/4];
static uint32_t *reg_ptr(uintptr_t a) {
    assert(a >= RCC && a < RCC+sizeof(regs) && !(a & 3));
    return regs + ((a-RCC)/4);
}
#define IO(x) (*reg_ptr(x))
static uint32_t getreg32(uintptr_t a) { return IO(a); }
static void putreg32(uint32_t v, uintptr_t a) {
    if (a == RCC+16 || a == RCC+20) IO(a-8) |= v;
    else if (a == RCC+24 || a == RCC+28) IO(a-16) &= ~v;
    else if (a == PWM1) IO(a) &= v; /* W0C */
    else IO(a) = v;
}
static void modifyreg32(uintptr_t a,uint32_t clear,uint32_t set) {
    putreg32((IO(a) & ~clear) | set, a);
}
static bool connected = true;
static int sf57_pinmux_read(unsigned pin) {
    if (pin == 48 || pin == 49) {
        if (!connected) return 0;
        pin = pin == 48 ? 47 : 50;
    }
    assert(pin == 47 || pin == 50);
    return (IO(pin == 47 ? PA47 : PA50) & 0x300) == 0x300;
}
"""

checks = r"""
static unsigned callbacks;
static bool callback(uint32_t *next, void *arg) {
    assert(arg == &callbacks && *next == 0);
    *next = 3000;
    return ++callbacks == 1;
}
static void check_timers(void) {
    const unsigned vectors[] = {86,87,110,117,88,89};
    const uint32_t bases[] = {
        0x50090000,0x500b0000,0x50004000,0x50005000,0x50092000,0x500b1000
    };
    for (unsigned i=0; i<6; ++i) {
        struct timer_lowerhalf_s *l = timers[i];
        uint32_t base = bases[i], limit;
        unsigned irq = vectors[i];
        bool fixed = i == 1 || i == 5;
        assert(l && !TIMER_MAXTIMEOUT(l,&limit));
        assert(limit == (i == 0 ? 35791394 : i == 1 ? 89478485 : UINT32_MAX));
        assert(TIMER_SETTIMEOUT(l,49) == -ERANGE);
        if (i < 2) assert(TIMER_SETTIMEOUT(l,limit+1) == -ERANGE);
        assert(!TIMER_SETTIMEOUT(l,limit));
        assert(!TIMER_START(l) && !irqs[irq]);
        assert(!TIMER_STOP(l));
        assert(!TIMER_SETTIMEOUT(l,2000));
        callbacks = 0;
        TIMER_SETCALLBACK(l,callback,&callbacks);
        assert(!TIMER_START(l) && irqs[irq]);
        assert(sf57_timer_pclk_busy() != fixed);
        assert(TIMER_START(l) == -EBUSY);
        assert(TIMER_SETTIMEOUT(l,10) == -EBUSY);
        if (i < 4) {
            assert(pwm[i]->ops->setup(pwm[i]) == -EBUSY);
            assert(caps[i]->ops->start(caps[i]) == -EBUSY);
            assert(qe[i]->ops->setup(qe[i]) == -EBUSY);
        }
        assert((IO(base+40)+1)*(IO(base+44)+1) == (fixed ? 96000 : 240000));
        IO(base+36) = (IO(base+44)+1)/2;
        struct timer_status_s s;
        assert(!TIMER_GETSTATUS(l,&s) && s.timeleft == 1000 && s.flags == 3);
        IO(base+16) = 1;
        fire_irq(irq);
        assert(irqs[irq] && callbacks == 1 && !IO(base+16));
        assert(!TIMER_GETSTATUS(l,&s) && s.timeout == 3000);
        IO(base+16) = 1;
        fire_irq(irq);
        assert(!irqs[irq] && callbacks == 2 && !(IO(base) & 1));
        assert(!sf57_timer_pclk_busy());
        assert(!TIMER_GETSTATUS(l,&s) && s.flags == TCFLAGS_HANDLER);
        assert(sf57_timer_testirq(i,true) == -EBUSY);
        TIMER_SETCALLBACK(l,NULL,NULL);
        assert(TIMER_STOP(l) == -ENODEV);
    }
}
static void check_clocks(void) {
    struct sf57_timer_status_s s;
    hclk = 48000000;
    assert(!sf57_timer_status(0,&s) && s.hz == 24000000);
    assert(!sf57_timer_status(1,&s) && s.hz == 48000000);
    assert(!TIMER_SETTIMEOUT(timers[0],100000000));
    hclk = 240000000; /* A previously accepted timeout no longer fits. */
    assert(TIMER_START(timers[0]) == -ERANGE);
    assert(!sf57_timer_pclk_busy());
    assert(!TIMER_SETTIMEOUT(timers[0],1000));
    IO(RCC+8) |= 1<<15;
    IO(0x50090000) = 1;
    assert(TIMER_START(timers[0]) == -EBUSY);
    assert(IO(0x50090000) == 1 && !sf57_timer_pclk_busy());
    IO(0x50090000) = 0;
    assert(!TIMER_START(timers[0]));
    assert(!TIMER_STOP(timers[0]) && (IO(RCC+8) & (1<<15)));
    IO(RCC+8) &= ~(1<<15);
}
static void check_pwm(void) {
    struct pwm_info_s p = {.frequency=1000,.duty=16384};
    IO(PWM1) = 0x101010;
    IO(PWM1+120) = 0x5aa5;
    for (unsigned i=0; i<8; ++i) {
        unsigned unit = i < 4 ? i : i+2;
        struct pwm_lowerhalf_s *l = pwm[i];
        struct sf57_timer_status_s s;
        assert(l && !l->ops->setup(l));
        assert(l->ops->setup(l) == -EBUSY);
        assert(!l->ops->start(l,&p));
        assert(!sf57_timer_status(unit,&s));
        assert(s.period == (i == 0 ? 60000 : i == 2 || i == 3 ? 120000 : 48000));
        assert(s.period == s.compare*4);
        assert(sf57_timer_setpins(unit,1,-1) == -EBUSY);
        p.duty=65537;
        assert(l->ops->start(l,&p) == -EINVAL);
        p.duty=65536;
        assert(!l->ops->start(l,&p));
        p.duty=0;
        assert(!l->ops->start(l,&p));
        p.duty=16384;
    }
    for (unsigned i=0; i<8; ++i) {
        assert(IO(RCC+8) & (1<<19));
        assert(!pwm[i]->ops->stop(pwm[i]));
        assert(!pwm[i]->ops->shutdown(pwm[i]));
    }
    assert(!(IO(RCC+8) & (1<<19)));
    assert(IO(PWM1+120) == 0x5aa5 && IO(PWM1) == 0x101010);
    IO(RCC+8) |= 1<<19;
    IO(PWM1+8) = 0x11;
    assert(!pwm[4]->ops->setup(pwm[4]));
    assert(pwm[4]->ops->start(pwm[4], &p) == -EBUSY);
    assert(!pwm[4]->ops->shutdown(pwm[4]) && IO(PWM1+8)==0x11);
    assert(!pwm[5]->ops->setup(pwm[5]) && !pwm[5]->ops->start(pwm[5],&p));
    assert(!pwm[5]->ops->shutdown(pwm[5]));
    assert(IO(RCC+8) & (1<<19));
    IO(RCC+8) &= ~(1<<19);
    IO(PWM1+8) = 0;
}
static void check_inputs(void) {
    for (unsigned i=0; i<4; i++) {
        struct cap_lowerhalf_s *l = caps[i];
        struct tim_s *t = &g_tim[i];
        assert(l && l->ops->start(l) == -ENODEV);
        assert(!sf57_timer_setpins(i,48,49));
        assert(sf57_timer_setpins(i^1,47,49) == -EBUSY);
        IO(PA48) = 2;
        assert(l->ops->start(l) == -EBUSY);
        IO(PA48) = 0x2700;
        assert(!l->ops->start(l));
        assert((IO(PA48) & 255) == (i==0 ? 54 : i==1 ? 59 : i==2 ? 70 : 80));
        assert(IO(t->base+24) == 0x201 && IO(t->base+8) == 0x40050);
        uint32_t freq,edges;
        uint8_t duty;
        assert(l->ops->getfreq(l,&freq) == -EAGAIN);
        for (unsigned n=0; n<2; n++) {
            IO(t->base+16) = 6;
            IO(t->base+36) = 0;  /* rising edge reset */
            IO(t->base+52) = 999;
            IO(t->base+56) = 249;
            fire_irq(t->irq);
            assert(l->ops->getduty(l,&duty) == (n ? 0 : -EAGAIN));
        }
        assert(!l->ops->getfreq(l,&freq) && freq==1000 && duty==25);
        assert(!l->ops->getedges(l,&edges) && edges==2);
        struct sf57_timer_status_s s;
        assert(!sf57_timer_status(i,&s) && s.captured==999 && s.compare==249);
        IO(t->base+36) = 3001;
        assert(l->ops->getfreq(l,&freq) == -EAGAIN);
        IO(t->base+36) = 0;
        IO(t->base+16) = 0x606;
        fire_irq(t->irq);
        assert(l->ops->getfreq(l,&freq) == -EAGAIN);
        tick += 10;
        for (unsigned n=0; n<257; n++) {
            IO(t->base+16) = 6;
            fire_irq(t->irq);
        }
        assert(!irqs[t->irq] && !IO(t->base+12));
        assert(l->ops->getfreq(l,&freq) == -EOVERFLOW);
        assert(!l->ops->stop(l) && IO(PA48)==0x2700);
        assert(!l->ops->start(l));
        assert(l->ops->getfreq(l,&freq) == -EAGAIN);
        for (unsigned n = 0; n < 2; ++n) {
            IO(t->base+16) = 6;
            IO(t->base+52) = 499;
            IO(t->base+56) = 374;
            fire_irq(t->irq);
        }
        assert(!l->ops->getfreq(l,&freq) && freq==2000);
        assert(!l->ops->getduty(l,&duty) && duty==75);
        IO(t->base+16) = 1;
        fire_irq(t->irq);
        assert(l->ops->getfreq(l,&freq) == -EAGAIN);
        assert(!l->ops->stop(l));
        struct qe_lowerhalf_s *q = qe[i];
        assert(q && !q->ops->setup(q));
        assert(IO(t->base+8) == 0x30000 && IO(t->base+24) == 0x3131);
        assert(q->ops->setposmax(q,0) == -ERANGE);
        assert(q->ops->setposmax(q,65536) == (i<2 ? -ERANGE : 0));
        assert(!q->ops->setposmax(q,4095) && IO(t->base+44)==4095);
        IO(t->base+36) = 4064;
        int32_t pos;
        assert(!q->ops->position(q,&pos) && pos==4064);
        assert(!q->ops->reset(q) && !IO(t->base+36));
        assert(!q->ops->shutdown(q) && IO(PA48)==0x2700);
        assert(!sf57_timer_setpins(i,-1,-1));
    }
}
static void check_diag(void) {
    struct sf57_timer_pads_s p = {.pins={47,48,50,49}};
    IO(GPIO_HI+0x10) = 1<<15;
    assert(sf57_timer_testpads(&p,4) == -EBUSY);
    IO(GPIO_HI+0x10) = 0;
    IO(GPIO_HI+0x1c) = 1<<17;
    assert(sf57_timer_testpads(&p,4) == -EBUSY);
    IO(GPIO_HI+0x1c) = 0;
    assert(!sf57_timer_testpads(&p,4));
    for (int i=0; i<4; ++i) assert(!sf57_timer_bias(&p,i));
    connected = false;
    assert(sf57_timer_bias(&p,3) == -ENOLINK);
    sf57_timer_restore(&p);
    assert(!IO(PA47) && IO(PA48)==0x2700 && !IO(PA49) && !IO(PA50));
    for (unsigned i=0; i<2; ++i) {
        uintptr_t b = g_tim[i].base;
        assert(!sf57_timer_cascade(i,1));
        assert(TIMER_START(timers[i]) == -EBUSY);
        assert(IO(b+8)==0x70000 && !IO(b+12) && !IO(b+40));
        assert(!sf57_timer_cascade(i,2));
        assert(IO(b+8)==0x50000 && !IO(b+12) && IO(b+40)==(i ? 47 : 119));
        assert(!sf57_timer_cascade(i,0));
        assert(!IO(b));
    }
}
int main(void) {
    IO(RCC+36) = 1<<8;
    IO(RCC+8) = 1<<21;
    assert(!sf57_timer_initialize());
    check_timers();
    check_clocks();
    check_pwm();
    check_inputs();
    check_diag();
    assert(!locks && !sf57_timer_pclk_busy());
    assert(IO(RCC+8) == ((1<<21)|(1<<2)) && IO(RCC+12) == 1);
    puts("SF57 timers: callbacks, shared clocks, PWM, capture storm, encoder, ITR and weak pulls PASS");
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "timer.c"
    exe = path.with_suffix("")
    path.write_text("\n".join([pre, headers, model, driver, checks]))
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Wno-unused-parameter", "-Wno-unused-function", "-Werror",
                    str(path), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
