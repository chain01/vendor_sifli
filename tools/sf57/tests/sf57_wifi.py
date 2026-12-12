"""Exercise Wi-Fi supply, SDIO transport, DAT1 and DMA routing on both boards."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

vendor = Path(__file__).resolve().parents[5] / "vendor/sifli"
chip = vendor / "chips/sf32lb57x"
board = vendor / "boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"


def body(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


shim = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#define CONFIG_SF57_WIFI 1
#define FAR
#define CODE
#define OK 0
#define aligned_data(n) __attribute__((aligned(n)))
#define NXMUTEX_INITIALIZER 0
#define nxmutex_lock(p) ((void)(p), 0)
#define nxmutex_unlock(p) ((void)(p))
#define enter_critical_section() 0
#define leave_critical_section(f) ((void)(f))
#define MSEC2TICK(n) (n)
#define up_udelay(n) ((void)(n))
#define up_mdelay(n) ((void)(n))
#define up_clean_dcache(a,b) ((void)0)
#define up_invalidate_dcache(a,b) ((void)0)
#define syslog(l,...) do { if (0) printf(__VA_ARGS__); } while (0)
#define sf57_hclk_hz() 240000000u
typedef int mutex_t, sem_t, irqstate_t;
static clock_t ticks;
#define clock_systime_ticks() (ticks++)
#define nxsem_init(s,a,b) (*(s)=0)
#define nxsem_trywait(s) (*(s) ? --*(s) : -1)
#define nxsem_post(s) (++*(s))
#define nxsem_tickwait_uninterruptible(s,t) nxsem_trywait(s)
static int nxsig_usleep(unsigned us);

#ifdef CONFIG_SF57_BOARD_EPD
enum { base=0x50045000, irq=95, drq=57, rcc=16, first=12, func=2 };
#else
enum { base=0x50046000, irq=97, drq=59, rcc=32, first=0, func=3 };
#endif

static uint32_t regs[0xa1000/4];
#define REG(a) regs[((a)-0x50000000u)/4]
static uint32_t getreg32(uint32_t a) { return REG(a); }
static void putreg32(uint32_t x, uint32_t a);
static void modifyreg32(uint32_t a, uint32_t clr, uint32_t set) {
    putreg32((REG(a)&~clr)|set,a);
}
static int (*dat1)(int,void*,void*);
static int irq_attach(int n,int (*f)(int,void*,void*),void *p) {
    assert(n==irq); dat1=f; return 0;
}
#define up_disable_irq(n) assert((n)==irq)
#define up_enable_irq(n) assert((n)==irq)
struct dma_chan_s { int tx; };
struct dma_dev_s { struct dma_chan_s ch; };
struct dma_config_s {
    int direction, priority, src_width, dst_width, src_drq, dst_drq,
        src_step, dst_step;
};
static struct dma_dev_s dev;
#define sf57_dma_get_device() (&dev)
#define DMA_GET_CHAN(d,n) (&(d)->ch)
#define DMA_PUT_CHAN(d,c) ((void)0)
#define DMA_MEM_TO_DEV 1
#define DMA_DEV_TO_MEM 0
#define DMA_STOP(c) 0
static int DMA_CONFIG(struct dma_chan_s *ch,struct dma_config_s *c) {
    assert(c->src_drq==drq && c->dst_drq==drq);
    ch->tx=c->direction; return 0;
}
static int DMA_START(struct dma_chan_s *ch,
        void (*done)(struct dma_chan_s*,void*,ssize_t),void *arg,
        uintptr_t dest,uintptr_t src,size_t len) {
    assert((ch->tx ? dest : src)==base+0x200);
    done(ch,arg,len); return 0;
}
"""

