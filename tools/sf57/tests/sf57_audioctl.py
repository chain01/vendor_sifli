"""Exercise the real audioctl command and NuttX audio structures on a mock host."""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import wave

src = Path(__file__).resolve().parents[5]
inc = src / "nuttx/include"
board = src / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"
app = board / "apps/audioctl.c"


def body(path):
    return re.sub(r"^#\s*include <(?:nuttx/.*|arch/.*|sys/statfs.h|mqueue.h)>.*$", "",
                  path.read_text(), flags=re.M)


pre = r"""
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE 1
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define CONFIG_AUDIO 1
#define FAR
#define CODE
#define _AUDIOIOC(n) (n)
typedef int mutex_t;
#define NXMUTEX_INITIALIZER 0
static int nxmutex_trylock(mutex_t *m) { assert(!*m); *m = 1; return 0; }
static int nxmutex_unlock(mutex_t *m) { assert(*m); *m = 0; return 0; }
struct dq_entry_s { struct dq_entry_s *next,*prev; };
"""

model = r"""
static struct device {
    bool open, reserved, configured, registered, started, final;
    unsigned rate, alloc, head, count, frames;
    struct ap_buffer_s *buf[6];
} device[2];
static const char *fault;
static bool queue, named;
static FILE *played;
static int error(int n) { errno = n; return -1; }
static bool fail(const char *what) { return fault && !strcmp(what, fault); }

static bool removable;
static size_t allocated, tf_written;
#define MSDOS_SUPER_MAGIC 0x4d44
#define LITTLEFS_SUPER_MAGIC 0x0a732923
struct statfs { unsigned f_type, f_bsize, f_bavail; };
static int statfs(const char *path, struct statfs *fs) {
    if (!strcmp(path, "/data")) {
        fs->f_type = LITTLEFS_SUPER_MAGIC;
        fs->f_bsize = 4096;
        fs->f_bavail = fail("space") ? 8 : SF57_FS_SIZE/4096;
        return 0;
    }
    assert(!strcmp(path, "/mnt/tf"));
    fs->f_type = fail("unmounted") ? 0 : MSDOS_SUPER_MAGIC;
    return 0;
}
#ifdef CONFIG_SF57_SDCARD
void sf57_tf_status(struct sf57_tf_status_s *s) {
    s->ready = true; s->present = !fail("removed"); s->probing = false;
    s->changes = 8 + ((fail("swap") && device[1].frames > 512) ||
                      (fail("swap_write") && tf_written > 0));
}
#endif

static int host_open(const char *path, int flags, ...) {
    if (!strncmp(path, "/data/", 6) || !strncmp(path, "/mnt/tf/", 8)) {
        size_t prefix = path[1] == 'm' ? 8 : 6;
        removable = prefix == 8;
        assert(!fail("space") && !fail("ram") && !fail("oversize"));
        assert(!strchr(path + prefix, '/') && (flags & O_NOFOLLOW));
        assert(!fail("unmounted") && !fail("removed"));
        if (flags & O_CREAT) assert((flags & O_EXCL) && !(flags & O_TRUNC));
        if ((flags & O_CREAT) && removable) assert(allocated == 16384);
        return open(path + prefix, flags, 0600);
    }
    assert(!strcmp(path, "/dev/audio/pcm0") || !strcmp(path, "/dev/audio/pcm1"));
    int dir = path[strlen(path) - 1] - '0';
    assert(!device[dir].open && flags == O_RDWR);
    device[dir].open = true;
    return 100 + dir;
}
static int host_close(int fd) {
    if (fd < 100) return close(fd);
    struct device *d = &device[fd-100];
    assert(d->open && !d->started && !d->reserved && !d->registered && !d->alloc);
    d->open = false;
    return 0;
}
static void *host_malloc(size_t size) {
    if (fail("ram")) return NULL;
    if (removable) assert(size <= 2048);
    allocated = size;
    return malloc(size);
}
static ssize_t host_write(int fd, const void *p, size_t n) {
    if (!removable) assert(!device[1].open && !device[1].started);
    else {
        assert((size_t)lseek(fd, 0, SEEK_CUR) == tf_written);
        if (!tf_written) assert(n == 16384 && !memcmp(p, "RIFF", 4));
        if (device[1].started) assert(n == 16384 - tf_written%16384);
        else {
            assert(!device[1].open && n < 16384);
            assert(tf_written + n == 44 + 4*device[1].frames);
            if (fail("tail")) return error(ENOSPC);
        }
        if (fail("swap_write")) assert(!tf_written);
        if (fail("swap_write") || fail("shortwrite")) n = n > 701 ? 701 : n;
        ssize_t result = write(fd, p, n);
        assert(result == (ssize_t)n);
        tf_written += n;
        return result;
    }
    if (fail("disk") && n > 44) return error(ENOSPC);
    return write(fd, p, n > 101 ? 101 : n);
}
static ssize_t host_read(int fd, void *p, size_t n) {
    return read(fd, p, n > 101 ? 101 : n);
}
static int host_unlink(const char *path) {
    assert(!strncmp(path, "/data/", 6));
    return unlink(path+6);
}
static int host_ioctl(int fd, int cmd, uintptr_t arg) {
    int rx = fd - 100;
    assert(rx == 0 || rx == 1);
    struct device *d = &device[rx];
    struct audio_buf_desc_s *b = (void *)arg;
    assert(d->open);
    switch (cmd) {
    case AUDIOIOC_GETCAPS: {
        struct audio_caps_s *caps = (void *)arg;
        assert(caps->ac_len == sizeof(*caps));
        caps->ac_channels = rx + 1;
        caps->ac_format.hw = 1 << (AUDIO_FMT_PCM - 1);
        caps->ac_controls.b[0] = rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT;
        return sizeof(*caps);
    }
    case AUDIOIOC_RESERVE:
        if (fail("busy")) return error(EBUSY);
        assert(!d->reserved); d->reserved = true; break;
    case AUDIOIOC_CONFIGURE: {
        struct audio_caps_s *c = &((struct audio_caps_desc_s *)arg)->caps;
        assert(d->reserved && c->ac_len == sizeof(*c));
        assert(c->ac_type == (rx ? AUDIO_TYPE_INPUT : AUDIO_TYPE_OUTPUT));
        assert(c->ac_subtype == AUDIO_FMT_PCM && c->ac_channels == rx+1);
        assert(c->ac_format.b[0] == AUDIO_SUBFMT_PCM_S16_LE);
        assert(c->ac_controls.b[2] == 16);
        d->rate = c->ac_controls.hw[0];
        d->configured = true; break;
    }
    case AUDIOIOC_GETBUFFERINFO: {
        struct ap_buffer_info_s *info = (void *)arg;
        info->nbuffers = 6;
        info->buffer_size = fail("odd") ? 1023 : 1024;
        break;
    }
    case AUDIOIOC_REGISTERMQ:
        assert(queue && d->configured && arg == 42);
        if (fail("register")) return error(EIO);
        d->registered = true; break;
    case AUDIOIOC_ALLOCBUFFER: {
        assert(d->registered && b->numbytes == 1024 && d->alloc < 6);
        if (fail("alloc") && d->alloc == 3) {
            *b->u.pbuffer = (void *)1;
            return error(ENOMEM);
        }
        struct ap_buffer_s *p = calloc(1, sizeof(*p) + b->numbytes);
        assert(p);
        p->samp = (uint8_t *)(p + 1);
        p->nmaxbytes = b->numbytes;
        *b->u.pbuffer = p;
        d->alloc++;
        return sizeof(*b);
    }
    case AUDIOIOC_ENQUEUEBUFFER: {
        struct ap_buffer_s *p = b->u.buffer;
        assert(d->registered && !d->final && d->count < 6);
        assert(!p->curbyte && p->nbytes && p->nbytes == b->numbytes);
        assert(!(p->nbytes % (rx ? 4 : 2)) && p->nbytes <= p->nmaxbytes);
        if (fail("enqueue") && d->count == 2) return error(EIO);
        if (fail("refill") && d->frames) return error(EIO);
        d->final = !!(p->flags & AUDIO_APB_FINAL);
        assert(d->final || p->nbytes == p->nmaxbytes);
        d->buf[(d->head+d->count++)%6] = p;
        break;
    }
    case AUDIOIOC_START:
        assert(d->count && !d->started);
        if (fail("start") || (fail("txstart") && !rx)) return error(EIO);
        d->started = true; break;
    case AUDIOIOC_STOP:
        assert(d->started); d->started = false;
        if (!fault) assert(!d->count && d->final);
        break;
    case AUDIOIOC_RELEASE:
        assert(!d->started && d->reserved);
        d->count = 0; d->reserved = false; break;
    case AUDIOIOC_UNREGISTERMQ:
        assert(queue && d->registered && arg == 42);
        d->registered = false; break;
    case AUDIOIOC_FREEBUFFER:
        assert(!d->count && d->alloc);
        d->alloc--; free(b->u.buffer); return sizeof(*b);
    default: assert(0);
    }
    return 0;
}
static int host_mq_open(const char *name, int flags, int mode, struct mq_attr *a) {
    assert(*name == '/' && !queue && mode == 0600 && (flags & O_EXCL));
    assert(a->mq_msgsize == sizeof(struct audio_msg_s) && a->mq_maxmsg >= 16);
    queue = named = true;
    return 42;
}
static int host_mq_unlink(const char *name) {
    assert(*name == '/' && named); named = false; return 0;
}
static int host_mq_close(mqd_t mq) {
    assert(queue && mq == 42); queue = false; return 0;
}
static ssize_t host_receive(mqd_t mq, char *buf, size_t n, unsigned *prio,
                            const struct timespec *deadline) {
    static const int16_t tone[] = {0,765,1414,1848,2000,1848,1414,765,
                                   0,-765,-1414,-1848,-2000,-1848,-1414,-765};
    static bool complete;
    struct audio_msg_s *msg = (void *)buf;
    assert(queue && mq == 42 && !prio && n == sizeof(*msg) && deadline);
    if (fail("timeout")) return error(ETIMEDOUT);
    if (fail("ioerr") || (complete && fail("late"))) {
        msg->msg_id = AUDIO_MSG_IOERR; msg->u.data = EIO; return n;
    }
    if (fail("short") || complete) {
        complete = false; msg->msg_id = AUDIO_MSG_COMPLETE; return n;
    }
    msg->msg_id = AUDIO_MSG_DEQUEUE;
    if (fail("badptr")) { msg->u.ptr = (void *)1; return n; }
    int rx = !device[0].count || (device[1].count &&
                                device[1].frames <= device[0].frames + 1872);
    struct device *d = &device[rx];
    assert(d->started && d->count);
    if (fail("swap")) assert(d->frames <= 512);
    struct ap_buffer_s *p = d->buf[d->head++%6];
    complete = !--d->count && d->final;
    if (rx) {
        int16_t *samples = (void *)p->samp;
        for (int i = 0; i < p->nbytes/4; i++, d->frames++) {
            if (device[0].started) {
                int v = d->frames >= 9872 && d->frames < 25872 ?
                        tone[d->frames % 16] : 0;
                *samples++ = v; *samples++ = v/2;
            } else {
                *samples++ = -32768; *samples++ = d->frames%2 ? 0 : 2000;
            }
        }
        if (fail("truncated")) p->nbytes -= 4;
    } else {
        if (!played) played = fopen("tx.raw", "wb");
        assert(played && fwrite(p->samp, 1, p->nbytes, played) == p->nbytes);
        d->frames += p->nbytes/2; p->nbytes = 0;
    }
    p->flags |= AUDIO_APB_DEQUEUED;
    msg->u.ptr = p;
    return n;
}
#define ioctl host_ioctl
#define malloc host_malloc
#define open host_open
#define close host_close
#define unlink host_unlink
#define write host_write
#define read host_read
#define mq_open host_mq_open
#define mq_close host_mq_close
#define mq_unlink host_mq_unlink
#define mq_timedreceive host_receive
#define main audioctl_main
"""

