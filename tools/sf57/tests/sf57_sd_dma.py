"""Exercise LCD J6 and EPD J1 multiblock transfers with the SDIO and DMA APIs."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"
include = src / "nuttx/include/nuttx"


def body(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


preamble = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#define CONFIG_SF57_SDCARD 1
#define CONFIG_SF57_SDCARD_FREQ 24000000
#ifndef CONFIG_MMCSD_MULTIBLOCK_LIMIT
#define CONFIG_MMCSD_MULTIBLOCK_LIMIT 32
#endif
#define BLOCKS CONFIG_MMCSD_MULTIBLOCK_LIMIT
/* UM5701 sections 6.1 and 14.1. Independent of the driver's constants. */
#ifdef CONFIG_SF57_BOARD_EPD
#define CONFIG_SF57_SDCARD_CLK_PIN 47
#define CONFIG_SF57_SDCARD_CMD_PIN 48
#define CONFIG_SF57_SDCARD_D0_PIN 49
#define HOST_BASE 0x50046000u
#define HOST_BIT (1u << 5)
#define HOST_DRQ 59
#define HOST_WIRE (1u << 11)
#else
#define CONFIG_SF57_SDCARD_CLK_PIN 8
#define CONFIG_SF57_SDCARD_CMD_PIN 9
#define CONFIG_SF57_SDCARD_D0_PIN 10
#define HOST_BASE 0x50045000u
#define HOST_BIT (1u << 4)
#define HOST_DRQ 57
#define HOST_WIRE 0u
#endif
#define CONFIG_SCHED_WORKQUEUE 1
#define CONFIG_SCHED_HPWORK 1
#define CONFIG_SDIO_BLOCKSETUP 1
#define FAR
#define CODE
#define OK 0
#define aligned_data(n) __attribute__((aligned(n)))
#define MSEC2TICK(ms) (ms)
static uint32_t hclk=240000000u;
#define sf57_hclk_hz() hclk
#define syslog(...) ((void)0)
#define up_udelay(n) ((void)(n))
#define up_mdelay(n) ((void)(n))
#define enter_critical_section() 0
#define leave_critical_section(f) ((void)(f))
#define nxmutex_init(m) ((void)(m))
int sf57_pinmux_set_fixed(unsigned, unsigned, uint32_t);
typedef int mutex_t;
typedef unsigned irqstate_t;
typedef void (*worker_t)(void *);
typedef int sem_t;
static clock_t ticks;
#define clock_systime_ticks() (ticks++)
static uint32_t reg[0xa0100/4];
#define REG(a) reg[((a)-SF57_RCC)/4]
static uint32_t getreg32(uint32_t a);
static void putreg32(uint32_t x, uint32_t a);
static void modifyreg32(uint32_t a, uint32_t clear, uint32_t set) {
    putreg32((getreg32(a) & ~clear)|set, a);
}
static int nxsem_trywait(sem_t *s) { if (!*s) return -EAGAIN; --*s; return 0; }
static void nxsem_post(sem_t *s) { ++*s; }
static void nxsem_init(sem_t *s, int shared, int initial) { *s=initial; }
static int nxsem_tickwait_uninterruptible(sem_t *s, clock_t n);
static struct dma_dev_s *sf57_dma_get_device(void);
static unsigned clean, invalidate;
static uintptr_t cache_start, cache_end;
static void up_clean_dcache(uintptr_t a, uintptr_t b) {
    assert(!(a%32) && !(b%32) && b>a); ++clean;
    cache_start=a; cache_end=b;
}
static void up_invalidate_dcache(uintptr_t a, uintptr_t b) {
    assert(!(a%32) && !(b%32) && b>a); ++invalidate;
    cache_start=a; cache_end=b;
}
"""

