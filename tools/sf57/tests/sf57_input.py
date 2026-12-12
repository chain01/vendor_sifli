"""Compile the real SF57 board input worker against a fake ADC and I2C bus."""
from pathlib import Path
import os
import subprocess
import tempfile

board = Path(__file__).resolve().parents[5] / (
    'vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi')
driver = (board / 'src/sf57_input.c').read_text()
driver += '\n#ifdef CONFIG_SF57_EPD_INPUT\n' + (
    board / 'src/sf57_epd_input.c').read_text() + '\n#endif\n'
# Use the board's public types and all of its state machine, minus OS headers.
driver = '\n'.join(line for line in driver.splitlines() if not line.startswith('#include'))
# Exercise the shell's pixel validation before coordinates enter the driver.
cmd = (board / 'apps/inputtest.c').read_text()
driver += ('\n#ifdef CONFIG_QUICKAPP\n' +
           cmd[cmd.index('static int tap_coordinate('):cmd.index('static int tap(')] +
           '#endif\n')
mock = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "sf57_input.h"
#include "sf57_input_decode.h"
#ifdef CONFIG_SF57_EPD_INPUT
#include "sf57_epd_input.h"
#define CONFIG_SF57_I2C2_FREQ 400000
#endif

#define OK 0
#define CONFIG_SF57_I2C1_FREQ 100000
#define I2C_M_NOSTOP 1
#define I2C_M_READ 2
#define TOUCH_POS_VALID 0x10
#define TOUCH_ID_VALID 0x08
#define TOUCH_DOWN 1
#define TOUCH_MOVE 2
#define TOUCH_UP 4
#define XK_Left 1
#define XK_Return 2
#define XK_Right 3
#define KEYBOARD_PRESS 0
#define KEYBOARD_RELEASE 1
#define LPWORK 0
#define LOG_WARNING 4
#define syslog(...) ((void)0)
#define MSEC2TICK(n) (n)
#define TICK2MSEC(n) (n)
#define clock_systime_ticks() 1234
typedef int mutex_t;
#define NXMUTEX_INITIALIZER 0
static int nxmutex_lock(int *m) { assert(!*m); *m = 1; return 0; }
static void nxmutex_unlock(int *m) { assert(*m); *m = 0; }
static int nxsig_usleep(int us) { assert(us > 0); return 0; }
struct work_s { void (*run)(void *); };
struct i2c_master_s {int n;};
struct gpio_dev_s {int n;};
struct i2c_msg_s {int frequency,addr,flags; uint8_t *buffer; int length;};
struct touch_lowerhalf_s {uint8_t maxpoint; void *priv;};
struct keyboard_lowerhalf_s {int n;};
struct touch_sample_s {int npoints; struct {int x,y,id,flags;} point[1];};
static int attempts, fault, err = -EIO, adc = 684, registered, irq_ret;
static int touch_log[32], key_log[32], nt, nk;
static uint8_t report[SF57_FRAME_BYTES];

#ifdef CONFIG_SF57_EPD_INPUT
static struct i2c_master_s touch_bus;
static uint8_t chip_id=0x54, mode;
static int writes, gpio_steps, drop_write, mode_pending;
static struct i2c_master_s *sf57_i2c_initialize(int bus) {
    assert(bus == 2 && gpio_steps >= 3); return &touch_bus;
}
static void up_udelay(int us) {assert(us >= 100);}
static int sf57_pinmux_set_input(int pin) {
    assert(pin==2 && !gpio_steps); return 0;
}
static int sf57_pinmux_set_output(int pin, bool high) {
    if(gpio_steps == 1) assert(pin==5 && high);
    else {
        assert(pin==1 && high==(gpio_steps>0 && !(gpio_steps%2)));
        if(!high) mode=0;
    }
    gpio_steps++;
    return 0;
}
#endif

