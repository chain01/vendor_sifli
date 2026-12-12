"""Run tfctl's exclusive, temporary-file VFAT test in one NSH session."""

import argparse
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import re
import sys
import time
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sf57_test import command, identify, require_port


BOARDS = {
    "epd": ("sf32lb57-epd-gyd7n6", "J1", "SDMMC2: 4-bit"),
    "phase2": ("sf32lb57-lcd_n16r16_qspi", "J6", "SDMMC1: 1-bit"),
}
PROBE = r"^TF sector 0 read PASS bytes=512$"


class State(NamedTuple):
    generation: int
    sectors: int
    hz: int
    limit: int
    reads: int
    writes: int


def query(uart, line, *expected, timeout=15):
    # Suppress unrelated asynchronous console output. Only report validated
    # board names, numeric measurements and errors from our own commands.
    with redirect_stdout(StringIO()):
        reply = command(uart, line, timeout=timeout)
    error = re.search(r"^TF error=(-?\d+)$", reply, re.M)
    if error:
        raise SystemExit(f"FAIL  {line} 返回 {error[1]}，已停止，未重试写入")
    if "openvela SF57 stage2" in reply or "NuttShell (NSH)" in reply:
        raise SystemExit("FAIL  测速期间检测到板卡重启")
    for pattern in expected:
        one(reply, pattern, line)
    return reply


def one(reply, pattern, description):
    matches = list(re.finditer(pattern, reply, re.M))
    if len(matches) != 1:
        raise SystemExit(f"FAIL  {description} 缺失、重复或不符合预期")
    return matches[0]


def state(reply, profile, previous=None):
    _, socket, bus = BOARDS[profile]
    slot = one(reply, rf"^TF {socket}: ready=1 present=1 probing=0 "
               r"changes=(\d+) detect_errors=0$", f"{socket} 卡检测")
    card = one(reply, rf"^{bus} /dev/mmcsd0 sectors=([1-9]\d*) size=512 writable=1$",
               f"{bus} 可写 TF 卡")
    limit = "32|64" if profile == "epd" else "32"
    dma = one(reply, rf"^TF DMA clock=(24000000|48000000) max_blocks=({limit}) "
              r"reads=(\d+) writes=(\d+) errors=0$", "TF DMA 时钟、块数或错误计数")
    current = State(int(slot[1]), int(card[1]), *map(int, dma.groups()))
    if previous and current[:4] != previous[:4]:
        raise SystemExit("FAIL  卡插拔计数、容量、时钟或批量上限发生变化")
    return current


def check_idle(uart):
    mounts = query(uart, "mount", r"^[ \t]*/proc type procfs$")
    if re.search(r"(?:^|\s)/mnt/tf(?:/|\s|$)", mounts):
        raise SystemExit("FAIL  /mnt/tf 已挂载，请先关闭文件并正常卸载")


def timings(reply, size):
    elapsed = []
    for op in ("write", "read"):
        result = one(reply, rf"^TFBENCH {op} bytes=(\d+) us=([1-9]\d*) Bps=(\d+)$",
                     f"TFBENCH {op}")
        length, us, rate = map(int, result.groups())
        if length != size or rate != size * 1_000_000 // us:
            raise SystemExit(f"FAIL  {op} 字节数或速率不一致")
        elapsed.append(us)
    crc = one(reply, r"^TFBENCH crc32=([\da-fA-F]{8}) expected=([\da-fA-F]{8})$", "CRC32")
    if crc[1].lower() != crc[2].lower():
        raise SystemExit("FAIL  重挂后读回 CRC32 不一致")
    one(reply, r"^TFBENCH PASS fsync remount crc32 cleanup$", "同步、重挂、校验和清理")
    return elapsed


def benchmark(uart, image, profile, mib, rounds):
    board, socket, bus = BOARDS[profile]
    time.sleep(2)
    with redirect_stdout(StringIO()):
        identify(uart, image, board)
    check_idle(uart)
    initial = state(query(uart, "tfctl status"), profile)
    sizes = f"2/{initial.limit}/{initial.limit + 1}"
    query(uart, "tfctl compare", PROBE, rf"^TF compare PASS {sizes} sectors$")
    before = state(query(uart, "tfctl status"), profile, initial)
    if before.reads <= initial.reads or before.writes != initial.writes:
        raise SystemExit("FAIL  compare 未完成只读 DMA 对照")
    print(f"PASS  {board} {socket} {bus} {initial.hz // 1_000_000} MHz "
          f"sectors={initial.sectors} changes={initial.generation} compare={sizes}")

    size = mib * 1024 * 1024
    total_write = total_read = 0
    for index in range(1, rounds + 1):
        reply = query(uart, f"tfctl bench {mib}", PROBE, timeout=60)
        if state(reply, profile, before) != before:
            raise SystemExit("FAIL  本轮开始前 DMA 计数发生变化")
        write_us, read_us = timings(reply, size)
        check_idle(uart)
        after = state(query(uart, "tfctl status"), profile, before)
        if after.reads <= before.reads or after.writes <= before.writes:
            raise SystemExit("FAIL  DMA 读写计数未同时增加")
        total_write += write_us
        total_read += read_us
        print(f"TFBENCH {index}/{rounds} bytes={size} write_us={write_us} read_us={read_us} "
              f"reads={after.reads} writes={after.writes} errors=0 remount CRC32 cleanup PASS")
        before = after

    # One byte per microsecond is one decimal MB/s. Use the aggregate
    # duration in each direction, excluding UART and volume-switch overhead.
    total = size * rounds
    print(f"PASS  {profile} {rounds} × {mib} MiB  每向 {total} 字节  "
          f"写入 {total / total_write:.3f} MB/s  读取 {total / total_read:.3f} MB/s")


def main():
    parser = argparse.ArgumentParser(description="用未挂载的 TF 卡测速，独占新建测试文件并重挂校验。")
    parser.add_argument("binary", type=Path, help="匹配板端固件的 hcpu.bin")
    parser.add_argument("profile", choices=BOARDS)
    parser.add_argument("mib", type=int, choices=range(1, 5), metavar="MiB", help="每轮 1–4 MiB")
    parser.add_argument("rounds", type=int, choices=range(1, 21), metavar="rounds", help="运行 1–20 轮")
    args = parser.parse_args()
    port = require_port()
    import serial
    image = args.binary.read_bytes()
    uart = serial.Serial(None, 1_000_000, timeout=0.1, write_timeout=2, exclusive=True)
    uart.port = port
    uart.dtr = uart.rts = False
    try:
        with uart:
            benchmark(uart, image, args.profile, args.mib, args.rounds)
    except serial.SerialException:
        raise SystemExit("FAIL  串口通信失败，测速已停止，未重试写入") from None


if __name__ == "__main__":
    main()
