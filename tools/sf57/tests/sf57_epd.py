"""Run the real DevKit-EPD framebuffer on a simulated I2C, GPIO and TCON."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

vendor = Path(__file__).resolve().parents[5] / "vendor/sifli"
board = vendor / "boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"
chip = vendor / "chips/sf32lb57x/include"
config = (board / "configs/epd/defconfig").read_text()
assert re.search(r"^CONFIG_SF57_EPD_VCOM_MV=1500$", config, re.M)

test = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <arch/board/sf57_epd.h>
#include <arch/chip/tcon.h>

#define OK 0
#define FB_FMT_Y8 1
#define NXMUTEX_INITIALIZER 0
#define MSEC2TICK(n) (n)
#define TICK2USEC(n) ((n)*1000)
#define I2C_M_NOSTOP 1
#define I2C_M_READ 2
#define CONFIG_SF57_I2C1_FREQ 400000
#define CONFIG_SF57_EPD_VCOM_MV 1500

typedef int mutex_t;
struct i2c_master_s { int port; };
struct i2c_msg_s { int frequency, addr, flags; uint8_t *buffer; int length; };
struct fb_videoinfo_s { int fmt, xres, yres, nplanes; };
struct fb_planeinfo_s {
    uint8_t *fbmem;
    unsigned fblen, stride, bpp, xres_virtual, yres_virtual;
};
struct fb_area_s { uint16_t x, y, w, h; };
struct fb_vtable_s {
    int (*getvideoinfo)(struct fb_vtable_s *, struct fb_videoinfo_s *);
    int (*getplaneinfo)(struct fb_vtable_s *, int, struct fb_planeinfo_s *);
    int (*updatearea)(struct fb_vtable_s *, const struct fb_area_s *);
};

enum { W=684, H=1216, N=W*H };
enum { NONE, NOMEM, REGFAIL, PERF, BEGIN, PINMUX, NOID, BADID, WRITE,
       MISMATCH, NOPOWER, POWERLOSS, PGIO, FRAME };
static int fault, allocations, locked, perf, active;
static struct fb_vtable_s *device;
static struct i2c_master_s bus = {1};
static _Alignas(32) uint8_t memory[2*N];
static uint8_t sent[N], codes[256], pins[58], light[8];
static unsigned frames, cleans, begins, powers, vcoms, wakes, writes, checked;
static unsigned light_writes, light_fail, pg_reads, delays, pulsed, good;
static unsigned fail_at=2;
static clock_t now, woke_at, vcom_at, dropped_at, down_at;
static const uint8_t mux[58] = {
    [24]=123,[25]=125,[26]=126,[27]=124,[28]=127,[29]=128,
    [30]=129,[31]=130,[32]=131,[33]=132,[37]=133,[38]=134,[40]=122,[41]=121
};

static int nxmutex_lock(int *m) { assert(!*m && !locked); *m=locked=1; return 0; }
static void nxmutex_unlock(int *m) { assert(*m && locked); *m=locked=0; }
static int sf57_perf_lock(void) {
    assert(locked && !perf);
    if (fault==PERF) return -EBUSY;
    perf=1; return 0;
}
static void sf57_perf_unlock(void) {
    assert(perf && !active && !pins[42] && !pins[43] && !pins[44]);
    perf=0;
}
static clock_t clock_systime_ticks(void) { return now; }
static int nxsig_usleep(unsigned us) {
    assert(us>0);
    if (++delays%3==1) return -EINTR;
    now+=us/1000;
    return 0;
}
static void up_udelay(unsigned us) {
    if (us==1) { assert(!pins[39]); pulsed=1; }
    else assert(us>=20 && !active);
}
static void *kmm_memalign(unsigned align, unsigned size) {
    assert(align==32 && size==sizeof(memory));
    if (fault==NOMEM) return NULL;
    assert(!allocations);
    ++allocations; return memory;
}
static void kmm_free(void *p) { assert(p==memory && allocations==1); --allocations; }
static int fb_register_device(int display,int plane,struct fb_vtable_s *fb) {
    struct fb_videoinfo_s v;
    struct fb_planeinfo_s p;
    assert(!display && !plane && !device);
    assert(!fb->getvideoinfo(fb,&v) && v.xres==W && v.yres==H);
    assert(v.nplanes==1 && v.fmt==FB_FMT_Y8);
    assert(fb->getplaneinfo(fb,1,&p)==-EINVAL);
    assert(!fb->getplaneinfo(fb,0,&p) && p.fbmem==memory && p.fblen==N);
    assert(p.stride==W && p.bpp==8 && p.xres_virtual==W && p.yres_virtual==H);
    memset(p.fbmem,0,N); /* NuttX clears the plane during registration. */
    if (fault==REGFAIL) return -EEXIST;
    device=fb;
    return 0;
}

static int sf57_pinmux_set_input(unsigned pin) {
    assert(pin<58 && mux[pin]); pins[pin]=2; return 0;
}
static int sf57_pinmux_set_freeio(unsigned pin,unsigned fn,unsigned pull) {
    assert(pin<58 && mux[pin]==fn && pins[pin]==2 && !pull);
    if (fault==PINMUX && pin==37) return -EINVAL;
    pins[pin]=fn; return 0;
}
static int sf57_pinmux_set_output(unsigned pin,bool high) {
    assert(pin<58);
    switch(pin) {
    case 42:
        assert(!pins[43] && !pins[44]);
        if (high) {
            ++wakes;
            woke_at=now;
            writes=checked=pg_reads=good=0;
        } else if (down_at) {
            assert(now-down_at>=150);
            down_at=0;
        }
        break;
    case 44:
        assert(!pins[43]);
        if (high) {
            assert(pins[42] && active && checked==7);
            for(unsigned p=0;p<58;++p) if (mux[p]) assert(pins[p]==mux[p]);
            ++powers;
        } else if (pins[44]) {
            assert(!active && (!dropped_at || now-dropped_at>=10));
            down_at=now;
        }
        break;
    case 43:
        if (high) {
            assert(pins[42] && pins[44] && good);
            ++vcoms; good=0; vcom_at=now;
        } else if (pins[43]) {
            assert(!active && !pins[39] && !pins[26]);
            dropped_at=now;
        }
        break;
    case 39:
        if (high) assert(active && pulsed && pins[43]);
        break;
    case 53: break;
    default: assert(mux[pin] && !high); /* Never touch PA34/35/36/52. */
    }
    pins[pin]=high;
    return 0;
}

static int I2C_TRANSFER(struct i2c_master_s *b,struct i2c_msg_s *m,int count) {
    /* Only these volatile TPS commands are allowed. VCOM2.PROG stays zero. */
    static const uint8_t regs[]={9,10,11,12,2,3,4};
    static const uint8_t vals[]={0xb1,0,0x4e,0x84,3,150,0};
    assert(locked && b==&bus && m[0].frequency==400000);
    uint8_t reg=m[0].buffer[0];
    if (count==1) {
        assert(!m[0].flags && m[0].length==2);
        uint8_t val=m[0].buffer[1];
        if (m[0].addr==0x36) {
            assert(pins[53] && reg<sizeof(light));
            if (++light_writes==light_fail) return -ENXIO;
            light[reg]=val;
            return 0;
        }
        assert(m[0].addr==0x68 && pins[42] && !pins[44]);
        assert(writes==checked && writes<7 && regs[writes]==reg && vals[writes]==val);
        if (fault==WRITE && reg==3) return -ENXIO;
        ++writes;
        return 0;
    }
    assert(count==2 && pins[42] && now-woke_at>=10);
    assert(m[0].addr==0x68 && m[1].addr==0x68 && m[1].frequency==400000);
    assert(m[0].length==1 && m[1].length==1);
    assert(m[0].flags==I2C_M_NOSTOP && m[1].flags==I2C_M_READ);
    uint8_t *out=m[1].buffer;
    if (reg==0x10) {
        assert(!writes && !pins[44]);
        if (fault==NOID) return -ENXIO;
        *out=fault==BADID ? 0xff : 0x65;
    } else if (reg==0x0f) {
        assert(pins[44] && ++pg_reads<1000);
        if (fault==PGIO) return -EIO;
        /* Delay PG by one poll, or lose a rail during the second frame. */
        good=pg_reads>1 && fault!=NOPOWER && !(fault==POWERLOSS && frames==1);
        *out=good ? 0xfa : 0xf8;
    } else {
        assert(checked<writes && regs[checked]==reg);
        *out=vals[checked++];
        if (fault==MISMATCH && reg==4) *out^=1;
    }
    return 0;
}

int sf57_tcon_begin(const uint8_t *pixels) {
    assert(perf && !active && pixels==memory+N && !((uintptr_t)pixels&31));
    ++begins;
    if (fault==BEGIN) return -EBUSY;
    active=1;
    return 0;
}
void sf57_tcon_clean(const uint8_t *pixels) {
    assert(active && pixels==memory+N && pins[43]);
    memcpy(sent,pixels,N); ++cleans;
}
int sf57_tcon_frame(uint8_t code) {
    assert(active && cleans && now-vcom_at>=10 && pins[43] && pins[39]);
    assert(pulsed && good && frames<sizeof(codes));
    good=pulsed=0;
    if (fault==FRAME && frames==fail_at) return -ETIMEDOUT;
    codes[frames++]=code; return 0;
}
void sf57_tcon_end(void) {
    assert(active && !pins[39] && !pins[26]); active=0;
}

#include "sf57_epd.c"

static void parked(void) {
    assert(!locked && !perf && !active);
    for(unsigned i=0;i<58;++i) if (i!=53) assert(!pins[i]);
}
static struct sf57_epd_status_s status(void) {
    struct sf57_epd_status_s s;
    assert(!sf57_epd_status(&s,false));
    return s;
}
static void expect_run(unsigned *pos,unsigned length,int code) {
    for(unsigned i=0;i<length;++i) assert(*pos<frames && codes[(*pos)++]==code);
}
static void check_wave(bool init,bool du) {
    unsigned pos=0;
    assert(cleans==(unsigned)init+du);
    if (init) {
        expect_run(&pos,INIT_N,0x55); expect_run(&pos,3,0);
        expect_run(&pos,INIT_N,0xaa); expect_run(&pos,2,0);
    }
    if (du) { expect_run(&pos,DU_N,0x18); expect_run(&pos,2,0); }
    assert(pos==frames);
}
static int draw(unsigned x,unsigned y,unsigned w,unsigned h) {
    struct fb_area_s r={x,y,w,h};
    frames=cleans=0;
    int rc=device->updatearea(device,&r);
    parked();
    return rc;
}
static void test_startup(void) {
    struct sf57_epd_status_s s;
    assert(sf57_epd_initialize(NULL)==-ENODEV);
    assert(sf57_epd_light(10)==-ENODEV && sf57_epd_status(&s,true)==-ENODEV);
    fault=NOMEM; assert(sf57_epd_initialize(&bus)==-ENOMEM);
    fault=REGFAIL; assert(sf57_epd_initialize(&bus)==-EEXIST && !allocations);
    fault=NONE; assert(!sf57_epd_initialize(&bus) && device);
    assert(sf57_epd_status(NULL,true)==-EINVAL);
    assert(!wakes && !status().known);
    for(unsigned i=0;i<N;++i) assert(memory[i]==255 && memory[N+i]==3);
    assert(!sf57_epd_status(&s,true) && s.pmic==0x65); parked();
    fault=BADID; assert(sf57_epd_status(&s,true)==-ENODEV && !s.pmic); parked();
    fault=NOID; assert(sf57_epd_status(&s,true)==-ENXIO && !s.pmic); parked();
    fault=NONE;
    assert(!writes && !powers && !vcoms && !begins);
    puts("PASS registration rollback, white Y8 fb0 and low-voltage-only probe");
}
static void test_pixels(void) {
    assert(device->updatearea(device,NULL)==-EINVAL);
    assert(draw(0,0,0,1)==-EINVAL && draw(0,0,1,0)==-EINVAL);
    assert(draw(W-1,H-1,2,1)==-EINVAL && draw(0,H-1,1,2)==-EINVAL);
    assert(draw(65535,0,2,1)==-EINVAL && !begins);
    assert(!draw(0,0,W,H)); check_wave(true,false);
    assert(status().known && status().updates==1 && status().clears==1);
    assert(status().frames==frames && powers==1 && vcoms==1);
    memory[0]=127; memory[W-1]=0; memory[N-W]=0; memory[N-1]=0;
    memory[W+1]=128; memory[W+2]=1;
    assert(!draw(0,0,3,2)); check_wave(false,true);
    for(unsigned i=0;i<N;++i) {
        bool black=(i==N-H || i==N-3*H+1);
        assert(sent[i]==(black ? 2 : 3)); /* white->black or white->white */
    }
    unsigned prev=begins;
    assert(!draw(0,0,3,2) && begins==prev && !frames && status().updates==2);
    memory[0]=128;
    assert(!draw(0,0,W,H)); check_wave(false,true);
    assert(sent[N-H]==1 && sent[N-3*H+1]==0); /* black->white and black->black */
    assert(sent[0]==2 && sent[N-1]==2 && sent[H-1]==2 && sent[N-2*H+1]==3);
    memset(memory,255,N); assert(!draw(0,0,W,H)); check_wave(false,true);
    for(unsigned i=3;i<24;i++) {
        memory[0]^=255; assert(!draw(0,0,1,1)); check_wave(false,true);
    }
    assert(status().clears==1);
    memory[1]=0;
    assert(!draw(1,0,1,1)); check_wave(true,true);
    assert(status().clears==2 && sent[N-H]==2 && sent[N-2*H]==2);
    puts("PASS portrait rotation, all transitions, clipped changes, no-op and periodic INIT");
}
static void test_faults(void) {
    static const int errors[]={-EBUSY,-EBUSY,-EINVAL,-ENXIO,-ENODEV,-ENXIO,
                               -EIO,-ETIMEDOUT,-EHOSTDOWN,-EIO,-ETIMEDOUT};
    for(int f=PERF;f<=FRAME;++f) {
        struct sf57_epd_status_s old=status();
        unsigned p=powers,c=vcoms;
        fault=f;
        memory[N-1]^=255;
        int rc=draw(W-1,H-1,1,1);
        assert(rc==errors[f-PERF]);
        struct sf57_epd_status_s s=status();
        assert(!s.known && s.errors==old.errors+1 && s.last_error==rc);
        assert(s.updates==old.updates && s.frames==old.frames+frames);
        if (f<=MISMATCH) assert(powers==p);
        if (f!=POWERLOSS && f!=FRAME) assert(vcoms==c && !frames);
        if (f==NOPOWER) assert(pg_reads>=2 && pg_reads<=61);
        if (f==POWERLOSS) assert(frames==1);
        if (f==FRAME) assert(frames==2);
        /* Retry an unrelated clean rectangle. The failed change must persist. */
        fault=NONE;
        assert(!draw(4,4,1,1)); check_wave(true,true);
        assert(sent[H-1]==(memory[N-1] ? 3 : 2));
        s=status();
        assert(s.known && !s.last_error && s.updates==old.updates+1);
        assert(s.clears==old.clears+1 && s.errors==old.errors+1);
    }
    puts("PASS volatile -1500 mV, ordered shutdown, 11 injected failures and INIT recovery");
}
static void test_interrupted_recovery(void) {
    struct sf57_epd_status_s old=status();
    fault=FRAME;
    memory[W]=0;
    assert(draw(0,1,1,1)==-ETIMEDOUT && cleans==1);
    /* Lose a frame in INIT itself, then in DU immediately after a full INIT. */
    assert(draw(4,4,1,1)==-ETIMEDOUT && codes[0]==0x55);
    assert(!status().known && status().clears==old.clears);
    fail_at=2*INIT_N+5+1;
    assert(draw(4,4,1,1)==-ETIMEDOUT && cleans==2 && codes[frames-1]==0x18);
    assert(!status().known && status().clears==old.clears+1);
    fault=NONE;
    assert(!draw(4,4,1,1)); check_wave(true,true);
    assert(sent[N-H+1]==2 && status().known && status().updates==old.updates+1);
    assert(status().errors==old.errors+3 && status().clears==old.clears+2);
    puts("PASS interrupted INIT and interrupted post-INIT DU preserve desired pixels");
}
static void test_light(void) {
    unsigned before=powers;
    for(unsigned i=1;i<=6;i++) {
        light_writes=0; light_fail=i;
        assert(sf57_epd_light(35)==-ENXIO && !pins[53] && !status().light);
        assert(light_writes==i);
    }
    light_fail=light_writes=0;
    assert(!sf57_epd_light(100) && pins[53] && status().light==100);
    assert(light_writes==6 && light[2]==0x15 && light[3]==0x9e && light[5]==0x40);
    assert((light[7]*8+light[6])==553);
    assert(sf57_epd_light(101)==-EINVAL && status().light==100);
    assert(!sf57_epd_initialize(&bus) && allocations==1 && pins[53]);
    struct i2c_master_s other={2};
    assert(sf57_epd_initialize(&other)==-EBUSY && allocations==1 && pins[53]);
    assert(!sf57_epd_light(1) && light_writes==9 && light[6]==1 && !light[7]);
    light_fail=11;
    assert(sf57_epd_light(50)==-ENXIO && !pins[53] && !status().light);
    assert(!sf57_epd_light(10) && pins[53] && !sf57_epd_light(0));
    assert(!pins[53] && !status().light && powers==before);
    parked();
    puts("PASS front-light limits, write faults, repeated board init and recovery");
}
int main(void) {
    test_startup();
    test_pixels();
    test_faults();
    test_interrupted_recovery();
    test_light();
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for header in ("nuttx/config.h", "nuttx/arch.h", "nuttx/clock.h", "nuttx/kmalloc.h",
                   "nuttx/mutex.h", "nuttx/signal.h", "nuttx/video/fb.h",
                   "arch/chip/perf.h", "arch/chip/peripherals.h"):
        path = root / header
        path.parent.mkdir(exist_ok=True, parents=True)
        path.touch()
    (root / "arch/board").symlink_to(board / "include")
    (root / "arch/chip/tcon.h").symlink_to(chip / "tcon.h")
    source = root / "epd_test.c"
    source.write_text(test)
    exe = root / "epd_test"
    for temp, init, du in [(28, 18, 18), (0, 72, 72), (30, 15, 18), (38, 12, 12)]:
        print(f"Testing E0470A03 at {temp} C", flush=True)
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror", "-O1",
                        "-I", root, "-I", board / "src", f"-DCONFIG_SF57_EPD_TEMP_C={temp}",
                        f"-DINIT_N={init}", f"-DDU_N={du}", source, "-o", exe], check=True)
        subprocess.run([exe], check=True)
