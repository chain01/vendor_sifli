# SPDX-License-Identifier: Apache-2.0
"""Exercise XIP boundaries and nested fallbacks of SF57's FreeType wrapper."""
from pathlib import Path
import subprocess
import tempfile
root = Path(__file__).resolve().parents[5]
board = root / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"
source = board / "apps/sf57_qa_font.c"
body = source.read_text()
body = body[body.index('#define SF57_QA_FONT'):]
pre = r"""
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "sf57_layout.h"
#include <ft2build.h>
#include FT_FREETYPE_H

#define FIOC_XIPBASE 10
static uintptr_t addr = SF57_APP_BASE;
static off_t bytes = 64;
static int fails, reads, opens, closes, real, mem;
static int test_open(const char *path, int flags) {
    assert(path && flags == O_RDONLY);
    opens++;
    return fails==1 ? -1 : 0;
}
static int test_stat(int fd, struct stat *s) {
    assert(fd==0);
    s->st_mode = fails==3 ? S_IFDIR : S_IFREG;
    s->st_size = bytes;
    return fails==2 ? -1 : 0;
}
static int test_ioctl(int fd, int cmd, unsigned long p) {
    assert(fd==0 && cmd==FIOC_XIPBASE);
    reads++;
    *(uintptr_t *)p=addr;
    return fails==4 ? -1 : 0;
}
static int test_close(int fd) {
    assert(fd==0);
    closes++;
    return 0;
}
#define open test_open
#define fstat test_stat
#define ioctl test_ioctl
#define close test_close
FT_Error FT_New_Memory_Face(FT_Library library, const FT_Byte *base,
                            FT_Long length, FT_Long idx, FT_Face *face) {
    assert(library && face && idx == 5 && length == bytes && (uintptr_t)base == addr);
    assert(closes == 1);
    mem++;
    return fails == 5 ? 8 : 0;
}
FT_Error __real_FT_New_Face(FT_Library library, const char *path,
                           FT_Long idx, FT_Face *face) {
    (void)path;
    assert(library && face && idx == 5);
    real++;
    return 77;
}
"""
post = r"""
static void check(const char *path, int map, int fallback) {
    FT_Face face;
    FT_Library library = (FT_Library)&face;
    mem=opens=closes=reads=real=0;
    int result=__wrap_FT_New_Face(library, path, 5, &face);
    assert(real==fallback && result == 77 * fallback && mem==map);
    assert(closes + (fails == 1) == opens);
    if (!path || strcmp(path, SF57_QA_FONT)) assert(!opens);
}
int main(void) {
    check(NULL,0,1);
    check("/etc/data/font/MiSans-Regular.ttf.backup",0,1);
    check("/data/font/MiSans-Regular.ttf",0,1);
    check(SF57_QA_FONT,1,0);
    for (fails=1; fails<=5; fails++) check(SF57_QA_FONT,fails==5,1);
    fails=0;
    bytes=0; check(SF57_QA_FONT,0,1);
    bytes=-1; check(SF57_QA_FONT,0,1);
    bytes=SF57_APP_LIMIT+1; check(SF57_QA_FONT,0,1);
    bytes=SF57_APP_LIMIT; check(SF57_QA_FONT,1,0);
    bytes=64; addr=SF57_APP_BASE-1; check(SF57_QA_FONT,0,1);
    addr=SF57_APP_BASE+SF57_APP_LIMIT-bytes; check(SF57_QA_FONT,1,0);
    addr++;check(SF57_QA_FONT,0,1);
    addr=UINTPTR_MAX-1;check(SF57_QA_FONT,0,1);
    addr=0;check(SF57_QA_FONT,0,1);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "checkfont"
    subprocess.run(["cc", "-x", "c", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
                    "-I"+str(board/"include"), "-I"+str(root/"apps/external/freetype/freetype/include"),
                    "-", "-o", str(exe)], input=pre+body+post, text=True, check=True)
    subprocess.run([exe], check=True)
print('PASS XIP exact file match, fd 0, size and address bounds, stat/ioctl/FreeType fallback')
