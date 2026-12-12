"""Exercise the real SF57 accelerator validation and error paths on the host."""

import hashlib
import os
import re
import subprocess
import tempfile
from pathlib import Path

vendor = Path(__file__).resolve().parents[5] / 'vendor/sifli'
chip = vendor / 'chips/sf32lb57x'
apps = vendor / 'boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps'
vectors = (apps / 'accel_vectors.h').read_text()


def array(name):
    body = re.search(rf'\b{name}\[.*?\]\s*=\s*\{{(.*?)\n\}};', vectors, re.S)[1]
    return bytes(int(v, 16) for v in re.findall(r'0x([0-9a-f]{2})', body))


for alg in ['sha1', 'sha224', 'sha256']:
    assert array('g_' + alg) == hashlib.new(alg, b'abc').digest()
assert array('g_empty') == hashlib.sha256(b'').digest()
data = bytes((i * 17 + 13) & 255 for i in range(4115))
lengths = re.search(r'g_lengths\[\] = \{(.*?)\};', vectors)[1]
assert array('g_boundary') == b''.join(hashlib.sha256(data[:int(n)]).digest()
                                       for n in lengths.split(','))
print('PASS SHA reference bytes, padding boundaries and DMA continuation')

pre = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define OK 0
#define NXMUTEX_INITIALIZER 0
#define MSEC2TICK(x) (x)
#define SF57_RCC 0x50000000u
#define SF57_RCC_ENR1 (SF57_RCC + 8u)
#define SF57_RCC_ENR2 (SF57_RCC + 12u)
#define SF57_RCC_ESR1 (SF57_RCC + 16u)
#define SF57_RCC_ESR2 (SF57_RCC + 20u)
#define SF57_RCC_AES (1u << 12)
typedef int mutex_t;
static int fail_lock, fail_alloc, locked, allocated, writes, resets;
static unsigned error, ticks, gate1, gate2;
static int nxmutex_lock(int *m) {
    assert(!*m);
    if (fail_lock) return -EINTR;
    *m = 1; locked++; return 0;
}
static void nxmutex_unlock(int *m) { assert(*m); *m = 0; locked--; }
static void *kmm_memalign(size_t a, size_t n) {
    assert(a == 32 && n && n % a == 0);
    if (++allocated == fail_alloc) { allocated--; return NULL; }
    void *p = NULL;
    assert(!posix_memalign(&p, a, n));
    return p;
}
static void kmm_free(void *p) { assert(p); allocated--; free(p); }
static clock_t clock_systime_ticks(void) { return ++ticks; }
static void clean(uintptr_t start, uintptr_t end) {
    assert(start % 32 == 0 && start < end);
}
#define up_clean_dcache clean
#define up_invalidate_dcache clean
static unsigned getreg32(uintptr_t a) {
    if (a == SF57_RCC_ENR1) return gate1;
    if (a == SF57_RCC_ENR2) return gate2;
    return error;
}
static void putreg32(uintptr_t value, uintptr_t a) {
    assert(locked);
    writes++;
    if (a == SF57_RCC_ESR1) gate1 |= value;
    if (a == SF57_RCC_ESR2) gate2 |= value;
    if (a == SF57_RCC + 24) gate1 &= ~value;
    if (a == SF57_RCC + 28) gate2 &= ~value;
}
static void modifyreg32(uintptr_t a, unsigned clear, unsigned set) {
    (void)clear;
    if ((a == SF57_RCC || a == SF57_RCC + 4) && set) resets++;
    assert(locked);
}
"""

checks = r"""
static void clean_exit(void) {
    assert(!locked && !allocated && !gate1 && !gate2);
}
int main(void) {
    uint8_t dst[6144], jpg[sizeof(g_jpeg)], ez[sizeof(g_ezip)];
    uint8_t lz[] = {0x8f,'0','1','2','3','4','5','6','7',8,0,101,0x50,'e','n','d','!','!'};
    struct sf57_image_s img;
    uint32_t crc = 123;
    size_t n = 10;
    memset(dst, 0x5a, sizeof(dst));
    assert(sf57_hash(-1, NULL, 0, dst, 32) == -EINVAL);
    assert(sf57_hash(SF57_SHA1, NULL, 1, dst, 32) == -EINVAL);
    assert(sf57_hash(SF57_SHA256, NULL, 0, dst, 31) == -ENOSPC);
    assert(sf57_crc(99, dst, 1, &crc) == -EINVAL);
    assert(sf57_crc(SF57_CRC32, NULL, 1, &crc) == -EINVAL);
    assert(sf57_decode(SF57_JPEG, g_jpeg, sizeof(g_jpeg), NULL, 0, &img) == 0);
    assert(img.bytes == 2304 && img.format == SF57_I420 && img.stride == 48);
    assert(sf57_decode(SF57_EZIP, g_ezip, sizeof(g_ezip), NULL, 0, &img) == 0);
    assert(img.bytes == 6144 && img.format == SF57_BGRA8888);
    assert(sf57_decode(SF57_EZIP, g_grad3, sizeof(g_grad3), NULL, 0, &img) == 0);
    assert(img.bytes == 3072 && img.format == SF57_RGB565);
    assert(sf57_decode(SF57_EZIP, g_grad4, sizeof(g_grad4), NULL, 0, &img) == 0);
    assert(img.bytes == 4608 && img.format == SF57_ARGB8565);
    assert(sf57_decode(SF57_JPEG, g_jpeg, sizeof(g_jpeg), dst, 2303, &img) == -ENOSPC);
    assert(sf57_decode(SF57_EZIP, g_ezip, sizeof(g_ezip), dst, 6143, &img) == -ENOSPC);
    for (size_t i = 0; i < sizeof(g_jpeg); i++)
        assert(sf57_decode(SF57_JPEG, g_jpeg, i, NULL, 0, &img) < 0);
    for (size_t i = 0; i < sizeof(g_ezip); i++)
        assert(sf57_decode(SF57_EZIP, g_ezip, i, NULL, 0, &img) < 0);
    memcpy(jpg, g_jpeg, sizeof(jpg));
    for (size_t i = 1; i < sizeof(jpg); i++) {
        if (jpg[i-1] == 255 && jpg[i] == 0xc0) {
            jpg[i] = 0xc2;
            assert(sf57_decode(SF57_JPEG, jpg, sizeof(jpg), NULL, 0, &img) < 0);
            jpg[i] = 0xc0;
            jpg[i + 6] = jpg[i + 7] = 0xff;
            assert(sf57_decode(SF57_JPEG, jpg, sizeof(jpg), NULL, 0, &img) < 0);
            break;
        }
    }
    memcpy(ez, g_ezip, sizeof(ez));
    ez[8] = 0xff;
    assert(sf57_decode(SF57_EZIP, ez, sizeof(ez), NULL, 0, &img) < 0);
    assert(sf57_lz4(lz, sizeof(lz), dst, 132, &n) == -ENOSPC && !n);
    uint8_t short_end[] = {0x10,65,1,0,0x50,49,50,51,52,53};
    assert(sf57_lz4(short_end, sizeof(short_end), dst, sizeof(dst), &n) == -ENOTSUP);
    lz[9] = 0;
    assert(sf57_lz4(lz, sizeof(lz), dst, sizeof(dst), &n) < 0 && !n);
    lz[9] = 8;
    lz[11] = 255;
    assert(sf57_lz4(lz, 12, dst, sizeof(dst), &n) < 0 && !n);
    fail_lock = 1;
    assert(sf57_hash(SF57_SM3, NULL, 0, dst, 32) == -EINTR);
    assert(sf57_decode(SF57_EZIP, g_ezip, sizeof(g_ezip), dst, sizeof(dst), &img) == -EINTR);
    fail_lock = 0;
    for (fail_alloc = 1; fail_alloc <= 2; fail_alloc++)
        assert(sf57_decode(SF57_JPEG, g_jpeg, sizeof(g_jpeg), dst, sizeof(dst), &img) == -ENOMEM);
    fail_alloc = 0;
    assert(writes == 0);
    clean_exit();
    assert(sf57_crc(SF57_CRC32, dst, 4, &crc) == -ETIMEDOUT && crc == 123);
    assert(sf57_hash(SF57_SHA256, dst, 12, dst, 32) == -ETIMEDOUT);
    assert(sf57_decode(SF57_JPEG, g_jpeg, sizeof(g_jpeg), dst, sizeof(dst), &img) == -ETIMEDOUT);
    assert(resets == 2);
    error = 0x10;
    assert(sf57_hash(SF57_SHA256, dst, 64, dst, 32) == -EIO);
    assert(sf57_decode(SF57_EZIP, g_ezip, sizeof(g_ezip), dst, sizeof(dst), &img) == -EBADMSG);
    error = 1;
    gate1 = EZIP_GATE;
    assert(sf57_decode(SF57_JPEG, g_jpeg, sizeof(g_jpeg), dst, sizeof(dst), &img) == -EBUSY);
    assert(gate1 == EZIP_GATE);
    gate1 = 0;
    assert(resets == 3);
    clean_exit();
    for (size_t i = 0; i < sizeof(dst); i++) assert(dst[i] == 0x5a);
    return 0;
}
"""

source = pre + (chip / 'include/sf57_accel.h').read_text() + vectors
for name in ['sf57_decode.c', 'sf57_accel.c']:
    source += re.sub(r'^#\s*include .*$', '', (chip / name).read_text(), flags=re.M)
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / 'verify.c'
    path.write_text(source + checks)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-const-variable',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(path), '-o', str(path.with_suffix(''))], check=True)
    subprocess.run([str(path.with_suffix(''))], check=True)
print('PASS real parsers, undersized buffers, allocation/lock errors, MMIO timeout and cleanup')
