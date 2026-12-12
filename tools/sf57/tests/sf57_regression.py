"""Run from anywhere with Python 3 and a host C11 compiler. No target hardware.
Extract C bodies from this checkout and inject controlled, synthetic inputs.
Exit 1 means a failed oracle.
"""
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
chip = src / 'vendor/sifli/chips/sf32lb57x'
usb = (chip / 'sf57_usbdev.c').read_text()
panel_dir = chip.parents[1] / 'boards/sf32lb57x/drivers/display'
panel = (panel_dir / 'co5300.c').read_text()
panel_h = (panel_dir / 'co5300.h').read_text()
lcdc_h = (chip / 'include/lcdc.h').read_text()
timer = (chip / 'sf57_oneshot.c').read_text()
timer_h = (src / 'nuttx/include/nuttx/timers/oneshot.h').read_text()
usb_h = (src / 'nuttx/include/nuttx/usb/usbdev.h').read_text()
epic = (chip / 'sf57_epic.c').read_text()
rtc = (chip / 'sf57_rtc.c').read_text()
checksum = (chip / 'sf57_chksum.c').read_text()
aic = (chip.parents[1] / 'boards/sf32lb57x/drivers/wireless/aic8800/port/aic_net.c').read_text()

def bodies(text, *names):
    chunks = []
    for name in names:
        m = re.search(r'^[\w *]+\b' + name + r'\([^;{}]*?\)\s*\n\{.*?^\}', text, re.M | re.S)
        if not m:
            raise ValueError(name)
        chunks.append(m[0])
    return '\n'.join(chunks) + '\n'

def defines(text, *names):
    return ''.join(re.search(r'^#define\s+' + name + r'\s+.*$', text, re.M)[0] + '\n' for name in names)

code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#define OK 0
typedef int irqstate_t;
#define enter_critical_section() 0
#define leave_critical_section(f) ((void)(f))
#define up_trigger_irq(n,cpu) ((void)0)
#define modifyreg16(r,m,v) ((void)0)
#define SF57_USBC_INTRTX 6
#define FAR
static int failures;
static void check(const char *label, long actual, long expected) {
    printf("%-5s %s   actual=%ld expected=%ld\n", actual==expected?"PASS":"FAIL",label,actual,expected);
    failures += (actual!=expected);
}
struct usbdev_ep_s { int pad; };
struct usbdev_req_s {
    uint8_t *buf; size_t len,xfrd; int flags,result;
    void (*callback)(struct usbdev_ep_s *,struct usbdev_req_s *);
};
struct sf57_usbdev_s;
''' + usb[usb.index('struct sf57_req_s\n{'):usb.index('struct sf57_usbdev_s\n{')] + defines(
    usb, 'USB_TXCSR_FIFONOTEMPTY', 'USB_TXCSR_FLUSHFIFO', 'USB_TXCSR_P_SENTSTALL',
    'USB_TXCSR_MODE','USB_TXCSR_TXPKTRDY','USB_RXCSR_RXPKTRDY') + defines(usb_h,'USBDEV_REQFLAGS_NULLPKT') + r'''
static int g_rx_events,g_rx_bytes,g_rx_last,g_rx_ep,g_sub_log[16],g_tx_events;
static int rxcount, drained, txpackets, callbacks;
#define SF57_EP_RXCSR(x) 1
#define SF57_EP_RXCOUNT(x) 2
#define SF57_EP_CSR(x) 3
#define SF57_FIFO(x) 4
#define getreg16(r) ((r)==1 ? USB_RXCSR_RXPKTRDY : ((r)==2 ? rxcount : 0))
#define getreg8(r) (++drained)
#define putreg8(v,r) ((void)(v))
#define putreg16(v,r) do{if ((r)==3 && ((v)&USB_TXCSR_TXPKTRDY)) txpackets++;}while(0)
#define sf57_ep0_submit(p,q) (-EINVAL)
static void completed(struct usbdev_ep_s *ep,struct usbdev_req_s *q) {callbacks++;}
''' + bodies(usb,'sf57_req_complete','sf57_req_enqueue','sf57_req_dequeue','sf57_txstart',
             'sf57_txdone','sf57_rxready','sf57_ep_submit','sf57_ep_cancel') + r'''
