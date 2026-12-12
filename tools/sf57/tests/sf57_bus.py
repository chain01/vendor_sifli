"""Host-only SF57 bus tests with mocked MMIO, DMA and NuttX primitives."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"
board = src / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"


def body(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


preamble = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>

#define CONFIG_SF57_GPDMA 1
#define CONFIG_SF57_UART_DMA 1
#define CONFIG_SF57_BUSCTL 1
#define CONFIG_SF57_I2C 1
#define CONFIG_SF57_I2C1 1
#define CONFIG_SF57_I2C1_DNF 3
#define CONFIG_SF57_I2C1_SCL_PIN 22
#define CONFIG_SF57_I2C1_SDA_PIN 23
#define CONFIG_SF57_I2C1_FREQ 100000
#define CONFIG_I2C_RESET 1
#define SF57_AW9523_ADDR 0x59
#define I2C_TRANSFER(dev,m,n) ((dev)->ops->transfer(dev,m,n))
#define I2C_RESET(dev) ((dev)->ops->reset(dev))
#define CONFIG_SF57_SPI 1
#define CONFIG_SF57_SPI2 1
#define CONFIG_SF57_SPI2_DMA 1
#define CONFIG_SF57_SPI2_CS_PIN 51
#define CONFIG_SF57_SPI2_CLK_PIN 52
#define CONFIG_SF57_SPI2_DIO_PIN 53
#define CONFIG_SF57_SPI2_DI_PIN 54
#define FAR
#define CODE
#define OK 0
#define aligned_data(n) __attribute__((aligned(n)))
#define MSEC2TICK(t) (t)
#define NXMUTEX_INITIALIZER false
typedef unsigned irqstate_t;
typedef bool mutex_t;
typedef unsigned sem_t;
static int nxmutex_trylock(mutex_t *m) {
    if (*m) return -EBUSY;
    *m = true;
    return OK;
}
#define nxmutex_lock nxmutex_trylock
static void nxmutex_unlock(mutex_t *m) { assert(*m); *m = false; }
static void nxsem_init(sem_t *s, int shared, int count) { *s = count; }
static void nxsem_post(sem_t *s) { assert(!*s); ++*s; }
static void nxsem_destroy(sem_t *s) { *s = 0; }
static int nxsem_tickwait_uninterruptible(sem_t *s, clock_t timeout) {
    assert(timeout <= 2000);
    if (!*s) return -ETIMEDOUT;
    --*s;
    return OK;
}
static clock_t clock_systime_ticks(void) { static clock_t t; return ++t; }
static unsigned us;
#define up_udelay(t) ((void)(us+=(t)))
#define nxsig_usleep(t) ((void)(t))
struct uart_dev_s { void *priv; struct { int head, tail; } xmit, recv; };
static unsigned locks;
static irqstate_t up_irq_save(void) { return locks++; }
static void up_irq_restore(irqstate_t n) { assert(locks == n+1); locks=n; }
#define uart_spinlock(d, r) up_irq_save()
#define uart_spinunlock(d, r, f) up_irq_restore(f)

enum spi_mode_e { SPIDEV_MODE0, SPIDEV_MODE1, SPIDEV_MODE2, SPIDEV_MODE3 };
#define SPIDEVID_INDEX(d) ((d) & 0xffff)
struct spi_dev_s { const struct spi_ops_s *ops; };
struct spi_ops_s {
    int (*lock)(struct spi_dev_s *, bool);
    void (*select)(struct spi_dev_s *, uint32_t, bool);
    uint32_t (*setfrequency)(struct spi_dev_s *, uint32_t);
    void (*setmode)(struct spi_dev_s *, enum spi_mode_e);
    void (*setbits)(struct spi_dev_s *, int);
    uint32_t (*send)(struct spi_dev_s *, uint32_t);
    void (*exchange)(struct spi_dev_s *, const void *, void *, size_t);
};
enum { I2C_M_READ=1, I2C_M_TEN=2, I2C_M_NOSTART=4, I2C_M_NOSTOP=8,
       I2C_SPEED_STANDARD=100000 };
struct i2c_msg_s {
    uint32_t frequency;
    uint16_t addr, flags;
    uint8_t *buffer;
    int length;
};
struct i2c_master_s { const struct i2c_ops_s *ops; };
struct i2c_ops_s {
    int (*transfer)(struct i2c_master_s *, struct i2c_msg_s *, int);
    int (*reset)(struct i2c_master_s *);
};
static uint32_t regs[0xb0000 / 4];
static uint32_t *regptr(uintptr_t addr) {
    assert(addr >= 0x50000000 && addr < 0x500b0000 && !(addr & 3));
    return &regs[(addr-0x50000000)/4];
}
#define REG(a) (*regptr(a))
static uint32_t getreg32(uintptr_t a) {
    if (a==0x50096014) REG(0x50096010) &= ~(1u<<14);
    return REG(a);
}
static void putreg32(uint32_t v, uintptr_t a);
static void up_clean_dcache(uintptr_t p, uintptr_t end);
static void up_flush_dcache(uintptr_t p, uintptr_t end);
static void up_invalidate_dcache(uintptr_t p, uintptr_t end);
static void modifyreg32(uintptr_t a, uint32_t clear, uint32_t set) {
    putreg32((REG(a) & ~clear) | set, a);
}
"""