static int I2C_TRANSFER(struct i2c_master_s *bus, struct i2c_msg_s *m, int n) {
#ifdef CONFIG_SF57_EPD_INPUT
    assert(bus == &touch_bus && m[0].frequency == CONFIG_SF57_I2C2_FREQ);
    if(n == 1) {
        assert(m[0].addr==0x38 && !m[0].flags && m[0].length==2);
        assert(m[0].buffer[0]==0xa4 && m[0].buffer[1]==1);
        if(!drop_write) mode_pending=2; /* delayed G_MODE readback */
        writes++;
        return 0;
    }
    assert(m[1].frequency == CONFIG_SF57_I2C2_FREQ);
#endif
    assert(bus && n == 2 && m[0].addr == 0x38 && m[1].addr == 0x38);
    assert(m[0].flags == I2C_M_NOSTOP && m[1].flags == I2C_M_READ);
    attempts++;
    if(fault) { fault--; return err; }
    switch(*m[0].buffer) {
#ifdef CONFIG_SF57_EPD_INPUT
    case 0xa3:
        assert(m[1].length==1); m[1].buffer[0]=chip_id; break;
    case 0xa4:
        if(mode_pending && !--mode_pending) mode=1;
        assert(m[1].length==1); m[1].buffer[0]=mode; break;
    case 0x02: assert(m[1].length==5); memcpy(m[1].buffer,report+1,5); break;
#else
    case 0xa3: *m[1].buffer = 0x64; break;
    case 0x9f: *m[1].buffer = 0x56; break;
    case 0x02: *m[1].buffer = report[1]; break;
    case 0x01: assert(m[1].length == sizeof(report)); memcpy(m[1].buffer,report,sizeof(report)); break;
#endif
    default: assert(0);
    }
    return 0;
}
static int last_x, last_y;
static void touch_event(void *p, struct touch_sample_s *s) {
    last_x = s->point[0].x;
    last_y = s->point[0].y;
    assert(p && s->npoints==1 && nt < 32);
    assert(s->point[0].x < SF57_TOUCH_WIDTH && s->point[0].y < SF57_TOUCH_HEIGHT);
    touch_log[nt++] = s->point[0].flags & 7;
}
static void keyboard_event(struct keyboard_lowerhalf_s *k,int code,int type) {
    assert(k && nk < 32);
    key_log[nk++] = type == KEYBOARD_PRESS ? code : -code;
}
static int sf57_gpadc_key_read(void) { return adc; }
static void sf57_gpadc_key_init(void) {}
#ifndef CONFIG_SF57_EPD_INPUT
static int sf57_ribbon_reset(struct i2c_master_s *bus,int mask,int delay) {
    assert(bus && mask == 0x40 && delay >= 80000); return 0;
}
#endif
static int keyboard_register(struct keyboard_lowerhalf_s *k,const char *path,int n) {
    assert(k && !strcmp(path,"/dev/kbd0") && n >= 6); registered++; return 0;
}
static int touch_register(struct touch_lowerhalf_s *t,const char *path,int n) {
    assert(t && !strcmp(path,"/dev/input0") && n >= 8); t->priv=t; registered++; return 0;
}
static int sf57_gpio_falling(int pin,int (*cb)(struct gpio_dev_s *,uint8_t)) {
#ifdef CONFIG_SF57_EPD_INPUT
    assert(pin == 2 && cb);
#else
    assert(pin == 20 && cb);
#endif
    return irq_ret;
}
static int work_available(struct work_s *w) { return !w->run; }
static int work_queue(int q,struct work_s *w,void (*fn)(void*),void *arg,int ticks) {
    assert(!q && !arg && !w->run && (ticks == 0 || ticks == 10)); w->run=fn; return 0;
}
'''
cases = r'''
static void run(struct work_s *w) {
    void (*fn)(void*) = w->run; assert(fn); w->run=NULL; fn(NULL);
}
static void scans(int n) { while(n--) run(&g_scan); }
static void contact(int slot, int ev, int id, int x, int y) {
    uint8_t *v = report + 2 + 6*slot;
    v[0]=(ev<<6)|(x>>8); v[1]=x; v[2]=(id<<4)|(y>>8); v[3]=y;
}
static void keys(int raw,int n) { adc=raw; while(n--) read_keys(); }