model = r"""
enum mode { GOOD, IMMEDIATE, SHORT_DMA, DMA_ERROR, LOST_IRQ, CRC, FIFO_ERROR,
            CARD_TIMEOUT, NO_CHANNEL, CONFIG_ERROR, START_ERROR, SHORT_SD,
            NO_DATA_DONE, ABORT, BAD_STOP };
static enum mode fault;
static uint8_t card[BLOCKS*512];
static bool leased, writing;
static unsigned resets, stopped, enabled;
static uint32_t wire;
static dma_callback_t irq;
static void *token;
static size_t len;
static struct dma_chan_s channel;

static void check_mmio(uint32_t a) {
    /* No CPU FIFO access or Wi-Fi register reads/writes for multiblock I/O. */
    if (a>=0x50045000u && a<0x50047000u) {
        assert((a & ~0xfffu)==HOST_BASE);
        assert(a!=HOST_BASE+0x200);
    }
}
static uint32_t getreg32(uint32_t a) {
    check_mmio(a);
    return REG(a);
}
static void putreg32(uint32_t x, uint32_t a) {
    check_mmio(a);
    if (a==SF57_SD_SR) { REG(a)&=~x; return; }
    if (a==SF57_SD_CASR) x=2;
    if (a==SF57_RCC_ESR2) enabled|=x;
    if (a==SF57_RCC+4 && x) { assert(x==HOST_BIT); ++resets; }
    REG(a)=x;
}
static int configure(struct dma_chan_s *c, const struct dma_config_s *cfg) {
    assert(leased && c==&channel);
    assert(cfg->src_drq==HOST_DRQ && cfg->dst_drq==HOST_DRQ);
    assert(cfg->src_width==4 && cfg->dst_width==4);
    assert(cfg->direction==DMA_MEM_TO_DEV || cfg->direction==DMA_DEV_TO_MEM);
    writing=cfg->direction==DMA_MEM_TO_DEV;
    assert(cfg->src_step==(writing?4:0) && cfg->dst_step==(writing?0:4));
    cache_start=cache_end=0;
    return fault==CONFIG_ERROR ? -EINVAL : 0;
}
static int start(struct dma_chan_s *c, dma_callback_t cb, void *arg,
                 uintptr_t dst, uintptr_t src, size_t n) {
    assert(!irq && leased && c==&channel && n<=sizeof(card));
    assert((writing?dst:src)==HOST_BASE+0x200);
    assert((writing?src:dst)==(uintptr_t)g_sd_staging);
    assert(cache_start==(uintptr_t)g_sd_staging && cache_end==cache_start+n);
    assert((REG(SF57_SD_DLR)&65535)==n-1 && REG(SF57_SD_DCR)>>16==511);
    assert((REG(SF57_SD_DCR)&(3u<<11))==wire);
    assert(!(REG(SF57_SD_DCR)&SF57_SD_DCR_START));
    if (fault==START_ERROR) return -EIO;
    if (writing) memcpy(card,(void *)src,n);
    else memcpy((void *)dst,card,n);
    if (fault==IMMEDIATE) cb(c,arg,n);
    else { irq=cb; token=arg; len=n; }
    return 0;
}
static int nxsem_tickwait_uninterruptible(sem_t *s, clock_t n) {
    assert(n>0 && irq && leased);
    if (fault==LOST_IRQ) { ticks+=n; return -ETIMEDOUT; }
    ssize_t result=fault==SHORT_DMA ? len-4 : len;
    irq(&channel,token,fault==DMA_ERROR ? -EIO : result);
    irq=NULL;
    return nxsem_trywait(s);
}
static int stop(struct dma_chan_s *c) {
    assert(c==&channel && leased);
    irq=NULL;
    ++stopped;
    return fault==BAD_STOP ? -ETIMEDOUT : 0;
}
static struct dma_chan_s *acquire(struct dma_dev_s *d, unsigned id) {
    assert(!leased && id==3);
    if (fault==NO_CHANNEL) return NULL;
    leased=true;
    return &channel;
}
static void release(struct dma_dev_s *d,struct dma_chan_s *c) {
    assert(leased && !irq && c==&channel);
    leased=false;
}
static struct dma_dev_s *sf57_dma_get_device(void) {
    static const struct dma_ops_s ops={.config=configure,.start=start,.stop=stop};
    static struct dma_dev_s dev={.get_chan=acquire,.put_chan=release};
    channel.ops=&ops;
    return &dev;
}

static void check_clock(unsigned hz) {
    struct sf57_sd_stats_s stats;
    sf57_sdio_stats(&stats);
    assert(stats.hz==hz);
    uint32_t clk=REG(HOST_BASE+0x30);
    if (hz) {
        assert(!(clk&1u));
        assert(hclk/(((clk>>8)&0x1fffu)+1)==hz);
    } else assert(clk&1u);
}

static void select_clock(struct sdio_dev_s *d, enum sdio_clock_e mode, unsigned peak) {
#ifdef CONFIG_SF57_CPUFREQ
    /* Negotiate at the low OPP. Raise HCLK without reprogramming CLKCR:
     * the card must remain within spec and reported Hz must follow HCLK. */
    hclk=48000000u;
    d->clock(d,mode);
    check_clock(peak/5);
    hclk=240000000u;
#else
    d->clock(d,mode);
#endif
    check_clock(peak);
}

static unsigned select_bus(struct sdio_dev_s *d) {
    wire=HOST_WIRE;
    d->widebus(d,wire!=0);
    select_clock(d,wire ? CLOCK_SD_TRANSFER_4BIT : CLOCK_SD_TRANSFER_1BIT,24000000);
#ifdef CONFIG_SF57_SDCARD_HIGHSPEED
    assert(sf57_sdio_buswidth()==4);
    select_clock(d,CLOCK_SD_TRANSFER_4BIT_HS,48000000);
    return 48000000;
#else
    return 24000000;
#endif
}

static void cmd_ok(struct sdio_dev_s *d, uint32_t cmd) {
    uint32_t reply;
    assert(!d->sendcmd(d,cmd,0));
    REG(SF57_SD_SR)=SF57_SD_CMD_DONE;
    REG(SF57_SD_RIR)=cmd&63;
    assert(!d->waitresponse(d,cmd) && !d->recv_r1(d,cmd,&reply));
}
static void run_transfer(struct sdio_dev_s *d, bool tx, unsigned count,
                         enum mode inject) {
    static uint8_t buf[sizeof(card)+2] aligned_data(32);
    const size_t n=count*512;
    bool setup_error=inject==NO_CHANNEL || inject==CONFIG_ERROR || inject==START_ERROR;
    fault=inject;
    memset(buf,0x9a,n+2);
    if (tx) {
        for(size_t i=0;i<n;i++) buf[i+1]=(uint8_t)(i*37u+(i>>8));
        cmd_ok(d,MMCSD_CMD25);
    }
    d->blocksetup(d,512,count);
    d->waitenable(d,SDIOWAIT_TRANSFERDONE|SDIOWAIT_TIMEOUT|SDIOWAIT_ERROR,250);
    int ret;
    if (tx) ret=d->sendsetup(d,buf+1,n);
    else {
        assert(!d->recvsetup(d,buf+1,n));
        if (setup_error) ret=d->sendcmd(d,MMCSD_CMD18,0);
        else { cmd_ok(d,MMCSD_CMD18); ret=0; }
    }
    if (setup_error) {
        assert(ret<0 && !d->cancel(d) && !leased && !irq);
        assert(!(REG(SF57_SD_DCR)&(SF57_SD_DCR_ENABLE|SF57_SD_DCR_START)));
        if (!tx) for(size_t i=0;i<n+2;i++) assert(buf[i]==0x9a);
        return;
    }
    assert(!ret && leased && writing==tx);
    assert(REG(SF57_SD_DCR)&SF57_SD_DCR_START);
    assert((REG(SF57_SD_DCR)&(3u<<11))==wire);
    assert(sf57_sdio_buswidth()==(wire ? 4 : 1));
    assert(!!(REG(SF57_SD_DCR)&SF57_SD_DCR_READ)!=tx);
    if (inject==ABORT) {
        assert(irq && len==n && !d->cancel(d) && !leased && !irq);
        assert(!(REG(SF57_SD_DCR)&(SF57_SD_DCR_ENABLE|SF57_SD_DCR_START)));
        assert(d->eventwait(d)==SDIOWAIT_ERROR);
        assert(buf[0]==0x9a && buf[n+1]==0x9a);
        if (!tx) for(size_t i=1;i<=n;i++) assert(buf[i]==0x9a);
        return;
    }
    REG(SF57_SD_DLR)|=(count-(inject==SHORT_SD))<<16;
    REG(SF57_SD_SR)=inject==NO_DATA_DONE?0:SF57_SD_DATA_DONE;
    if (inject==CRC) REG(SF57_SD_SR)|=SF57_SD_DATA_CRC_ERROR;
    if (inject==CARD_TIMEOUT) REG(SF57_SD_SR)|=SF57_SD_DATA_TIMEOUT;
    if (inject==FIFO_ERROR)
        REG(SF57_SD_SR)|=tx ? SF57_SD_FIFO_UNDERRUN : SF57_SD_FIFO_OVERRUN;
    sdio_eventset_t result=d->eventwait(d);
    assert(!leased && !irq && !(REG(SF57_SD_DCR)&(SF57_SD_DCR_ENABLE|SF57_SD_DCR_START)));
    assert(buf[0]==0x9a && buf[n+1]==0x9a);
    if (inject==GOOD || inject==IMMEDIATE) {
        assert(result==SDIOWAIT_TRANSFERDONE && !memcmp(buf+1,card,n));
    } else {
        assert(result&SDIOWAIT_ERROR);
        if (inject==NO_DATA_DONE || inject==LOST_IRQ || inject==BAD_STOP || inject==CARD_TIMEOUT)
            assert(result&SDIOWAIT_TIMEOUT);
        if (!tx) for(size_t i=1;i<=n;i++) assert(buf[i]==0x9a);
    }
}
int main(void) {
    struct sdio_dev_s *d=sf57_sdio_initialize(0);
    uint8_t data[1024];
    assert(d && SF57_SD_BASE==HOST_BASE && (enabled & (3u<<4))==HOST_BIT);
    check_clock(0);
#ifdef CONFIG_SF57_CPUFREQ
    hclk=48000000u;
#endif
    sf57_sdio_mediachange(d,true);
    select_clock(d,CLOCK_IDMODE,400000);
    assert(sf57_sdio_buswidth()==1);
    select_clock(d,CLOCK_SD_TRANSFER_1BIT,24000000);
#ifdef CONFIG_SF57_SDCARD_HIGHSPEED
    assert(d->capabilities(d)==(SDIO_CAPS_4BIT|SDIO_CAPS_SD_HS_MODE));
    /* A high-speed request on a narrow bus must not raise the clock. */
    select_clock(d,CLOCK_SD_TRANSFER_4BIT_HS,24000000);
#else
    unsigned caps=HOST_WIRE!=0 ? SDIO_CAPS_4BIT : SDIO_CAPS_1BIT_ONLY;
    assert(d->capabilities(d)==caps);
#endif
    unsigned peak=select_bus(d);
#ifdef CONFIG_SF57_CPUFREQ
    puts("PASS HCLK 48->240 MHz, live CLKCR, 400 kHz ID, 24 MHz normal, 48 MHz only after wide HS");
#endif
    d->blocksetup(d,512,BLOCKS+1);
    assert(d->recvsetup(d,data,(BLOCKS+1)*512)==-EINVAL);
    cmd_ok(d,MMCSD_CMD25);
    assert(d->sendsetup(d,data,(BLOCKS+1)*512)==-EINVAL && !leased);
    d->blocksetup(d,512,2);
    assert(d->recvsetup(d,data,512)==-EINVAL);
    assert(!d->recvsetup(d,data,sizeof(data)));
    assert(d->sendcmd(d,MMCSD_CMD17,0)==-EINVAL && !leased);
    assert(!d->cancel(d));
    cmd_ok(d,MMCSD_CMD24);
    assert(d->sendsetup(d,data,sizeof(data))==-EINVAL);
    for(unsigned n=2;n<=BLOCKS;n++) {
        run_transfer(d,true,n,GOOD);
        run_transfer(d,false,n,GOOD);
    }
    assert(clean==BLOCKS-1 && invalidate==2*(BLOCKS-1) && stopped==2*(BLOCKS-1));
    struct sf57_sd_stats_s stats;
    sf57_sdio_stats(&stats);
    assert(stats.hz==peak && stats.reads==BLOCKS-1 && stats.writes==BLOCKS-1 && !stats.errors);
    printf("PASS DMA channel 3, DRQ %u, FIFO 0x%08x, %u-bit SD bus\n",
           HOST_DRQ, HOST_BASE+0x200, sf57_sdio_buswidth());
    printf("PASS %u MHz, 2..%u sectors, CMD25 order, CMD18, cache line bounds, unaligned buffers\n",
           peak/1000000u, BLOCKS);
    for(unsigned i=IMMEDIATE;i<=NO_DATA_DONE;i++) {
        run_transfer(d,true,2,i);
        run_transfer(d,false,2,i);
        check_clock(peak);
        run_transfer(d,true,BLOCKS,GOOD);
        run_transfer(d,false,BLOCKS,GOOD);
    }
    assert(resets>=5);
    puts("PASS early/lost IRQ, short DMA/data, DMA/FIFO/CRC errors, channel/config/start failures, timeouts and recovery");
    run_transfer(d,true,BLOCKS,ABORT);
    run_transfer(d,false,BLOCKS,ABORT);
    check_clock(peak);
    run_transfer(d,true,BLOCKS,GOOD);
    run_transfer(d,false,BLOCKS,GOOD);
    d->blocksetup(d,512,2);
    assert(!d->recvsetup(d,data,sizeof(data)));
    cmd_ok(d,MMCSD_CMD18);
    sf57_sdio_mediachange(d,false);
    assert((d->eventwait(d)&SDIOWAIT_ERROR) && !leased && !irq);
    d->clock(d,CLOCK_SDIO_DISABLED);
    check_clock(0);
    assert(sf57_sdio_buswidth()==1);
    sf57_sdio_mediachange(d,true);
    select_clock(d,CLOCK_IDMODE,400000);
    wire=0;
    select_clock(d,CLOCK_SD_TRANSFER_1BIT,24000000);
    run_transfer(d,true,2,GOOD);
    run_transfer(d,false,2,GOOD);
    assert(select_bus(d)==peak);
    run_transfer(d,false,2,BAD_STOP);
    assert(!d->recvsetup(d,data,sizeof(data)));
    assert(d->sendcmd(d,MMCSD_CMD18,0)==-EIO && !leased);
    assert(!d->cancel(d));
    puts("PASS full-length read/write cancellation, removal, channel cleanup and fail-closed DMA stop");
    return 0;
}
"""