model = r"""
static uintptr_t flushed, cleaned;
static unsigned invalidations;
static void up_flush_dcache(uintptr_t p, uintptr_t end) {
    assert(!(p & 31) && end-p == 256);
    flushed = p;
}
static void up_clean_dcache(uintptr_t p, uintptr_t end) {
    assert(!(p & 31) && end-p == 256);
    cleaned = p;
}
static void up_invalidate_dcache(uintptr_t p, uintptr_t end) {
    assert(p == flushed && end-p == 256);
    invalidations++;
}

enum fault { NORMAL, BUSY_TX, ARM_TX, MISS_RX, SHORT_RX, ERROR_RX,
             LOST_TC, BAD_ISR, NEW_TX, SPI_OVERRUN } fault;
struct channel {
    struct dma_chan_s api;
    struct dma_config_s cfg;
    bool owned;
    dma_callback_t cb;
    uintptr_t mem;
    void *arg;
    size_t len;
};
static struct channel channels[8];
static unsigned blocks, lengths[4], pio;
static uintptr_t uart;
static struct uart_dev_s *tty;

static int dma_config(struct dma_chan_s *c, const struct dma_config_s *cfg) {
    struct channel *ch = (void *)c;
    assert(ch->owned && !ch->cb);
    ch->cfg = *cfg;
    return 0;
}
static int dma_start(struct dma_chan_s *c, dma_callback_t cb, void *arg,
                     uintptr_t dst, uintptr_t src, size_t len) {
    struct channel *ch = (void *)c;
    unsigned id = ch-channels;
    bool spi = id == 4 || id == 7;
    bool rx = id == 4 || id == 5;
    const struct dma_config_s *cfg = &ch->cfg;
    unsigned req = spi ? 30 : uart==0x50084000 ? 4 : uart==0x50085000 ? 6 : 26;
    unsigned width = spi && ((REG(0x50096000)>>5)&31)==15 ? 2 : 1;
    assert(ch->owned && !ch->cb && cb && len && len<=256 && !(len%width));
    assert(cfg->direction == (rx ? DMA_DEV_TO_MEM : DMA_MEM_TO_DEV));
    assert((rx ? cfg->src_drq : cfg->dst_drq) == req+rx);
    assert(cfg->src_width==width && cfg->dst_width==width);
    assert(cfg->src_step==(rx ? 0 : width) && cfg->dst_step==(rx ? width : 0));
    assert((rx ? src : dst)==(spi ? 0x50096014 : uart+(rx ? 0x24 : 0x28)));
    assert((rx ? dst : src)==(rx ? flushed : cleaned));
    if (!rx && fault==ARM_TX) return -EAGAIN;
    ch->cb = cb;
    ch->mem = rx ? dst : src;
    ch->arg = arg;
    ch->len = len;
    return 0;
}
static int dma_stop(struct dma_chan_s *c) {
    struct channel *ch = (void *)c;
    assert(ch->owned && ch->cb);
    ch->cb = NULL;
    return 0;
}
static const struct dma_ops_s ops = {
    .config=dma_config, .start=dma_start, .stop=dma_stop
};
struct dma_chan_s *sf57_dma_try_get(unsigned id) {
    assert(id>=4 && id<8);
    if (id>=6 && fault==BUSY_TX) return NULL;
    struct channel *ch = &channels[id];
    assert(!ch->owned);
    ch->owned = true;
    ch->api.ops = &ops;
    return &ch->api;
}
static void release(struct dma_dev_s *dev, struct dma_chan_s *c) {
    struct channel *ch = (void *)c;
    assert(ch->owned && !ch->cb);
    ch->owned = false;
}
struct dma_dev_s *sf57_dma_get_device(void) {
    static struct dma_dev_s dev = { .put_chan=release };
    return &dev;
}
static void complete(bool spi, bool read, bool write) {
    struct channel *rx = &channels[spi ? 4 : 5];
    struct channel *tx = &channels[spi ? 7 : 6];
    assert(!!rx->cb==read && !!tx->cb==write);
    lengths[blocks++%4] = read ? rx->len : tx->len;
    if (read && write) {
        assert(rx->len == tx->len);
        memcpy((void *)rx->mem, (void *)tx->mem, tx->len);
    } else if (read) memset((void *)rx->mem, 0x45, rx->len);
    if (write) tx->cb(&tx->api, tx->arg, tx->len);
    if (read && fault!=MISS_RX)
        rx->cb(&rx->api, rx->arg, fault==ERROR_RX ? -EIO :
               (ssize_t)rx->len-(fault==SHORT_RX));
}
static void released(void) {
    assert(!locks && !g_uart_dma_lock && !g_spi2.lock && !g_i2c1.lock);
    for (unsigned i=0;i<8;i++) assert(!channels[i].owned && !channels[i].cb);
}

static unsigned tcr[32], dbr[32], bytes, fail_at, fail_sr, aborts, resets;
static unsigned spi_resets, reset_time, ctrl_time;
static bool sse;
static bool stall_reset, stuck_scl, wire;
#define SR REG(0x5009c00c)
#define BMR REG(0x5009c024)
#define SSTATUS REG(0x50096010)
static void putreg32(uint32_t v, uintptr_t a) {
    if (a==uart+8 && (v&0xc0)) {
        assert(locks && !(REG(uart)&SF57_UART_TXE));
        if (v&64) assert(!(REG(uart)&UART_IRQ_MASK) && !(v&UART_ERROR_IRQ));
        else assert((REG(uart)&SF57_UART_RXNE) && (v&UART_ERROR_IRQ));
        if (fault==NEW_TX) sf57_irqbit(tty, SF57_UART_TXE, true);
        if (fault==BAD_ISR) REG(uart+0x1c) |= 8;
        if (fault==LOST_TC) REG(uart+0x1c) &= ~SF57_UART_TC;
        complete(false, !!(v&64), !!(v&128));
    }
    if (a==uart+0x20) REG(uart+0x1c) &= ~v;
    if (a==0x500a0088) REG(0x500a0084) |= v;
    if (a==0x500a008c) REG(0x500a0084) &= ~v;
    if (a==0x50000000) {
        assert(locks && (REG(0x500a0084)&(1u<<19)));
        assert((v^REG(a))==(1u<<21));
        if (v&(1u<<21)) {
            reset_time=us;
            spi_resets++;
            sse=false;
        } else assert(us-reset_time>=2);
    }
    if (a==0x50096000) {
        sse = v&1;
        if (sse) assert(us-ctrl_time>=4 && (v&~1u)==REG(a));
        ctrl_time=us;
    }
    if (a==0x50096010) { SSTATUS &= ~v; return; }
    if (a==0x50096014 || (a==0x50096004 && (v&0x400))) {
        assert(sse && us-ctrl_time>=4);
        assert(!!(REG(0x50096000)&(1u<<28)) != wire);
        assert(REG(0x500a0084)&(1u<<19)); /* PA51 CS must stay high */
        if (a==0x50096014) { pio++; SSTATUS|=1u<<14; }
        else {
            assert((v&0x20c00)==0x20c00);
            complete(true, true, true);
            if (fault==SPI_OVERRUN) SSTATUS |= 1<<20;
        }
    }
    if (a==0x5009c00c) { assert(!(v&0x800)); SR &= ~v; return; }
    if (a==0x5009c004) {
        if (v==16) { SR &= ~4; aborts++; return; }
        assert(bytes<32);
        tcr[bytes] = v;
        dbr[bytes++] = REG(0x5009c010);
        SR = bytes==fail_at ? fail_sr : 0x8c0; /* EBB + TX/RX done */
        REG(0x5009c010) = 0x23;
    }
    if (a==0x5009c000 && (v&(1u<<30))) {
        assert(BMR==3 && REG(0x5009c020)==9);
        resets++;
        SR=4;
        BMR=1;
        if (!stall_reset) v &= ~(1u<<30);
    }
    if (a==0x5009c000 && (v&(1u<<31)) && !stuck_scl) {
        SR=0;
        BMR=3;
    }
    REG(a)=v;
}
"""

