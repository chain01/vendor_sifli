"""Run the SF57 QuickApp WAV workers against audioctl's host PCM model."""
import ast
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import wave

root = Path(__file__).resolve().parents[5]
inc = root / "nuttx/include"
apps = root / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps"

# Reuse the model without executing audioctl's command-line test suite.
fixture = Path(__file__).with_name("sf57_audioctl.py")
parts = {node.targets[0].id: ast.literal_eval(node.value)
         for node in ast.parse(fixture.read_text()).body
         if isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name)
         and node.targets[0].id in ("pre", "model")}


def body(path):
    return re.sub(r"^#\s*include <(?:nuttx/.*|arch/.*|sys/statfs.h|mqueue.h)>.*$",
                  "", path.read_text(), flags=re.M)


adapter = r"""
#undef main
#undef open
#undef unlink
#undef mq_timedreceive
#include "sf57_qa_audio.h"

#define CONFIG_NAME_MAX 32
#define CONFIG_PATH_MAX 256
#define RECORD "/data/quickapp/cache/test.app/record.wav"
static struct sf57_qa_audio_s job;
static int qa_open(const char *path, int flags, ...) {
    if (!strncmp(path, "/dev/audio/", 11)) return host_open(path, flags);
    assert(!strncmp(path, "/data/", 6) || !strncmp(path, "/etc/data/", 10));
    assert(flags & O_NOFOLLOW);
    if (flags & O_CREAT) {
        assert(!strcmp(path, "/data/.sf57-qa-tmp/test.app") && (flags & O_EXCL));
    } else assert((flags & O_ACCMODE) == O_RDONLY);
    return open(path + 1, flags, 0600);
}
static int qa_rename(const char *a, const char *b) {
    assert(!strncmp(a, "/data/", 6) && !strncmp(b, "/data/", 6));
    if (fail("rename") && strstr(a, "qa-tmp")) return error(EIO);
    return rename(a + 1, b + 1);
}
static ssize_t qa_receive(mqd_t mq, char *buf, size_t n, unsigned *prio,
                          const struct timespec *deadline) {
    assert(sf57_qa_busy());
    assert(deadline->tv_nsec >= 0 && deadline->tv_nsec < 1000000000L);
    if (fail("compete")) assert(sf57_qa_play(&job, RECORD, 10) == -EBUSY);
    ssize_t result = host_receive(mq, buf, n, prio, deadline);
    if (job.frames >= 512 && fail("stop")) sf57_qa_stop(&job);
    if (job.frames >= 512 && fail("cancel")) sf57_qa_cancel(&job);
    return result;
}
#define open qa_open
#define rename qa_rename
#define mkdir(p, m) mkdir((p) + 1, m)
#define unlink(p) unlink((p) + 1)
#define stat(p, s) stat((p) + 1, s)
#define mq_timedreceive qa_receive
"""

post = r"""
#undef open
int main(int argc, char **argv) {
    assert(argc == 4);
    fault = getenv("AUDIO_FAULT");
    if (fail("before")) sf57_qa_stop(&job);
    int ret = argv[1][0] == 'r' ? sf57_qa_record(&job, argv[2], atoi(argv[3]))
                                : sf57_qa_play(&job, argv[2], atoi(argv[3]));
    assert(!sf57_qa_busy() && !queue && !named && !device[0].open && !device[1].open);
    if (played) fclose(played);
    if (fail("stop") && argv[1][0] == 'r') assert(job.frames == 768);
    if (fail("cancel") || fail("before") || (fail("stop") && argv[1][0] == 'p'))
        assert(ret == -ECANCELED);
    return ret ? 1 : 0;
}
"""

code = "\n".join((parts["pre"], body(inc / "mqueue.h"),
                  body(inc / "nuttx/audio/audio.h"), "#define SF57_FS_SIZE 4194304",
                  parts["model"], adapter, body(apps / "sf57_qa_audio.c"), post))
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out / "model.c").write_text(code)
    exe = out / "audio"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", "-Wno-unused-function", "-I", str(apps),
                    "model.c", "-o", str(exe)], check=True, cwd=tmp)
    name = "/data/quickapp/cache/test.app/record.wav"
    target = out / name[1:]
    target.parent.mkdir(parents=True)
    staging = out / "data/.sf57-qa-tmp/test.app"
    backup = out / "data/.sf57-qa-bak/test.app"

    def run(op, value, path=name, fault="", ok=True):
        result = subprocess.run([str(exe), op, path, str(value)], cwd=tmp,
                                env=dict(os.environ, AUDIO_FAULT=fault), timeout=6,
                                text=True, capture_output=True)
        assert result.returncode == (0 if ok else 1), (op, path, fault,
                                                        result.stdout, result.stderr)
        assert not staging.exists() and not backup.exists()
        return result.stdout

    assert "mic_peak=16384" in run("record", 1001)
    with wave.open(str(target)) as wav:
        assert wav.getparams()[:4] == (1, 2, 16000, 16016)
        assert wav.readframes(2) == struct.pack("<hh", -15384, -16384)
    content = target.read_bytes()
    for fault in ("space", "ram", "busy", "odd", "register", "alloc", "enqueue",
                  "start", "ioerr", "badptr", "truncated", "short", "refill",
                  "late", "disk", "rename", "cancel", "before", "timeout"):
        run("record", 1200, fault=fault, ok=False)
        assert target.read_bytes() == content, fault
    for limit in (0, 60001, -1):
        run("record", limit, ok=False)
    for path in ("/data/else.wav", "/etc/data/fake.wav", name.replace("test.app", "..")):
        run("record", 10, path=path, ok=False)
    target.rename(backup)
    run("play", 25, fault="compete")
    assert target.read_bytes() == content
    assert (out / "tx.raw").read_bytes() == struct.pack("<hh", -3846, -4096) * 8008
    run("play", 101, ok=False)
    for fault in ("stop", "cancel", "before", "badptr", "late"):
        run("play", 10, fault=fault, ok=False)
    run("record", 1000, fault="stop")
    assert len(target.read_bytes()) == 44 + 768 * 2
    run("record", 1)
    assert len(target.read_bytes()) == 44 + 16 * 2
    for path in ("/etc/data/app/test.app/music.wav", "/data/quickapp/files/test.app/x.wav"):
        file = out / path[1:]
        file.parent.mkdir(parents=True)
        file.write_bytes(content)
        run("play", 0, path=path)
        assert not any((out / "tx.raw").read_bytes())
        padded = b"JUNK" + struct.pack("<I", 3) + b"abc\0"
        tagged = content[:4] + struct.pack("<I", len(content) + len(padded) - 8)
        file.write_bytes(tagged + content[8:12] + padded + content[12:])
        run("play", 100, path=path)
        assert (out / "tx.raw").read_bytes() == content[44:]
        for invalid in (content[:10], content[:16] + b"\xff" * 4 + content[20:], content[:-1], b"junk" + content[4:],
                        content[:24] + struct.pack("<I", 8000) + content[28:]):
            file.write_bytes(invalid)
            run("play", 20, path=path, ok=False)
    target.unlink()
    target.mkdir()
    run("record", 10, ok=False)
    assert target.is_dir()
    target.rmdir()
    run("record", 60000)
    assert target.stat().st_size == 44 + 1920000

print("sf57_qa_audio: PASS")
