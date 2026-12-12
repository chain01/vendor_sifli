"""Run the LCD/EPD TF drivers against a register model and the NuttX SDIO API."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
vendor = src / "vendor/sifli"
chip = vendor / "chips/sf32lb57x"
board = vendor / "boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"


def body(file):
    return re.sub(r'^#\s*include.*$', '', file.read_text(), flags=re.M)


preamble = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#define CONFIG_SF57_SDCARD 1
#ifdef CONFIG_SF57_BOARD_EPD
#define CONFIG_SF57_SDCARD_CLK_PIN 47
#define CONFIG_SF57_SDCARD_CMD_PIN 48
#define CONFIG_SF57_SDCARD_D0_PIN 49
#define HOST_BIT (1u << 5)
#else
#define CONFIG_SF57_SDCARD_CLK_PIN 8
#define CONFIG_SF57_SDCARD_CMD_PIN 9
#define CONFIG_SF57_SDCARD_D0_PIN 10
#define HOST_BIT (1u << 4)
#endif
#define CONFIG_SCHED_WORKQUEUE 1
#define CONFIG_SCHED_HPWORK 1
#define CONFIG_SDIO_BLOCKSETUP 1
#define FAR
#define CODE
#define OK 0
#define MSEC2TICK(ms) (ms)
#define sf57_hclk_hz() 240000000u
#define syslog(...) ((void)0)
#define up_udelay(n) ((void)(n))
#define up_mdelay(n) ((void)(n))
#define enter_critical_section() 0
#define leave_critical_section(f) ((void)(f))
#define nxmutex_init(m) ((void)(m))
#define NXMUTEX_INITIALIZER 0
#define nxmutex_lock(m) ((void)(m),0)
#define nxmutex_unlock(m) ((void)(m))
typedef int mutex_t;
typedef unsigned irqstate_t;
typedef void (*worker_t)(void *);
static clock_t ticks;
#define clock_systime_ticks() (ticks++)
static uint32_t reg[0xa0100/4], fifo[128];
static unsigned tx, rx, resets, changes, enabled;
static bool grant=true;
#define REG(a) reg[((a)-SF57_RCC)/4]
static uint32_t getreg32(uint32_t a);
static void putreg32(uint32_t x, uint32_t a);
static void modifyreg32(uint32_t a, uint32_t clear, uint32_t set) {
    putreg32((getreg32(a) & ~clear)|set,a);
}
int sf57_pinmux_set_fixed(unsigned, unsigned, uint32_t);
"""

board_mock = r"""
struct work_s { worker_t fn; };
#define LPWORK 1
static unsigned queues;
static int work_queue(int q, struct work_s *w, worker_t fn, void *arg, int delay) {
    assert(q==LPWORK && !arg && delay==(queues ? 200 : 0));
    w->fn=fn;
    queues++;
    return 0;
}
static int mmcsd_slotinitialize(int minor, struct sdio_dev_s *d);
#ifdef CONFIG_SF57_BOARD_EPD
static bool powered, settled, bounce;
static int nxsig_usleep(unsigned us) {
    assert(powered && us>=10000);
    for (unsigned p=45;p<=50;p++) assert(!REG(SF57_PIN_PA(p)));
    settled=true;
    if (bounce) REG(sf57_bank(51)) |= sf57_bit(51);
    return 0;
}
#else
struct i2c_master_s { int input; };
static struct i2c_master_s bus;
static unsigned configured;
int aw9523_lock(void) { return 0; }
void aw9523_unlock(void) {}
int aw9523_update_bits(struct i2c_master_s *b, uint8_t addr,
                       uint8_t reg, uint8_t mask, uint8_t val) {
    assert(b==&bus && addr==0x59 && mask==2 && val==2);
    assert(reg==AW9523_REG_CFG0 || reg==AW9523_REG_LEDMODE0);
    configured |= 1u<<reg;
    return 0;
}
int aw9523_read_reg(struct i2c_master_s *b, uint8_t addr,
                    uint8_t reg, uint8_t *value) {
    assert(b==&bus && addr==0x59 && reg==AW9523_REG_IN0);
    if (b->input<0) return -EIO;
    *value=b->input;
    return 2; /* I2C_TRANSFER may return the completed message count. */
}
#endif
"""

