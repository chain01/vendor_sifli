"""Check the real SF57 worker vectors and exercise its mailbox dispatch on a host."""

import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

root = Path(__file__).resolve().parents[5]
acpu = root / "vendor/sifli/chips/sf32lb57x/acpu"


def check_image(directory):
    gcc = os.getenv("ARM_CC") or shutil.which("arm-none-eabi-gcc")
    if not gcc:
        candidates = (root / "prebuilts/gcc").glob(
            "*/arm-none-eabi/bin/arm-none-eabi-gcc")
        gcc = str(next(candidates))
    objcopy = os.getenv("ARM_OBJCOPY", gcc.removesuffix("gcc") + "objcopy")
    elf = directory / "worker.elf"
    image = directory / "worker.bin"
    subprocess.run([gcc, "-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft",
                    "-ffreestanding", "-fno-builtin", "-nostdlib", "-Os",
                    "-Wall", "-Wextra", "-Werror", "-Wl,--build-id=none",
                    "-T", acpu / "worker.ld", acpu / "vectors.S",
                    acpu / "worker.c", "-o", elf], check=True)
    subprocess.run([objcopy, "-O", "binary", elf, image], check=True)
    payload = image.read_bytes()
    assert 122 * 4 < len(payload) <= 0xfc00 - 4096
    vectors = struct.unpack_from("<122I", payload)
    assert vectors[0] == 0x2007f800
    assert all(v & 1 and 0x2006fc00 + 122 * 4 <= v < 0x2006fc00 + len(payload)
               for v in vectors[1:])
    assert len({vectors[1], vectors[2], vectors[16 + 80]}) == 3
    assert all(v == vectors[2] for i, v in enumerate(vectors) if i not in (0, 1, 96))
    print(f"ACPU vectors, stack and bounds passed ({len(payload)} bytes)")


# Keep the IRQ handler and dispatch from the target source. Substitute only
# the SRAM slots, MMIO and instructions unavailable to the host compiler.
model = r"""
#include <assert.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "wire.h"

static jmp_buf stopped;
static volatile struct ac_frame tx;
static volatile struct ac_reply rx;
static uint32_t c3[6], c4[6], cfsr, cycles;
static uint32_t *reg(uintptr_t a)
{
  if (a >= AC_C3 && a < AC_C4) return &c3[(a - AC_C3) / 4];
  if (a >= AC_C4 && a < AC_C4 + 24) return &c4[(a - AC_C4) / 4];
  if (a == 0xe0001004u) { cycles += 75; return &cycles; }
  assert(a == 0xe000ed28u);
  return &cfsr;
}
#undef AC_REQUEST
#undef AC_REPLY
#undef AC_MMIO
#define AC_REQUEST (&tx)
#define AC_REPLY (&rx)
#define AC_MMIO(a) (*reg(a))
#define ac_barrier() ((void)0)
"""