int main(int argc, char **argv) {
    if (argc > 1) irq_ret=-1;
#ifdef CONFIG_SF57_EPD_INPUT
    if(argc>1 && !strcmp(argv[1],"stuck")) {
        drop_write=1;
        assert(sf57_epd_input_initialize()==-EIO && writes==4);
        assert(!g_status.online && g_status.last_error==-EIO && !g_status.recovered);
        scans(RETRY_SCANS);
        assert(!g_status.online && !g_status.frames && g_status.samples==RETRY_SCANS);
        puts("PASS persistent G_MODE fault never reports online and keys stay live");
        return 0;
    }
    fault=2;
    assert(!sf57_epd_input_initialize() && g_status.chip==0x54);
    assert(!fault && g_status.recovered==1 && !g_status.last_error);
    assert(!sf57_epd_input_initialize() && registered==2 && gpio_steps==3);
    uint8_t read_id, read_mode, raw[5];
    memset(report,0xff,sizeof(report));
    assert(!sf57_epd_touch_probe(&read_id, &read_mode,raw));
    assert(!memcmp(raw,report+1,sizeof(raw)));
    assert(read_id==chip_id && read_mode==1 && writes==1);
    puts("PASS FT5446 I2C2 power/reset, trigger read-back and read-only probe");
#else
    struct i2c_master_s bus={0};
    assert(!sf57_input_initialize(&bus) && g_status.chip==0x6456);
    assert(!sf57_input_initialize(&bus) && registered==2);
#endif
    assert(g_status.irq_enabled == (irq_ret == 0));
    scans(8);
    assert(g_keys.offset==684 && !nk && !nt && g_status.online && !g_status.invalid);
#ifdef CONFIG_QUICKAPP
    assert(!sf57_input_tap() && g_status.tap_up_ms==1234);
    assert(nt==2 && touch_log[0]==TOUCH_DOWN && touch_log[1]==TOUCH_UP);
    assert(last_x==195 && last_y==225 && !nk && !g_status.downs && !g_status.ups);
    g_status.pressed=true;
    assert(sf57_input_tap()==-EBUSY && nt==2);
    assert(sf57_input_tap_at(1,2)==-EBUSY && nt==2);
    g_status.pressed=false;
    g_status.key=2;
    assert(sf57_input_tap_at(1,2)==-EBUSY && nt==2);
    g_status.key=0;
    nt=0;
    puts("PASS QuickApp center tap and busy input rejection");
    const char *bad[]={"","-0","-1","+1"," 1","1 ","2.0","10x","390",
                       "65536","4294967296","18446744073709551616",NULL};
    for(int i=0;bad[i];i++) assert(tap_coordinate(bad[i],SF57_TOUCH_WIDTH)<0);
    assert(tap_coordinate("450",SF57_TOUCH_HEIGHT)<0);
    assert(tap_coordinate("007",SF57_TOUCH_WIDTH)==7);
    assert(sf57_input_tap_at(390,449)==-EINVAL && !nt);
    assert(sf57_input_tap_at(389,450)==-EINVAL && !nt);
    assert(sf57_input_tap_at(UINT16_MAX,0)==-EINVAL && !nt);
    assert(!sf57_input_tap_at(0,0) && !last_x && !last_y);
    assert(!sf57_input_tap_at(tap_coordinate("389",SF57_TOUCH_WIDTH),
                              tap_coordinate("449",SF57_TOUCH_HEIGHT)));
    assert(nt==4 && last_x==389 && last_y==449);
    for(int i=0;i<4;i+=2)
        assert(touch_log[i]==TOUCH_DOWN && touch_log[i+1]==TOUCH_UP);
    assert(!nk && !g_status.downs && !g_status.ups && !g_status.pressed);
    nt=0;
    puts("PASS QuickApp pixel taps, decimal parsing and bounds");
#endif
    report[1]=1; contact(0,0,1,0,0);
    if(irq_ret) scans(1);
    else {
        int old=attempts;
        touch_irq(NULL,FT_INT); touch_irq(NULL,FT_INT);
        assert(attempts==old && g_irqs==2);
        run(&g_irqwork);
    }
    assert(nt==1 && touch_log[0]==TOUCH_DOWN);
    scans(3); assert(nt==1);
#ifdef CONFIG_SF57_EPD_INPUT
    report[1]=2; contact(0,2,1,389,449);
    scans(1); assert(nt==2 && touch_log[1]==TOUCH_MOVE && g_status.x==389 && g_status.y==449);
    memset(report,0xff,sizeof(report)); scans(1);
    assert(nt==3 && touch_log[2]==TOUCH_UP && !g_status.invalid);
    report[1]=1; contact(0,0,2,80,90);
#else
    report[1]=2; contact(0,0,2,80,90); contact(1,2,1,389,449);
    scans(1); assert(nt==2 && touch_log[1]==TOUCH_MOVE && g_status.x==389 && g_status.y==449);
    report[1]=1; scans(1); assert(nt==3 && touch_log[2]==TOUCH_UP);
#endif
    scans(IDLE_SCANS); assert(nt==4 && touch_log[3]==TOUCH_DOWN && g_status.x==80);
    contact(0,1,2,4095,4095); scans(1); assert(nt==5 && touch_log[4]==TOUCH_UP);
    report[1]=0; scans(IDLE_SCANS); assert(nt==5);
    unsigned recovered=g_status.recovered;
    contact(0,0,0,150,180); report[1]=1; fault=1; scans(IDLE_SCANS);
    assert(nt==6 && g_status.recovered==recovered+1 && g_status.bus_errors==1 && !g_status.dropped);
    fault=2; scans(1); assert(nt==6 && g_status.dropped==1 && g_status.pressed);
    err=-ETIMEDOUT; fault=2; scans(2);
    assert(nt==7 && touch_log[6]==TOUCH_UP && !g_status.online && g_status.dropped==3);
    report[1]=0; scans(RETRY_SCANS);
    assert(g_status.online && !g_status.pressed && g_status.samples>100 && nt==7);
    puts("PASS primary tracking, release, transient retry, bus loss and re-probe");
    err=-ENXIO; fault=8; g_wait=1;
    scans(3); assert(!g_status.online && !g_resetting);
    scans(2*CONFIRM_SCANS); assert(g_resetting && !fault);
    int adc_before=g_status.samples;
    scans(3); assert(g_status.samples==adc_before+3);
    run(&g_resetwork); scans(1);
    assert(g_status.online && g_status.resets==1 && !g_resetting && !g_misses);
    puts("PASS touch-only reset with ongoing key scans");
    struct sf57_pointer_s p={0};
#ifdef CONFIG_SF57_EPD_INPUT
    assert(gpio_steps==5 && writes==2);
    uint16_t found;
    chip_id=0xff; mode=0;
    assert(sf57_epd_touch_configure(&touch_bus, &found)==-ENODEV && writes==2);
    chip_id=0x54; drop_write=1;
    assert(sf57_epd_touch_configure(&touch_bus, &found)==-EIO && writes==3);
    report[1]=0x10; assert(sf57_decode_touch(&p,report)==SF57_NONE);
    report[1]=5; contact(0,0,1,683,1215);
    assert(sf57_decode_touch(&p,report)==SF57_DOWN && p.x==683 && p.y==1215);
    assert(SF57_TOUCH_WIDTH==684 && SF57_TOUCH_HEIGHT==1216);
    report[1]=1; contact(0,3,1,10,10); assert(sf57_decode_touch(&p,report)==SF57_UP);
    contact(0,2,15,10,10); assert(sf57_decode_touch(&p,report)==SF57_NONE);
#else
    assert(SF57_TOUCH_WIDTH==390 && SF57_TOUCH_HEIGHT==450);
    for(unsigned i=3;i<=15;i++) {report[1]=i; assert(sf57_decode_touch(&p,report)==SF57_INVALID);}
    report[1]=1; contact(0,3,1,10,10); assert(sf57_decode_touch(&p,report)==SF57_INVALID);
    contact(0,2,15,10,10); assert(sf57_decode_touch(&p,report)==SF57_INVALID);
#endif
    for(unsigned x=0;x<4096;x++) {
        contact(0,0,1,x,449); p.pressed=false;
        assert(sf57_decode_touch(&p,report)==(x<SF57_TOUCH_WIDTH ? SF57_DOWN : SF57_INVALID));
        contact(0,0,1,389,x); p.pressed=false;
        assert(sf57_decode_touch(&p,report)==(x<SF57_TOUCH_HEIGHT ? SF57_DOWN : SF57_INVALID));
    }
    puts("PASS all 12-bit X/Y values, invalid contact counts, ID and event flags");
    for(unsigned mv=0;mv<=3500;mv++) {
        unsigned expect=(mv>=2783 && mv<=3163)?1:(mv>=2388 && mv<=2768)?2:
                        (mv>=1995 && mv<=2375)?3:0;
        assert(sf57_decode_key(mv,0)==expect);
    }
    assert(sf57_decode_key(2780,1)==1 && sf57_decode_key(2780,0)==0);
    keys(3468,2); keys(684,1); assert(nk==0);
    keys(3468,5); keys(3098,3); keys(2730,3); keys(-ETIMEDOUT,2); assert(nk==5);
    keys(-ETIMEDOUT,1); assert(nk==6 && g_status.adc_errors==3 && !g_status.key);
    for(int i=0;i<3;i++) assert(key_log[2*i]==i+1 && key_log[2*i+1]==-(i+1));
    struct sf57_keys_s k={0};
    for(int i=0;i<20;i++) assert(sf57_decode_key(sf57_key_mv(&k,3606),0)==1);
    assert(!k.offset);
    for(int i=0;i<8;i++) sf57_key_mv(&k,(i&1)?680:720);
    assert(!k.offset);
    for(int i=0;i<8;i++) sf57_key_mv(&k,(i&1)?683:685);
    assert(k.offset==684);
    puts("PASS all 3501 mV levels, hysteresis, transitions, ADC timeouts and idle calibration");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    p = Path(tmp) / 'worker.c'
    p.write_text(mock + '\n' + driver + '\n' + cases)
    exe = p.with_suffix('')
    for extra in ([], ['-DCONFIG_SF57_SDCARD=1'],
                  ['-DCONFIG_SF57_BOARD_INPUT=1', '-DCONFIG_QUICKAPP=1'],
                  ['-DCONFIG_SF57_SDCARD=1', '-DCONFIG_SF57_EPD_INPUT=1']):
        subprocess.run([os.environ.get('CC','cc'), '-std=c11', '-Wall', '-Werror', *extra,
                    '-I', board / 'include', '-I', board / 'src', p, '-o', exe], check=True)
        for mode in ['interrupt', 'fallback']:
            print(f'Test {mode} {extra}', flush=True)
            subprocess.run([exe] + ([] if mode == 'interrupt' else [mode]), check=True)
        if '-DCONFIG_SF57_EPD_INPUT=1' in extra:
            subprocess.run([exe, 'stuck'], check=True)