model = r"""
static uint32_t getreg32(uint32_t a) {
    if (a == SF57_SD_FIFO) { assert(rx < 128); return fifo[rx++]; }
    return REG(a);
}
static void putreg32(uint32_t x, uint32_t a) {
    if (a == SF57_SD_FIFO) { assert(tx<128); fifo[tx++]=x; return; }
    if (a == SF57_SD_SR) { REG(a) &= ~x; return; }
    if (a == SF57_SD_CASR && grant) x=2;
    if (a == SF57_RCC_ESR2) enabled |= x;
#ifdef CONFIG_SF57_BOARD_EPD
    if (a==sf57_bank(52)+8 || a==sf57_bank(52)+12) {
        assert(x==sf57_bit(52));
        for (unsigned p=45;p<=50;p++) assert(!REG(SF57_PIN_PA(p)));
        powered=(a==sf57_bank(52)+8);
        settled=false;
    }
    if (a>=SF57_PIN_PA(45) && a<=SF57_PIN_PA(50) && (x&0xff))
        assert(powered && settled);
#endif
    if (a == SF57_RCC+4 && x) {
        assert(x == HOST_BIT);
        ++resets;
        REG(SF57_SD_CASR)=0;
    }
    REG(a)=x;
}
static void changed(void *arg) {
    struct sdio_dev_s *d=arg;
    changes++;
    if (!d->status(d)) d->clock(d,CLOCK_SDIO_DISABLED);
    d->callbackenable(d,d->status(d) ? SDIOMEDIA_EJECTED : SDIOMEDIA_INSERTED);
}
static int mmcsd_slotinitialize(int minor, struct sdio_dev_s *d) {
    assert(minor==0 && d);
#ifdef CONFIG_SF57_BOARD_EPD
    assert(!powered);
#endif
    d->registercallback(d,changed,d);
    d->callbackenable(d,SDIOMEDIA_INSERTED);
    return 0;
}
static void detect(bool inserted, unsigned samples) {
#ifdef CONFIG_SF57_BOARD_EPD
    REG(sf57_bank(51)) = inserted ? 0 : sf57_bit(51);
#else
    bus.input=inserted ? 0xfd : 0xff;
#endif
    while (samples--) g_detect.fn(NULL);
}
static void cmd_ok(struct sdio_dev_s *d, uint32_t cmd, uint32_t flags) {
    uint32_t r1;
    assert(!d->sendcmd(d,cmd,0));
    REG(SF57_SD_SR)=SF57_SD_CMD_DONE|flags;
    REG(SF57_SD_RIR)=cmd&63;
    assert(!d->waitresponse(d,cmd));
    assert(!d->recv_r1(d,cmd,&r1));
}
int main(void) {
    uint8_t a[514], b[514];
    uint32_t rsp[4];
    struct sf57_tf_status_s s;
#ifdef CONFIG_SF57_BOARD_EPD
    assert(SF57_SD_BASE==0x50046000u);
    assert(!sf57_tf_initialize(NULL) && !sf57_tf_initialize(NULL) && queues==1);
    struct sdio_dev_s *d=g_slot;
    assert(REG(SF57_PIN_PA(51))==SF57_PIN_INPUT);
    detect(false,3);
    sf57_tf_status(&s);
    assert(s.ready && !s.present && !s.probing && !powered);
    detect(true,2);
    assert(!powered && !changes);
    bounce=true;
    detect(true,1);
    assert(!powered && !changes);
    bounce=false;
    detect(true,3);
    sf57_tf_status(&s);
    assert(s.ready && s.present && !s.probing && s.errors==1 && powered && settled);
    for(unsigned p=45;p<=50;p++)
        assert(REG(SF57_PIN_PA(p))==(3u|SF57_PIN_INPUT|(1u<<13)|(p==47?0:SF57_PULLUP)));
    for(unsigned p=8;p<=17;p++) assert(!REG(SF57_PIN_PA(p)));
    puts("PASS EPD J1 PA51 debounce, PA52 settling, SDMMC2 mux, Wi-Fi isolation");
#else
    assert(SF57_SD_BASE==0x50045000u);
    assert(sf57_tf_initialize(NULL)==-ENODEV && !queues);
    assert(!sf57_tf_initialize(&bus) && !sf57_tf_initialize(&bus) && queues==1);
    assert(configured==((1u<<AW9523_REG_CFG0)|(1u<<AW9523_REG_LEDMODE0)));
    struct sdio_dev_s *d=g_slot;
    assert(d && !d->status(d));
    for(unsigned p=8;p<=10;p++)
        assert(REG(SF57_PIN_PA(p))==(2u|SF57_PIN_INPUT|(1u<<13)|(p==8?0:SF57_PULLUP)));
    for(unsigned p=45;p<=52;p++) assert(!REG(SF57_PIN_PA(p)));
    assert(d->sendcmd(d,MMCSD_CMD0,0)==-ENODEV);
    detect(true,2);
    bus.input=-1;
    g_detect.fn(NULL);
    detect(true,2);
    assert(!changes);
    detect(true,1);
    sf57_tf_status(&s);
    assert(s.ready && s.present && !s.probing && s.errors==1 && s.width==1);
    puts("PASS LCD J6 AW9523 detect, I2C fault, SDMMC1 mux");
#endif
    assert(!sf57_sdio_initialize(1) && (enabled & (3u<<4))==HOST_BIT);
    sf57_sdio_mediachange(d,true);
    assert(changes==1 && d->status(d)==SDIO_STATUS_PRESENT);
    d->clock(d,CLOCK_IDMODE);
    assert((REG(SF57_SD_CLKCR)>>8)==599 && REG(SF57_SD_PCR)==3);
    assert(sf57_sdio_buswidth()==1);
    assert(!d->sendcmd(d,SD_ACMD41,0x40100000u));
    REG(SF57_SD_SR)=SF57_SD_CMD_DONE|SF57_SD_CMD_CRC_ERROR;
    REG(SF57_SD_RIR)=63;
    REG(SF57_SD_RAR1)=0xc0ff8000u;
    assert(!d->waitresponse(d,SD_ACMD41));
    assert(!d->recv_r3(d,SD_ACMD41,rsp) && rsp[0]==0xc0ff8000u);
    assert(!d->sendcmd(d,MMCSD_CMD9,0));
    REG(SF57_SD_SR)=SF57_SD_CMD_DONE;
    REG(SF57_SD_RAR4)=0x401122u;
    REG(SF57_SD_RAR3)=0x33445566u;
    REG(SF57_SD_RAR2)=0x778899aau;
    REG(SF57_SD_RAR1)=0xbbccddeeu;
    assert(!d->waitresponse(d,MMCSD_CMD9) && !d->recv_r2(d,MMCSD_CMD9,rsp));
    assert(rsp[0]==0x40112233 && rsp[1]==0x44556677 &&
           rsp[2]==0x8899aabb && rsp[3]==0xccddee00);
    puts("PASS active slot, response flags, 400 kHz, R3, CSD packing");
    d->clock(d,CLOCK_SD_TRANSFER_1BIT);
    assert(REG(SF57_SD_CLKCR)>>8==19);
    d->widebus(d,true);
#if defined(CONFIG_SF57_BOARD_EPD) && !defined(CONFIG_SDIO_WIDTH_D1_ONLY)
    const uint32_t mode=1u<<11;
    assert(d->capabilities(d)==SDIO_CAPS_4BIT && sf57_sdio_buswidth()==4);
    d->clock(d,CLOCK_SD_TRANSFER_4BIT);
#else
    const uint32_t mode=0;
    assert(d->capabilities(d)==SDIO_CAPS_1BIT_ONLY && sf57_sdio_buswidth()==1);
#endif
    for(unsigned i=0;i<sizeof(a);i++) a[i]=i*71u;
    memset(b,0,sizeof(b));
    d->waitenable(d,SDIOWAIT_TRANSFERDONE|SDIOWAIT_TIMEOUT|SDIOWAIT_ERROR,260);
    d->blocksetup(d,512,2);
    assert(d->recvsetup(d,b,512)==-EINVAL);
    assert(d->sendcmd(d,MMCSD_CMD25,0)==-ENOTSUP);
    assert(d->sendcmd(d,MMCSD_CMD24,0)==-EINVAL);
    d->blocksetup(d,512,1);
    assert(d->sendsetup(d,a+1,512)==-EINVAL && !tx);
    cmd_ok(d,MMCSD_CMD24,0);
    assert(!d->sendsetup(d,a+1,512) && tx==128);
    assert((REG(SF57_SD_DCR)&(3u<<11))==mode);
    REG(SF57_SD_SR)=SF57_SD_DATA_DONE;
    assert(d->eventwait(d)==SDIOWAIT_TRANSFERDONE);
    assert(!d->recvsetup(d,b+1,512));
    assert((REG(SF57_SD_DCR)&(3u<<11))==mode);
    cmd_ok(d,MMCSD_CMD17,SF57_SD_DATA_DONE);
    assert(d->eventwait(d)==SDIOWAIT_TRANSFERDONE && rx==128);
    assert(!memcmp(a+1,b+1,512) && !b[0] && !b[513]);
    assert(d->eventwait(d)==SDIOWAIT_ERROR);
    puts("PASS unaligned CMD24/CMD17, early DATA_DONE, single block limit");
    rx=0;
    d->blocksetup(d,8,1);
    assert(!d->recvsetup(d,b,8));
    cmd_ok(d,SD_ACMD51,SF57_SD_DATA_CRC_ERROR|SF57_SD_DATA_DONE);
    assert(d->eventwait(d)==SDIOWAIT_ERROR && rx==0);
    assert(!d->recvsetup(d,b,8));
    cmd_ok(d,SD_ACMD51,SF57_SD_DATA_DONE);
    assert(d->eventwait(d)==SDIOWAIT_TRANSFERDONE && rx==2);
    unsigned prev=resets;
    assert(!d->recvsetup(d,b,8));
    cmd_ok(d,SD_ACMD51,0);
    assert(d->eventwait(d)&SDIOWAIT_TIMEOUT);
    assert(resets==prev+1 && (REG(SF57_SD_CLKCR)>>8)==19);
    assert((REG(SF57_SD_DCR)&(3u<<11))==mode);
    assert(!d->sendcmd(d,SD_CMD55,0));
    REG(SF57_SD_SR)=SF57_SD_CMD_TIMEOUT;
    assert(d->waitresponse(d,SD_CMD55)==-ETIMEDOUT && resets==prev+2);
    assert(d->recv_r1(d,SD_CMD55,rsp)==-ETIMEDOUT);
    grant=false;
    assert(d->sendcmd(d,SD_CMD55,0)==-ETIMEDOUT);
#ifdef CONFIG_SF57_BOARD_EPD
    detect(false,2);
    assert(powered && changes==1);
    detect(false,1);
    assert(!powered && sf57_sdio_buswidth()==1);
    for(unsigned p=45;p<=50;p++) assert(!REG(SF57_PIN_PA(p)));
#else
    detect(false,3);
#endif
    assert(!d->status(d) && changes==2);
    puts("PASS SCR, CRC rejection, command/data/CASR timeouts, removal");
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "sd.c"
    source.write_text("\n".join([
        preamble, body(src / "nuttx/include/nuttx/sdio.h"), body(chip / "sf57_regs.h"),
        body(chip / "sf57_iochip.h"), body(chip / "sf57_pinmux.c"), body(chip / "sf57_sdio.c"),
        body(board / "include/board.h"), body(board / "include/sf57_tf.h"),
        "#ifndef CONFIG_SF57_BOARD_EPD", body(board.parent / "drivers/ioexpander/aw9523.h"),
        "#endif", board_mock, body(board / "src/sf57_tf.c"), model]))
    exe = source.with_suffix("")
    epd = "-DCONFIG_SF57_BOARD_EPD=1"
    for profile, opts in (("LCD", []), ("EPD", [epd]),
                          ("EPD 1-bit", [epd, "-DCONFIG_SDIO_WIDTH_D1_ONLY=1"])):
        print(profile, flush=True)
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                        *opts, str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=8)