tests = r"""
static void serial_tests(void) {
    const uintptr_t bases[] = {0x50084000, 0x50085000, 0x50086000};
    struct sf57_uart_priv_s priv = {0};
    struct uart_dev_s dev = { .priv=&priv };
    tty = &dev;
    uint8_t tx[258], rx[258];
    for (int i=0;i<258;i++) tx[i]=(uint8_t)(i*29+1);
    memset(rx,0,sizeof(rx));
    struct sf57_uart_dma_s x = { .tx=tx+1,.rx=rx+1,.len=256,.timeout_ms=100 };
    uint32_t cr1 = SF57_UART_ENABLE | SF57_UART_RXNE | UART_PEIE;
    uint32_t cr3 = UART_ERROR_IRQ | UART_CTSE;
    for (int i=0;i<3;i++) {
        uart = priv.base = bases[i];
        REG(uart)=cr1;
        REG(uart+8)=cr3;
        REG(uart+0x1c)=SF57_UART_TC;
        assert(!uart_dma_transfer(&dev,&x));
        assert(x.tx_done==256 && x.rx_done==256 && !memcmp(rx+1,tx+1,256));
        assert(!rx[0] && !rx[257] && REG(uart)==cr1 && REG(uart+8)==cr3);
        released();
    }
    x.tx=NULL;
    x.len=29;
    assert(!uart_dma_transfer(&dev,&x) && x.rx_done==29 && !x.tx_done);
    assert(rx[1]==0x45 && rx[29]==0x45 && rx[30]==tx[30]);
    x.tx=tx+1;
    x.rx=NULL;
    assert(!uart_dma_transfer(&dev,&x) && x.tx_done==29 && !x.rx_done);
    x.rx=rx+1;
    unsigned before=invalidations;
    const int errors[]={0,-EBUSY,-EAGAIN,-ETIMEDOUT,-EIO,-EIO,-ETIMEDOUT,-EIO};
    for (fault=BUSY_TX;fault<=BAD_ISR;fault++) {
        REG(uart+0x1c)=SF57_UART_TC;
        assert(uart_dma_transfer(&dev,&x)==errors[fault]);
        assert(REG(uart)==cr1 && REG(uart+8)==cr3 && !priv.dma_mask);
        assert(invalidations==before && rx[1]==0x45);
        if (fault==MISS_RX) assert(x.tx_done==29 && !x.rx_done);
        if (fault==BAD_ISR) assert((x.isr&8) && !(REG(uart+0x1c)&8));
        released();
    }
    fault=NEW_TX;
    assert(!uart_dma_transfer(&dev,&x) && REG(uart)==(cr1|SF57_UART_TXE));
    fault=NORMAL;
    dev.recv.head=1;
    assert(uart_dma_transfer(&dev,&x)==-EBUSY);
    dev.recv.head=0;
    dev.xmit.head=1;
    assert(uart_dma_transfer(&dev,&x)==-ETIMEDOUT);
    dev.xmit.head=0;
    REG(uart+8)|=UART_DMAT;
    assert(uart_dma_transfer(&dev,&x)==-EBUSY);
    assert(REG(uart+8)==(cr3|UART_DMAT));
    x.len=257;
    assert(uart_dma_transfer(&dev,&x)==-EINVAL);
    x.len=1;
    x.timeout_ms=2001;
    assert(uart_dma_transfer(&dev,&x)==-EINVAL);
    released();
    tty=NULL;
    puts("PASS USART1/2/3 DMA requests, cache, busy, faults, timeout and IRQ restore");
}

static void spi_tests(void) {
    struct spi_dev_s *dev = sf57_spi_initialize(2);
    uint8_t tx[268],rx[268]={0};
    assert(dev);
    SSTATUS=(1<<6)|(1<<14);
    for (int i=0;i<268;i++) tx[i]=(uint8_t)(i*71+3);
    uint32_t saved=REG(0x50096000);
    for (int mode=0;mode<4;mode++) {
        wire=false;
        blocks=pio=0;
        assert(!sf57_spi_loopback(2,6000000,mode,16,tx+1,rx+1,133));
        assert(!memcmp(tx+1,rx+1,266) && !rx[0] && !rx[267]);
        assert(blocks==2 && !pio && lengths[0]==256 && lengths[1]==10);
        assert(REG(0x50096000)==saved && !REG(0x50096004));
        wire=true;
        assert(!sf57_spi_wire(2,12000000,mode,8,tx+1,rx+1,7));
        assert(!memcmp(tx+1,rx+1,7) && pio==7 && blocks==2);
        assert(!sf57_spi_wire(2,1000000,mode,8,tx+1,rx+1,32));
        assert(!memcmp(tx+1,rx+1,32) && pio==7 && blocks==3);
        released();
    }
    wire=false;
    blocks=pio=0;
    struct sf57_spi_stats_s stats;
    assert(!sf57_spi_stats(2,&stats) && stats.dma_enabled);
    assert(stats.pio_words==28 && stats.dma_chunks==12 && stats.dma_words==660);
    assert(spi_resets==1+4*3);
    assert(!sf57_spi_loopback(2,1000000,0,9,tx+1,rx+1,33));
    assert(pio==33 && !blocks && rx[1]==tx[1] && rx[2]==(tx[2]&1));
    assert(sf57_spi_loopback(2,100000,0,8,tx,rx,1)==-ERANGE);
    assert(sf57_spi_loopback(2,1000000,0,3,tx,rx,1)==-EINVAL);
    assert(sf57_spi_loopback(2,1000000,4,8,tx,rx,1)==-EINVAL);
    fault=BUSY_TX;
    assert(!sf57_spi_loopback(2,1000000,0,16,tx+1,rx+1,133));
    assert(!memcmp(tx+1,rx+1,266) && pio==166 && !blocks);
    const int errors[]={0,0,-EAGAIN,-ETIMEDOUT,-EIO,-EIO};
    for (fault=ARM_TX;fault<=ERROR_RX;fault++) {
        assert(sf57_spi_loopback(2,1000000,0,8,tx,rx,32)==errors[fault]);
        assert(pio==166 && REG(0x50096000)==saved && !REG(0x50096004));
        released();
    }
    fault=SPI_OVERRUN;
    assert(sf57_spi_loopback(2,1000000,0,8,tx,rx,32)==-EIO);
    fault=NORMAL;
    wire=true;
    assert(!spi_test(2,true,6000000));
    wire=false;
    SSTATUS=0;
    assert(sf57_spi_loopback(2,1000000,0,8,tx,rx,1)==-ETIMEDOUT);
    dev->ops->select(dev,0,true);
    unsigned reset_count=spi_resets;
    dev->ops->select(dev,0,true);
    assert(sf57_spi_loopback(2,1000000,0,8,tx,rx,1)==-EBUSY);
    dev->ops->select(dev,0,false);
    REG(SF57_PIN_PA(53))=0;
    assert(sf57_spi_wire(2,1000000,0,8,tx,rx,1)==-EBUSY);
    assert(spi_resets==reset_count);
    released();
    puts("PASS SPI2 DIO/wire, DMA chunks, unaligned PIO, faults and pin conflicts");
}

static void i2c_tests(void) {
    struct i2c_master_s *dev = sf57_i2c_initialize(1);
    assert(dev);
    BMR=3;
    uint8_t reg=0x10,id=0;
    struct i2c_msg_s m[]={{100000,0x59,I2C_M_NOSTOP,&reg,1},
                          {100000,0x59,I2C_M_READ,&id,1}};
    assert(!dev->ops->transfer(dev,m,2) && id==0x23);
    assert(bytes==4 && dbr[0]==0xb2 && dbr[1]==0x10 && dbr[2]==0xb3);
    assert(tcr[0]==3 && tcr[1]==1 && tcr[2]==3 && tcr[3]==13);
    struct i2c_msg_s ten={400000,0x2aa,I2C_M_TEN|I2C_M_READ,&id,1};
    bytes=0;
    assert(!dev->ops->transfer(dev,&ten,1) && bytes==4);
    assert(dbr[0]==0xf4 && dbr[1]==0xaa && dbr[2]==0xf5);
    assert(tcr[0]==3 && tcr[1]==1 && tcr[2]==3 && tcr[3]==13);
    assert((REG(0x5009c000)>>12)==3 && (REG(0x5009c018)>>9)==55);
    ten.addr=1024;
    assert(dev->ops->transfer(dev,&ten,1)==-EINVAL);
    m[1].frequency=400000;
    assert(dev->ops->transfer(dev,m,2)==-EINVAL);
    m[1].frequency=100000;
    struct sf57_i2c_stats_s stats;
    fail_sr=1<<10;
    fail_at=1;
    bytes=0;
    assert(dev->ops->transfer(dev,m,2)==-ENXIO);
    assert(!sf57_i2c_stats(1,&stats) && stats.nack==1 && stats.byte==-1);
    fail_at=2;
    fail_sr|=4;
    bytes=0;
    assert(dev->ops->transfer(dev,m,2)==-EIO && aborts==1);
    assert(!sf57_i2c_stats(1,&stats) && stats.nack==2 && stats.byte==0);
    fail_sr=1<<5;
    bytes=0;
    assert(dev->ops->transfer(dev,m,2)==-EAGAIN && aborts==1);
    SR=8;
    assert(dev->ops->transfer(dev,m,2)==-ETIMEDOUT);
    assert(!sf57_i2c_stats(1,&stats) && stats.timeout==1 && stats.byte==-2);
    assert(stats.transfers==6 && stats.errors==4 && stats.arbitration==1);
    assert(stats.address==0x59 && stats.hz==100000 && stats.sr==8);
    assert(dev->ops->reset(dev)==-EBUSY && !resets);
    SR=4;
    assert(dev->ops->reset(dev)==-EBUSY && !resets);
    SR=0;
    BMR=1;
    assert(dev->ops->reset(dev)==-EBUSY && !resets);
    BMR=3;
    stall_reset=true;
    assert(dev->ops->reset(dev)==-ETIMEDOUT && resets==1);
    stall_reset=false;
    assert(!dev->ops->reset(dev) && resets==2);
    fail_at=0;
    assert(!dev->ops->transfer(dev,m,2));
    bytes=0;
    assert(!i2c_test(1) && resets==2 && bytes==8);
    bytes=0;
    fail_at=1;
    fail_sr=1<<10;
    assert(i2c_reset_test()==-ENXIO && resets==2);
    bytes=fail_at=0;
    assert(!i2c_reset_test() && resets==3 && bytes==16);
    stuck_scl=true;
    assert(dev->ops->reset(dev)==-ETIMEDOUT && resets==4 && BMR==1);
    released();
    puts("PASS I2C 7/10-bit, repeated START, EBB, NACK, arbitration, timeout and reset");
}

int main(void) {
    serial_tests();
    spi_tests();
    i2c_tests();
    return 0;
}
"""