static void usb_cases(void){
    uint8_t buf[256]={0};
    struct sf57_ep_s in={.epphy=1,.in=true,.maxpacket=64};
    struct sf57_req_s tx={.req={.buf=buf,.len=64,.flags=USBDEV_REQFLAGS_NULLPKT,.callback=completed}};
    sf57_ep_submit(&in.ep,&tx.req);
    sf57_txdone(&in);
    check("USB IN 64 / NULLPKT: TXPKTRDY count after first ACK",txpackets,2);
    check("USB IN 64 / NULLPKT: callbacks before ZLP ACK",callbacks,0);
    sf57_txdone(&in);
    check("USB IN 64 / NULLPKT: callbacks after second ACK",callbacks,1);
    for(int len=0;len<=128;len+=len==0?63:(len<=64?1:63)){
      for(int flag=0;flag<2;flag++){
        tx.req.len=len; tx.req.flags=flag; txpackets=callbacks=0;
        sf57_ep_submit(&in.ep,&tx.req);
        int data=len?(len+63)/64:1;
        int packets=data+(len>0 && len%64==0 && flag);
        for(int k=0;k<packets;k++) sf57_txdone(&in);
        char label[96]; snprintf(label,sizeof(label),"USB IN: len=%d flag=%d packet count and one callback",len,flag);
        check(label,txpackets==packets && callbacks==1 && tx.req.xfrd==len,1);
      }
    }
    struct sf57_ep_s out={.epphy=1,.maxpacket=64};
    struct sf57_req_s a={.req={.buf=buf,.len=64,.callback=completed}};
    struct sf57_req_s b={.req={.buf=buf+64,.len=64,.callback=completed}};
    sf57_ep_submit(&in.ep,&a.req);
    sf57_ep_submit(&in.ep,&b.req);
    sf57_ep_cancel(&in.ep,&a.req);
    check("USB IN: after cancel(A), B active",in.active==&b,1);
    sf57_txdone(&in);
    sf57_ep_submit(&out.ep,&a.req);
    sf57_ep_submit(&out.ep,&b.req);
    sf57_ep_cancel(&out.ep,&a.req);
    check("USB OUT: after cancel(A), B active",out.active==&b,1);
    rxcount=8; drained=0;
    sf57_rxready(&out);
    check("USB OUT: FIFO bytes read",drained,8);
    check("USB OUT: B delivered bytes",b.req.xfrd,8);
    struct sf57_ep_s paused={.epphy=2,.maxpacket=64};
    drained=0;
    sf57_rxready(&paused);
    check("USB OUT: no request, packet retained",drained,0);
    sf57_ep_submit(&paused.ep,&a.req);
    sf57_rxready(&paused);
    check("USB OUT: retained bytes delivered",a.req.xfrd,8);
    check("USB OUT: retained packet consumed once",drained,8);
    struct sf57_ep_s shortbuf={.epphy=2,.maxpacket=64};
    struct sf57_req_s small={.req={.buf=buf,.len=4,.callback=completed}};
    int submitted=sf57_ep_submit(&shortbuf.ep,&small.req);
    rxcount=8; drained=0;
    if(submitted==0) sf57_rxready(&shortbuf);
    check("USB OUT: 8 into 4, submission or completion reports error",submitted<0 || small.req.result<0,1);
}
'''
code += r'''
typedef int irqstate_t;
#define up_irq_save() 0
#define up_irq_restore(f) ((void)(f))
#define sf57_lptim_disable() ((void)0)
#define sf57_lptim_count() 4000u
#define getreg32(r) 0u
#define LPTIM_ISR_OF 1
#define SF57_CAL_DEFAULT_HZ 10000u
struct oneshot_lowerhalf_s {const struct ops *ops;};
struct ops {
 int (*cancel)(struct oneshot_lowerhalf_s *,struct timespec *);
 int (*current)(struct oneshot_lowerhalf_s *,struct timespec *);
};
static struct sf57_oneshot_s {bool running; uint32_t hz,last_arr;} g_sf57_oneshot;
''' + bodies(timer,'sf57_lptim_stop','sf57_oneshot_cancel','sf57_oneshot_current') + bodies(
    timer_h,'oneshot_current','oneshot_cancel') + r'''