checks = r"""
static void invoke(uint32_t service, unsigned int n, int stall)
{
  tx.src = AC_CONTROL;
  tx.dst = service;
  tx.len = n;
  tx.sequence++;
  AC_PENDING(AC_C3) = 3;
  AC_CLEAR(AC_C3) = 0;
  AC_TRIGGER(AC_C4) = 0;
  acpu_mailbox();
  assert(AC_CLEAR(AC_C3) == 1 && g_pending);
  g_pending = 0;
  if (setjmp(stopped) == 0)
    {
      dispatch();
      assert(!stall);
    }
  else
    {
      assert(stall);
      return;
    }
  assert(AC_TRIGGER(AC_C4) == 1);
  assert(rx.accepted == tx.sequence && rx.frame.sequence == tx.sequence);
  assert(rx.frame.dst == tx.src && rx.frame.src == service);
  assert(rx.frame.reserved == 0 && rx.frame.flags == 0);
}

int main(void)
{
  assert(AC_C3 == 0x50082030u && AC_C4 == 0x50082048u && AC_IRQ == 80);
  assert(offsetof(struct ac_frame, data) == 20);
  AC_PENDING(AC_C3) = 2;
  acpu_mailbox();
  assert(!g_pending && !rx.irqs && !AC_CLEAR(AC_C3));

  for (unsigned i = 0; i < AC_MAX_DATA; i++) tx.data[i] = i ^ 0x57;
  invoke(AC_ECHO, AC_MAX_DATA, 0);
  assert(rx.frame.len == AC_MAX_DATA);
  for (unsigned i = 0; i < AC_MAX_DATA; i++) assert(rx.frame.data[i] == tx.data[i]);
  memcpy((void *)tx.data, "123456789", 9);
  invoke(AC_CRC32, 9, 0);
  assert(rx.frame.len == 4 && rx.irqs == 2);
  const uint8_t crc[] = {0x26, 0x39, 0xf4, 0xcb};
  assert(!memcmp((void *)rx.frame.data, crc, 4));
  invoke(AC_LOAD, 9, 0);
  const uint8_t load[] = {0x3d, 0x9c, 0xae, 0x06, 75, 0, 0, 0};
  assert(rx.frame.len == 8 && !memcmp((void *)rx.frame.data, load, 8));

  invoke(123, 2, 0);
  assert(rx.frame.len == 0);
  invoke(AC_STALL, 4, 1);
  assert(!AC_TRIGGER(AC_C4) && rx.accepted == tx.sequence);
  assert(rx.frame.sequence != tx.sequence && rx.irqs == 5);

  cfsr = 0x5500u;
  tx.sequence--;
  invoke(AC_ECHO, 4, 1);
  assert(rx.state == AC_FAULT && rx.cfsr == cfsr && AC_TRIGGER(AC_C4));
  rx.state = AC_READY;
  invoke(AC_ECHO, AC_MAX_DATA + 1, 1);
  assert(rx.state == AC_FAULT && AC_TRIGGER(AC_C4));
  puts("ACPU dispatch: IRQ, echo, CRC, credits, stall and faults passed");
  return 0;
}
"""


def check_dispatch(directory):
    code = (acpu / "worker.c").read_text().split("void acpu_reset(void)")[0]
    code = code.replace('__asm__ volatile ("wfi")', 'longjmp(stopped, 1)')
    source = directory / "model.c"
    source.write_text(model + code + checks)
    exe = directory / "model"
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", "-O2", "-I", acpu, source, "-o", exe], check=True)
    subprocess.run([exe], check=True, timeout=5)


def check_probe(path):
    """Optionally validate saved acpuctl bench output without opening a port."""
    text = path.read_text(errors="replace")
    blocks = text.split("ACPU RPMsg app local=")[1:]
    assert blocks, f"{path}: missing benchmark"
    for block in blocks:
        local, remote = map(int, re.match(r"(\d+) remote=(\d+)", block).groups())
        assert local >= 1024 and remote == 61
        assert "ACPU RPMsg bench PASS" in block
        stats = re.findall(r"ACPU RPMsg bytes=(\d+) frames=(\d+) elapsed_us=(\d+) "
                           r"mean_rtt_ns=(\d+) duplex_Bps=(\d+)", block)
        assert len(stats) == 2
        n = int(stats[0][1])
        assert 1 <= n <= 10000
        for size, stat in zip((4, 320), stats):
            frame, count, us, ns, bps = map(int, stat)
            assert frame == size and count == n and us > 0
            assert ns == us * 1000 // n and bps == 2_000_000 * size * n // us
        msg = re.search(r"ACPU load bytes=81920 crc=(\w+) hcpu_crc=(\w+) "
                        r"acpu_cycles=(\d+)", block)
        payload = bytearray((i ^ 0x57) & 255 for i in range(320))
        payload[:4] = struct.pack("<I", n - 1)
        expected = zlib.crc32(payload * 256)
        assert int(msg[1], 16) == int(msg[2], 16) == expected and int(msg[3]) > 0
        info = re.search(r"tx=(\d+) accepted=(\d+) irq_a=(\d+) irq_h=(\d+)", block)
        tx, ack, ia, ih = map(int, info.groups())
        assert tx == ack == ia == ih - 1 and tx >= n * 2 + 1
        print(f"{path.name}: {n} rounds, 4B RTT {int(stats[0][3])/1000:.2f} us, "
              f"320B duplex {int(stats[1][4])/1e6:.3f} MB/s, CRC {expected:08x}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temporary:
        check_image(Path(temporary))
        check_dispatch(Path(temporary))
    for arg in sys.argv[1:]:
        check_probe(Path(arg))