post = r"""
#undef main
#undef open
int main(int argc, char **argv) {
    fault = getenv("AUDIO_FAULT");
    int result = audioctl_main(argc, argv);
    assert(!queue && !named && !device[0].open && !device[1].open);
    if (played) fclose(played);
    return result;
}
"""

code = "\n".join((pre, body(inc / "mqueue.h"), body(board / "include/sf57_tf.h"),
                  body(board / "include/sf57_epd_layout.h"),
                  body(inc / "nuttx/audio/audio.h"), model, body(app), post))
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    exe = out / "audioctl"
    (out / "model.c").write_text(code)
    compiler = [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "model.c"]
    subprocess.run([*compiler, "-fsyntax-only"], cwd=out, check=True)
    subprocess.run([*compiler, "-DCONFIG_SF57_SDCARD", "-DCONFIG_FS_FAT",
                    "-o", str(exe)], cwd=out, check=True)

    def run(*args, fault=None, ok=True):
        env = os.environ.copy()
        if fault:
            env["AUDIO_FAULT"] = fault
        r = subprocess.run([str(exe), *map(str, args)], env=env, cwd=out,
                           text=True, capture_output=True, timeout=5)
        assert r.returncode == (0 if ok else 1), (args, fault, r.stdout, r.stderr)
        return r.stdout

    assert "pcm1" in run("status")
    assert "tx=1168" in run("tone", 1000, 73)
    data = struct.unpack("<1168h", (out / "tx.raw").read_bytes())
    assert data[0] == data[-1] == 0 and max(data) == 2949 and min(data) == -2949
    assert abs(data[4]) < 100 and abs(data[-4]) < 100
    info = run("mic", 1)
    assert "L samples=16000 peak=32768 rms=32768 nonzero=16000" in info
    assert "R samples=16000 peak=2000 rms=1414 nonzero=8000" in info
    info = run("loop")
    assert "during L samples=12000 peak=2000" in info
    assert "during R samples=12000 peak=1000" in info
    assert info.count("amp1k=0\n") == 4
    amps = [int(v) for v in re.findall(r"during .*amp1k=(\d+)", info)]
    assert len(amps) == 2 and abs(amps[0]-2000) <= 1 and abs(amps[1]-1000) <= 1
    print("PASS status, tone fade, independent mic statistics, delayed 1 kHz loop")

    path = "/data/voice.wav"
    file = out / "voice.wav"
    for rate in (8000, 16000, 32000, 48000):
        run("record", path, 1, rate)
        with wave.open(str(file), "rb") as wav:
            assert wav.getparams()[:4] == (2, 2, rate, rate)
            assert wav.readframes(2) == struct.pack("<4h", -32768, 2000, -32768, 0)
        original = file.read_bytes()
        run("record", path, 1, ok=False)
        assert file.read_bytes() == original
        assert f"{rate} Hz" in run("play", path, 100)
        assert (out / "tx.raw").read_bytes() == struct.pack("<2h", -15384, -16384) * (rate//2)
        file.unlink()

    with wave.open(str(file), "wb") as wav:
        wav.setparams((1, 2, 16000, 3, "NONE", "not compressed"))
        wav.writeframes(struct.pack("<3h", -100, 0, 32767))
    raw = file.read_bytes()
    odd = raw[:4] + struct.pack("<I", len(raw)+2) + raw[8:12] + b"JUNK\x01\0\0\0x\0" + raw[12:]
    file.write_bytes(odd)
    run("play", path)
    assert (out / "tx.raw").read_bytes() == struct.pack("<3h", -50, 0, 16383)
    for offset, value in [(0, b"RF64"), (16, b"\xff"*4), (20, b"\x03"),
                          (22, b"\x03"), (24, struct.pack("<I", 44100)),
                          (28, b"\x00\x00"), (32, b"\x04"), (34, b"\x08"),
                          (40, b"\x05"), (40, b"\x08")]:
        file.write_bytes(raw[:offset] + value + raw[offset+len(value):])
        run("play", path, ok=False)
    file.unlink()
    print("PASS exclusive WAV creation, four rates, stereo downmix, mono, RIFF validation")

    for args in [("record", "/data/../x.wav"), ("record", path, 1, 44100),
                 ("mic", 0), ("tone", 8000), ("tone", 1000, 20, 21),
                 ("record", path, 61), ("play", path, "-1")]:
        run(*args, ok=False)
    for fault in ("space", "ram", "busy", "odd", "register", "alloc", "enqueue", "refill",
                  "start", "timeout", "short", "badptr", "truncated", "ioerr", "late", "disk"):
        run("record", path, 1, fault=fault, ok=False)
        assert not file.exists()
    run("loop", fault="txstart", ok=False)
    run("record", path, 24, 48000, fault="oversize", ok=False)
    assert not file.exists()
    print("PASS /data staged recording after RX shutdown, low RAM, space and size limits")
    print("PASS argument limits, partial I/O, faults, timeout, resource cleanup")

    tf = "/mnt/tf/voice.wav"
    for fault in ("removed", "unmounted"):
        run("record", tf, 1, fault=fault, ok=False)
        assert not file.exists()
    for fault, length in [("swap", 0), ("swap_write", 701), ("tail", 3*16384)]:
        run("record", tf, 1, fault=fault, ok=False)
        assert file.stat().st_size == length
        file.unlink()
    for rate, fault in [(16000, None), (48000, None), (8000, "shortwrite")]:
        run("record", tf, 1, rate, fault=fault)
        original = file.read_bytes()
        assert len(original) == 44 + 4*rate
        with wave.open(str(file), "rb") as wav:
            assert wav.getparams()[:4] == (2, 2, rate, rate)
            expected = struct.pack("<4h", -32768, 2000, -32768, 0) * (rate//2)
            assert wav.readframes(rate) == expected
        run("record", tf, 1, ok=False)
        assert file.read_bytes() == original
        assert f"tx={rate}" in run("play", tf)
        file.unlink()
    print("PASS 16 KiB TF batches, header and APB splits, tail and short writes")
    print("PASS mounted TF only, media replacement, no overwrite or path deletion")