model = r"""
static uint8_t card[32] = {[9]=16,[16]=0x20,[17]=4,
                           [18]=0xa1,[19]=0xc8,[20]=0x85,[21]=0x90};
static unsigned commands;
static void putreg32(uint32_t x,uint32_t a) {
    if(a==SF57_RCC_ESR2) assert(x==rcc);
    else if(a==SF57_RCC+4) assert(x==rcc || x==0);
    else if(a>=SF57_PIN_PA(0) && a<=SF57_PIN_PA(57)) {
        unsigned pin=(a-SF57_PIN_PA(0))/4;
#ifdef CONFIG_SF57_BOARD_EPD
        assert((pin>=12 && pin<=17) || pin==11);
#else
        assert(pin<6 || pin==57);
#endif
    } else assert(a>=base && a<base+0x200);
    if(a==base) { REG(a)&=~x; return; }
    REG(a)=x;
    if(a==base+4) {
        unsigned cmd=x>>18,arg=REG(base+8),addr=(arg>>9)&0x1ffff;
        uint32_t rsp=0;
        commands++;
        switch(cmd) {
        case 0: REG(base)|=1u<<12; return;
        case 5: rsp=0x90300000; break;
        case 3: rsp=1u<<16; break;
        case 7: break;
        case 52:
            assert(addr<sizeof(card));
            if(arg>>31) card[addr]=arg;
            rsp=card[addr]; break;
        case 53: REG(base)|=1u<<5; break;
        default: assert(false);
        }
        REG(base+16)=rsp; REG(base)|=2;
    }
}

static unsigned elapsed,fail_us,parked;
static bool supply,pdn;
static int sf57_pinmux_set_input(unsigned pin) {
    assert(pin>=11 && pin<=17); parked|=1u<<pin; return 0;
}
static int sf57_pinmux_set_output(unsigned pin,bool high) {
    if(pin==8) {
        assert(!pdn && parked==0x3f800);
        supply=high;
    } else if(pin==9) {
        if(high) assert(supply && elapsed>=20000);
        pdn=high;
    } else assert(pin==10 && !high);
    return 0;
}
static int nxsig_usleep(unsigned us) {
    if(us==fail_us) return -EINTR;
    elapsed+=us; return 0;
}
"""

main = r"""
static void fired(void *ctx) { (*(int *)ctx)++; }
int main(void) {
#ifdef CONFIG_SF57_BOARD_EPD
    fail_us=200000;
    assert(sf57_epd_wifi_power(true)==-EINTR && !supply && !pdn);
    elapsed=fail_us=0;
    assert(!sf57_epd_wifi_power(true) && supply && pdn && elapsed==220000);
    puts("PASS EPD Wi-Fi power, isolated bus, interrupted ROM wait rollback");
#endif
    struct sf57_wifi_info_s info;
    int count=0;
    uint8_t block[512]={0};
    assert(!sf57_wifi_probe() && commands>10);
    assert(!sf57_wifi_get_info(&info) && info.ready);
    assert(info.vendor==0xc8a1 && info.device==0x9085);
    assert(REG(SF57_RCC_ESR2)==rcc && REG(base+0x34)==3);
    assert((REG(base+0x30)>>8)==599);
    for(unsigned i=0;i<6;i++) {
        uint32_t pad=func|0x400|0x2000|(i==2 ? 0 : 0x300);
        assert(REG(SF57_PIN_PA(first+i))==pad);
    }
#ifdef CONFIG_SF57_BOARD_EPD
    assert(REG(SF57_PIN_PA(11))==0x500);
#endif
    assert(!sf57_wifi_set_bus(4,48000000u));
    assert((REG(base+0x30)>>8)==4 && card[7]==2);
    assert(!sf57_wifi_attach_irq(fired,&count) && !sf57_wifi_enable_irq(true));
    assert(REG(base+0x2c)==(1u<<16));
    REG(base)|=1u<<16;
    assert(dat1 && !dat1(irq,NULL,NULL) && count==1);
    assert(!sf57_wifi_transfer(true,1,16,false,block,512,512));
    assert(!sf57_wifi_transfer(false,1,15,false,block,512,512));
    printf("PASS Wi-Fi SDIO %08x, PA%02d..%02d, CMD52/53, IRQ %d, DMA %d\n",
           base,first,first+5,irq-16,drq);
}
"""

common = shim + "".join(body(chip / name) for name in
                         ("include/irq.h", "include/sdmmc2.h", "sf57_regs.h",
                          "sf57_iochip.h", "sf57_sdmmc2.c")) + model
with tempfile.TemporaryDirectory() as td:
    exe = Path(td) / "test"
    for epd in (False, True):
        code = common
        if epd:
            code = "#define CONFIG_SF57_BOARD_EPD 1\n" + code
            code += body(board / "src/sf57_epd_wifi.c")
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                        "-Wno-unused-function", "-x", "c", "-", "-o", exe],
                       input=code + main, text=True, check=True)
        subprocess.run([exe], check=True)