long millis(struct timespec t){ return t.tv_sec*1000L+t.tv_nsec/1000000L; }
static void timer_cases(void) {
    struct ops ops={sf57_oneshot_cancel,sf57_oneshot_current};
    struct oneshot_lowerhalf_s lower={&ops};
    struct timespec ts={0};
    g_sf57_oneshot=(struct sf57_oneshot_s){true,10000,10000};
    oneshot_current(&lower,&ts);
    check("oneshot: elapsed ms before cancel",millis(ts),400);
    oneshot_cancel(&lower,&ts);
    check("oneshot: remaining ms, 1000 ms timer at 400 ms",millis(ts),600);
    oneshot_cancel(&lower,&ts);
    check("oneshot: remaining ms on second cancel",millis(ts),0);
}
#undef getreg32
#define rtc_time tm
enum {RTC_ISR, RTC_TR, RTC_DR, RTC_MARKER_ADDR};
static unsigned regs[4];
#define SET_MARKER 1234
#define putreg32(v,r) (regs[r]=(v))
#define getreg32(r) (regs[r])
#define modifyreg32(r,a,b) ((void)0)
#define wait_rtc_mask(r,a,b,c) false
''' + defines(rtc,'ISR_INIT','CENTURY_20XX') + bodies(rtc,'to_bcd','leap_year','days_in_month','valid_calendar','encode_time','encode_day','write_calendar') + r'''
static void rtc_cases(void){
    struct tm t={.tm_year=125,.tm_mon=9,.tm_mday=1};
    check("RTC: force INITF timeout",write_calendar(&t),-ETIMEDOUT);
    check("RTC: INIT cleared on error",!!(regs[RTC_ISR]&ISR_INIT),0);
}
#undef getreg32
#undef putreg32
enum {EOF_IRQ, STATUS};
static bool g_irq_attached=true;
static struct {int irqs;} g_stats;
static int g_irq_events;
static unsigned ticks,busy_until;
#define getreg32(r) ((r)==STATUS ? (++ticks<busy_until) : EOF_EVENT)
#define putreg32(v,r) ((void)0)
#define nxsem_reset(s,c) ((void)0)
static int wait_result;
#define nxsem_tickwait_uninterruptible(s,t) (g_irq_events=EOF_EVENT,wait_result)
#define UP_DSB() ((void)0)
#define MSEC2TICK(t) (t)
#define clock_systime_ticks() (ticks)
''' + defines(epic,'EOF_EVENT','ERROR_EVENTS') + bodies(epic,'run_engine') + r'''
static void epic_cases(void){
    /* A synthetic clock advances one tick per status read. Never hang the host. */
    wait_result=-ETIMEDOUT;
    check("EPIC: missing completion IRQ",run_engine(true),-ETIMEDOUT);
    wait_result=0;
    busy_until=3; ticks=0;
    check("EPIC: IRQ, brief drain",run_engine(true),0);
    busy_until=200; ticks=0;
    check("EPIC: polling, drain well over budget",run_engine(false),-ETIMEDOUT);
    ticks=0;
    check("EPIC: IRQ, drain well over same budget",run_engine(true),-ETIMEDOUT);
    printf("      status reads on long IRQ path = %u (simulated ticks, not elapsed hardware time)\n",ticks);
}
''' + bodies(checksum,'sf57_fold64','checksum') + r'''
static void checksum_cases(void){
    uint8_t data[1604];
    uint32_t state=17;
    for(int i=0;i<1604;i++){ state=state*1664525u+1013904223u; data[i]=state>>24; }
    int mismatches=0;
    for(int off=0;off<4;off++) for(int len=0;len<=1600;len++){
        int cut=(len*31)%(len+1);
        unsigned ref=0xabcd;
        for(int i=0;i<len;i++) ref+=((unsigned)data[off+i])<<(i%2?0:8);
        while(ref>>16) ref=(ref&65535)+(ref>>16);
        bool odd=false;
        uint16_t sum=checksum(0xabcd,data+off,cut,&odd);
        sum=checksum(sum,data+off+cut,0,&odd);
        sum=checksum(sum,data+off+cut,len-cut,&odd);
        mismatches+=(ref!=sum || odd!=(len%2));
    }
    check("Wi-Fi: segmented checksum mismatches, 6404 inputs",mismatches,0);
}
#include <stdlib.h>
struct net_tx_buf_tag {int hdr; void *buf;};
static struct {
    int net_tx_buf_free_list,l2_mutex,l2_semaphore,net_tx_buf_mutex,net_tx_buf_sema;
    int net_tx_buf_cnt;
    bool net_inited;
} netif_dev;
static unsigned g_tx_reserved;
static int objects,fail_at;
static int create_obj(int *slot) {
    if(objects+1==fail_at) return -ENOMEM;
    objects++; *slot=1; return 0;
}
#define aic_co_list_init(l) ((void)0)
#define aicwf_rtos_mutex_create(slot,...) create_obj(slot)
#define aicwf_rtos_semaphore_create(slot,...) create_obj(slot)
#define aicwf_rtos_semaphore_delete(o) (--objects)
#define aicwf_rtos_mutex_delete(o) (--objects)
#define aic_offsetof() 32u
#define CONFIG_NET_ETH_PKTSIZE 1518
static int live, allocations, drop_at=1, depth;
static struct net_tx_buf_tag *pool[64];
static void *mock_alloc(size_t n) {
    if (++allocations==drop_at) return NULL;
    live++;
    return malloc(n);
}
static void mock_free(void *p) { if(p) { live--;free(p); } }
#define aicwf_rtos_malloc mock_alloc
#define aicwf_rtos_free mock_free
#define aic_co_list_push_back(l,n) (pool[depth++]=(struct net_tx_buf_tag *)(n))
#define aic_co_list_pop_front(l) (depth?pool[--depth]:NULL)
#define aicwf_rtos_semaphore_signal(s,f) 0
void aicwf_net_deinit(void);
''' + defines(aic,'SF57_AIC_TXBUF_CNT') + bodies(aic,'aicwf_net_init','aicwf_net_deinit') + r'''
static void aic_cases(void) {
    fail_at=2;
    check("AIC: second sync object fails, negative status", aicwf_net_init()<0,1);
    check("AIC: live sync objects on early return",objects,0);
    aicwf_net_deinit();
    fail_at=0;
    int ret=aicwf_net_init();
    check("AIC: zero TX tags, negative status",ret<0,1);
    check("AIC: zero TX tags, net_inited",netif_dev.net_inited,0);
    aicwf_net_deinit();
    int bad=0;
    for(drop_at=1;drop_at<=128;drop_at++){
        allocations=0;
        if (aicwf_net_init()>=0 || netif_dev.net_inited || live || objects || depth) bad++;
        aicwf_net_deinit();
    }
    check("AIC: 128 allocation failure points, incomplete rollbacks",bad,0);
    allocations=0; drop_at=0;
    check("AIC: retry initialises all 64 tags",aicwf_net_init()==0 && depth==64,1);
    aicwf_net_deinit();
    check("AIC: resources after deinit",objects+live+depth,0);
}
#define IFHWADDRLEN 6
static uint8_t sta_mac[IFHWADDRLEN];
static uint8_t *source_mac;
static bool carrier;
static struct { bool mac_valid; struct {
    struct { struct { struct { uint8_t ether_addr_octet[IFHWADDRLEN]; } ether; } d_mac; } netdev;
} lower; } g_aic_net;
#define aic_get_mac_address() source_mac
#define sf57_aicwifi_set_link(state) (carrier=(state))
''' + bodies(aic,'sf57_aic_load_mac') + r'''
static void mac_cases(void) {
    source_mac=NULL; carrier=true;
    check("AIC: absent MAC disables link",sf57_aic_load_mac()==-EADDRNOTAVAIL && !carrier,1);
    source_mac=sta_mac;
    check("AIC: all-zero MAC",sf57_aic_load_mac(),-EADDRNOTAVAIL);
    sta_mac[0]=1;
    check("AIC: multicast MAC",sf57_aic_load_mac(),-EADDRNOTAVAIL);
    sta_mac[0]=2; sta_mac[5]=33;
    check("AIC: valid unicast MAC published",sf57_aic_load_mac()==0 && g_aic_net.mac_valid &&
          !memcmp(sta_mac,g_aic_net.lower.netdev.d_mac.ether.ether_addr_octet,IFHWADDRLEN),1);
    carrier=true;
    memset(sta_mac,255,sizeof(sta_mac));
    check("AIC: invalid replacement drops carrier",sf57_aic_load_mac()==-EADDRNOTAVAIL &&
          !carrier && !g_aic_net.mac_valid,1);
}
struct co5300_status_s {uint32_t id,power,brightness;};
static bool g_on,g_reset_blocked;
static int g_brightness,g_recoveries,g_failed;
static int reads,resets,valid_on,reset_result;
static int panel_status_locked(struct co5300_status_s *s) {
    memset(s,0,sizeof(*s));
    if (++reads==valid_on) s->id=0x331100;
    return 0;
}
static int panel_reset_test(void) { resets++; return reset_result; }
static int (*g_reset_panel)(void) = panel_reset_test;
#define syslog(...) ((void)0)
#define nxsig_usleep(t) 0
#define panel_start_locked() 0
''' + defines(panel_h,'CO5300_PANEL_ID') + bodies(panel,'panel_health_locked') + r'''
static void panel_cases(void) {
    g_on=false; g_brightness=255;
    check("CO5300: intentional display off",panel_health_locked()==0 && reads==0 && resets==0,1);
    g_on=true; g_brightness=0;
    check("CO5300: zero brightness",panel_health_locked()==0 && reads==0 && resets==0,1);
    g_brightness=123; valid_on=2;
    check("CO5300: transient zero ignored",panel_health_locked()==0 && reads==2 && resets==0,1);
    reset_result=-EIO;
    check("CO5300: failed reset recorded",panel_health_locked()==-EIO && resets==1 && g_failed==1,1);
    check("CO5300: no reset loop",panel_health_locked()==-EIO && resets==1,1);
    valid_on=reads+1;
    check("CO5300: successful ID read rearms",panel_health_locked()==0 && !g_reset_blocked,1);
    reset_result=0;
    check("CO5300: two zeros request redraw",panel_health_locked()==1 && resets==2 && g_recoveries==1,1);
}
''' + defines(panel, 'XRES', 'YRES') + defines(lcdc_h, 'SF57_LCDC_MAX_STRIDE') + r'''
#define CONFIG_QUICKAPP 1
#define CONFIG_SF57_CO5300_SHADOW_FB 1
typedef uint16_t fb_coord_t;
struct lcd_dev_s;
static uint16_t shadow[XRES * YRES], *g_frame = shadow;
static _Alignas(4) uint8_t tile[65536];
#define SF57_SRAM_BASE ((uintptr_t)tile)
#define SF57_SRAM_SIZE (sizeof(tile) - 8)
#define nxmutex_lock(m) 0
#define nxmutex_unlock(m) ((void)0)
#define window(x0,y0,x1,y1) 0
#define TICK2MSEC(t) (t)
#define write_ram_cmd() 1
static bool g_resync;
static unsigned g_last_ms, g_updates, g_sram_updates, g_pixels;
static int blit_result, partial, full;
static int sf57_lcdc_blit(unsigned cmd, const uint16_t *buf, unsigned w,
                          unsigned h, unsigned stride) {
    check("CO5300: direct source is SRAM", (const uint8_t *)buf == tile, 1);
    return blit_result;
}
static int flush(int x0, int y0, int x1, int y1) {
    if (!x0 && !y0 && x1 == XRES - 1 && y1 == YRES - 1) ++full;
    else ++partial;
    return 0;
}
''' + bodies(panel, 'putarea') + r'''
static void tile_cases(void) {
    ticks = 1234;
    memset(tile, 0x5a, sizeof(tile));
    check("CO5300: contiguous tile maintains shadow and timestamps",
        !putarea(NULL, 2, 3, 0, XRES - 1, tile, XRES * 2) &&
        !memcmp(shadow + 2 * XRES, tile, 4 * XRES) && !shadow[4 * XRES] &&
        g_sram_updates == 1 && g_updates == 1 && g_pixels == 2 * XRES &&
        g_last_ms == 1234, 1);
    tile[32768] = 0x31;
    check("CO5300: unsupported stride uses shadow",
        !putarea(NULL, 0, 1, 0, 1, tile, 32768) && partial == 1 &&
        !memcmp(shadow + XRES, tile + 32768, 4), 1);
    check("CO5300: DMA span crosses SRAM boundary",
        !putarea(NULL, 0, 1, 0, 1, tile + SF57_SRAM_SIZE - 4, 4) &&
        partial == 2, 1);
    check("CO5300: odd edge falls back to shadow",
        !putarea(NULL, 0, 1, 1, 2, tile, 4) && partial == 3, 1);
    blit_result = -EIO;
    check("CO5300: failed transfer schedules recovery",
        putarea(NULL, 0, 1, 0, 1, tile, 4) == -EIO && g_resync &&
        g_updates == 4 && g_sram_updates == 1, 1);
    check("CO5300: resync uses complete shadow",
        !putarea(NULL, 0, 1, 0, 1, tile, 4) && !g_resync &&
        full == 1 && g_sram_updates == 1, 1);
}
int main(void){
    usb_cases(); timer_cases(); rtc_cases(); epic_cases(); checksum_cases(); aic_cases(); mac_cases(); panel_cases();
    tile_cases();
    printf("Failed expectations: %d (several checks may share one root cause)\n",failures);
    return failures!=0;
}
'''
with tempfile.TemporaryDirectory() as scratch:
    cfile = Path(scratch) / 'cases.c'
    exe = Path(scratch) / 'cases'
    cfile.write_text(code)
    subprocess.run(['cc','-O1','-std=c11','-Werror=implicit-function-declaration',str(cfile),'-o',str(exe)],check=True)
    raise SystemExit(subprocess.run([str(exe)],timeout=10).returncode)
