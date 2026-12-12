"""Exercise the SF57 PCM lower half with simulated timer and DMA interrupts."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

src = Path(__file__).resolve().parents[5]
inc = src / "nuttx/include/nuttx"
chip = src / "vendor/sifli/chips/sf32lb57x"


def body(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


pre = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <errno.h>
#define CONFIG_AUDIO 1
#define _AUDIOIOC(n) (n)
#define FAR
#define CODE
#define OK 0
#define aligned_data(n) __attribute__((aligned(n)))
#define MSEC2TICK(n) (n)
#define syslog(...) ((void)0)
struct dq_entry_s { void *next, *prev; };
typedef int mutex_t;
typedef unsigned irqstate_t;
typedef int sem_t;
"""

model = r"""
static bool pins[58], active, enabled, prepared, locked, rx;
static unsigned depth, ms, irqs, sent, received, complete, errors, returns;
static int fault;
enum { NORMAL, NODMA, NOPOWER, BADCFG, NOSTART, LOST, IOERR, OVERRUN,
       EARLYSTOP, STOPFAIL, SPAWNFAIL, LATEIRQ, STARVED };
static struct audio_lowerhalf_s *devs[2];
static dma_callback_t callback;
static void *cookie;
static uint8_t *ring;
static int (*worker)(int,char **);
static uint8_t samples[3][1026];
static struct ap_buffer_s buffers[3];

static unsigned enter_critical_section(void) { return depth++; }
static void leave_critical_section(unsigned f) { assert(depth == f+1); depth--; }
static int nxsem_init(sem_t *s,int shared,int val) { *s=val; return 0; }
static int nxsem_post(sem_t *s) { (*s)++; return 0; }
static int nxsem_trywait(sem_t *s) { if (*s<=0) return -EAGAIN; (*s)--; return 0; }
static int nxsem_wait_uninterruptible(sem_t *s) { assert(!depth && *s); return nxsem_trywait(s); }
static int nxsem_tickwait_uninterruptible(sem_t *s,clock_t timeout);
static int nxsig_usleep(unsigned t) { assert(!depth); ms+=t/1000; return 0; }
static clock_t clock_systime_ticks(void) { return ms; }
static int kthread_create(const char *n,int p,int sz,int (*fn)(int,char **),void *args) {
    if (fault==SPAWNFAIL) return -ENOMEM;
    worker=fn;
    return 123;
}
void apb_reference(struct ap_buffer_s *p) { assert(p->crefs); p->crefs++; }
void apb_free(struct ap_buffer_s *p) { assert(!depth && p->crefs>1); p->crefs--; }
static int sf57_pinmux_set_output(unsigned pin,bool high) {
    assert(pin==54 || pin==57);
    if (high && fault==NOPOWER) return -EIO;
    pins[pin]=high;
    return 0;
}
static void cache_range(uintptr_t s,uintptr_t e) {
    assert(!(s%32) && !(e%32) && (e-s==1024 || e-s==2048));
}
#define up_clean_dcache cache_range
#define up_invalidate_dcache cache_range
int sf57_pdm_prepare(unsigned r) { assert(rx && pins[57]); prepared=true; return 0; }
int sf57_dac_prepare(unsigned r) { assert(!rx && !pins[54]); prepared=true; return 0; }
void sf57_dac_enable(void) { assert(active && prepared); enabled=true; }
void sf57_pdm_enable(void) { assert(active && prepared); enabled=true; }
void sf57_pdm_disable(void) { enabled=false; }
void sf57_dac_disable(void) { assert(!pins[54]); enabled=false; }
void sf57_dac_shutdown(void) { assert(!active); prepared=false; }
void sf57_pdm_shutdown(void) { assert(!active); prepared=false; }
uintptr_t sf57_pdm_fifo(void) { return 0x5009a020; }
uintptr_t sf57_dac_fifo(void) { return 0x50088050; }
unsigned sf57_dac_drq(void) { return 41; }
unsigned sf57_pdm_drq(void) { return 36; }
static int cfg(struct dma_chan_s *c,const struct dma_config_s *d) {
    assert(prepared && d->src_width==4 && d->dst_width==4);
    assert(d->src_drq==(rx?36:41) && d->dst_drq==d->src_drq);
    assert(d->src_step==(rx?0:4) && d->dst_step==(rx?4:0));
    return fault==BADCFG?-EINVAL:0;
}
static int cyclic(struct dma_chan_s *c,dma_callback_t cb,void *p,uintptr_t dst,
                  uintptr_t src,size_t len,size_t period) {
    assert(!active && !enabled && locked && len==2048 && period==1024);
    assert((rx?src:dst)==(rx?sf57_pdm_fifo():sf57_dac_fifo()));
    if (fault==NOSTART) return -EIO;
    ring=(uint8_t *)(rx?dst:src);
    assert(!((uintptr_t)ring%32));
    active=true; callback=cb; cookie=p;
    return 0;
}
static int halt(struct dma_chan_s *c) {
    assert(!enabled && locked);
    if (fault==LATEIRQ) callback(c,cookie,-EIO);
    active=false;
    return fault==STOPFAIL?-ETIMEDOUT:0;
}
struct audio_upperhalf_s {
    struct audio_status_s *status;
    unsigned spinlock;
    bool completed;
};
#define spin_lock_irqsave(p) enter_critical_section()
#define spin_unlock_irqrestore(p,f) leave_critical_section(f)
#define audinfo(...) ((void)0)
static void audio_sendmsg(struct audio_upperhalf_s *d,struct audio_msg_s *m) {
    assert(!depth && m->msg_id==AUDIO_MSG_COMPLETE);
}
static struct dma_ops_s ops={.config=cfg,.start_cyclic=cyclic,.stop=halt};
static struct dma_chan_s chan={&ops};
static struct dma_chan_s *get(struct dma_dev_s *d,unsigned ident) {
    assert(!locked && (ident==(rx?1:0)));
    if (fault==NODMA) return NULL;
    locked=true;
    return &chan;
}
static void put(struct dma_dev_s *d,struct dma_chan_s *c) {
    assert(locked && !active); locked=false;
}
static struct dma_dev_s dma={get,put};
static struct dma_dev_s *sf57_dma_get_device(void) { return &dma; }
static void upper(void *priv,uint16_t why,struct ap_buffer_s *p,uint16_t status) {
    assert(!depth);
    if (why==AUDIO_CALLBACK_IOERR) { assert(status && !complete); errors++; }
    else if (why==AUDIO_CALLBACK_COMPLETE) { assert(!locked && !prepared); complete++; }
    else {
        assert(why==AUDIO_CALLBACK_DEQUEUE && !complete && returns<3);
        assert(p==buffers+returns && p->crefs==2);
        if (!status && rx) {
            assert(p->nbytes==(returns==2 && fault!=STARVED?12:1024));
            for(unsigned i=0;i<p->nbytes;i++) assert(p->samp[i]==(uint8_t)irqs);
            received++;
        }
        if (!status && !rx) assert(sent>returns);
        returns++;
    }
}
int audio_register(const char *name,struct audio_lowerhalf_s *d) {
    devs[!strcmp(name,"pcm1")]=d; d->upper=upper; return 0;
}
int audio_unregister(const char *name,struct audio_lowerhalf_s *d) { return 0; }
"""
tests = r"""
static int nxsem_tickwait_uninterruptible(sem_t *s,clock_t timeout) {
    struct stream_s *d=cookie;
    assert(active && enabled && pins[rx?57:54] && !depth && timeout>100);
    if(fault==LOST) return -ETIMEDOUT;
    if(fault==EARLYSTOP && irqs==1) {d->stop=true; return 0;}
    assert(irqs<40);
    uint8_t *p = ring + 1024*(irqs%2);
    ms += (rx?256000:512000)/d->rate;
    irqs++;
    if(rx) memset(p,(uint8_t)irqs,1024);
    else if(p[0]) {
        assert(ms>=120 && sent<3 && p[0]==(sent+1));
        unsigned len=sent==2 && fault!=STARVED ? 6:1024;
        for(unsigned k=0;k<1024;k++) assert(p[k]==(k<len?sent+1:0));
        sent++;
    }
    callback(&chan,d,fault==IOERR?-EIO:1024);
    if(fault==OVERRUN) callback(&chan,d,1024);
    return nxsem_trywait(s);
}
static void run(int what,unsigned rate) {
    fault=what;
    ms=irqs=complete=errors=returns=sent=received=0;
    worker=NULL;
    struct audio_lowerhalf_s *d=devs[rx];
    const struct audio_ops_s *op=d->ops;
    struct audio_caps_s caps={.ac_len=sizeof(caps)};
    assert(op->getcaps(d,AUDIO_TYPE_QUERY,&caps)==sizeof(caps));
    assert(caps.ac_channels==(rx?2:1) && caps.ac_format.hw==32);
    assert(caps.ac_controls.b[0]==(rx?AUDIO_TYPE_INPUT:AUDIO_TYPE_OUTPUT));
    assert(!op->reserve(d) && op->reserve(d)==-EBUSY);
    struct ap_buffer_info_s info={0};
    assert(!op->ioctl(d,AUDIOIOC_GETBUFFERINFO,(uintptr_t)&info));
    assert(info.nbuffers==6 && info.buffer_size==1024);
    caps.ac_type=caps.ac_controls.b[0];
    caps.ac_format.hw=AUDIO_SUBFMT_PCM_S16_LE;
    caps.ac_controls.hw[0]=44100;
    caps.ac_controls.b[2]=16;
    assert(op->configure(d,&caps)==-EINVAL);
    caps.ac_controls.hw[0]=rate;
    assert(!op->configure(d,&caps));
    assert(op->start(d)<0);
    for(int i=0;i<3;i++) {
        struct ap_buffer_s *p=&buffers[i];
        *p=(struct ap_buffer_s){.samp=samples[i]+1,.nmaxbytes=1024,.crefs=1};
        memset(samples[i],i+1,1026);
        p->nbytes=1001;
        assert(op->enqueuebuffer(d,p)==-EINVAL);
        p->nbytes=rx?0:1024;
        if(i==2 && fault!=STARVED) {
            p->nbytes=rx?12:6;
            p->flags=AUDIO_APB_FINAL;
        }
        assert(op->enqueuebuffer(d,p)==0);
        assert(op->enqueuebuffer(d,p)<0);
        assert(p->crefs==2);
    }
    if(fault==SPAWNFAIL) assert(op->start(d)==-ENOMEM);
    else {
        assert(op->start(d)==0 && worker);
        worker(0,NULL);
        assert(complete==1);
        if(what==NORMAL) {
            assert(!errors && (rx?received:sent)==3);
            if(rx) {
                unsigned skipped=(rate*30+255999)/256000;
                assert(irqs==skipped+3 && samples[0][1]==skipped+1);
                assert(samples[2][13]==3);
            }
        }
        else if(what==EARLYSTOP) assert(!errors);
        else assert(errors==1);
    }
    if(what==STOPFAIL) {
        assert(op->stop(d)<0 && op->release(d)<0 && op->reserve(d)<0);
    } else {
        assert(!op->stop(d));
        assert(!op->release(d));
    }
    assert(!depth && !active && !locked && !pins[54] && !pins[57]);
    assert(returns==3 && !prepared && !enabled);
    for(int i=0;i<3;i++) {
        assert(buffers[i].crefs==1 && samples[i][0]==i+1 && samples[i][1025]==i+1);
    }
}
int main(void) {
    struct audio_status_s status={0};
    struct audio_upperhalf_s u={.status=&status};
    for(int early=0;early<4;early++) {
        audio_setstate(&u,AUDIO_STATE_PREPARED);
        assert(!u.completed);
        audio_setstate(&u,AUDIO_STATE_RUNNING);
        if(early%2) audio_complete(&u,NULL,0);
        audio_setstate(&u,AUDIO_STATE_DRAINING);
        if(!(early%2)) {
            assert(status.state==AUDIO_STATE_DRAINING);
            audio_complete(&u,NULL,0);
        }
        assert(status.state==AUDIO_STATE_OPEN);
    }
    puts("PASS upper half COMPLETE before/after STOP and reconfiguration");
    assert(sf57_audio_initialize(54,57)==0);
    for(int i=0;i<2;i++) {
        rx=i;
        run(NORMAL,8000); run(NORMAL,16000); run(NORMAL,32000); run(NORMAL,48000);
        for(int k=NODMA;k<=STARVED;k++) if(k!=STOPFAIL) {
            run(k,16000); run(NORMAL,16000);
        }
        run(STOPFAIL,16000);
    }
    puts("PASS PCM rates, RX warmup/short tail, TX silence/drain, queue, repeated sessions");
    puts("PASS DMA starvation, timeout, overflow, stop, startup failures, power and APB cleanup");
}
"""

upper = (src / "nuttx/audio/audio.c").read_text()


def upper_fn(name):
    # The single-session form is the last prototype above the function body.
    pos = upper.rindex("static inline void " + name + "(")
    end = upper.index("\n}", pos)
    return upper[pos:end+2].replace(")\n#endif\n{", ")\n{", 1)


code = "\n".join((pre, body(inc / "dma/dma.h"), body(inc / "audio/audio.h"),
                  model, body(chip / "sf57_audio.c"), upper_fn("audio_setstate"),
                  upper_fn("audio_complete"), tests))
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out / "driver.c").write_text(code)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "driver.c", "-o", "driver"], cwd=tmp, check=True)
    subprocess.run([str(out / "driver")], cwd=tmp, check=True, timeout=10)