serial = body(chip / "sf57_serial.c")
app = body(board / "apps/busctl.c")
parts = [
    preamble,
    body(src / "nuttx/include/nuttx/dma/dma.h"),
    body(chip / "sf57_regs.h"),
    body(chip / "sf57_iochip.h"),
    body(chip / "include/peripherals.h"),
    body(chip / "include/sf57_bus.h"),
    body(chip / "sf57_pinmux.c"),
    serial[serial.index("#define UART_M0"):serial.index("static void sf57_uart_hw_init")],
    serial[serial.index("#define UART_DMAR"):serial.index("static int sf57_ioctl")].rsplit("#endif", 1)[0],
    serial[serial.index("static void sf57_irqbit"):serial.index("static void sf57_rxint")],
    body(chip / "sf57_spi.c"),
    body(chip / "sf57_i2c.c"),
    "#ifdef CONFIG_SF57_I2C",
    app[app.index("#if defined(CONFIG_SF57_EPD_INPUT)"):app.index("int main(")],
    model, tests,
]
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / "sf57_bus.c"
    source.write_text("\n".join(parts))
    exe = source.with_suffix("")
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    str(source), "-o", str(exe)], check=True, cwd=tmp)
    subprocess.run([str(exe)], check=True, timeout=10, cwd=tmp)