stats = re.search(r"struct sf57_sd_stats_s\s*\{[^}]+\};",
                  body(chip / "include/peripherals.h"))[0]
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "sd_dma.c"
    source.write_text("\n".join([
        preamble, body(include / "sdio.h"), body(include / "dma/dma.h"), stats,
        body(chip / "sf57_regs.h"), "#pragma GCC diagnostic push",
        '#pragma GCC diagnostic ignored "-Wunused-function"',
        body(chip / "sf57_iochip.h"), "#pragma GCC diagnostic pop",
        body(chip / "sf57_pinmux.c"), body(chip / "sf57_sdio.c"), model]))
    exe = source.with_suffix("")
    epd = "-DCONFIG_SF57_BOARD_EPD=1"
    for profile, opts in (("LCD J6", ["-DCONFIG_SDIO_WIDTH_D1_ONLY=1"]),
                          ("EPD J1", [epd]),
                          ("EPD J1 HS", [epd, "-DCONFIG_MMCSD_MULTIBLOCK_LIMIT=64",
                                         "-DCONFIG_SF57_SDCARD_HIGHSPEED=1",
                                         "-DCONFIG_SF57_CPUFREQ=1"])):
        print(profile, flush=True)
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                        "-fsanitize=address,undefined", *opts, str(source), "-o", str(exe)],
                       check=True, cwd=tmp)
        subprocess.run([str(exe)], check=True, timeout=10, cwd=tmp)
