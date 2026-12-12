"""Verify bounded DMA on the existing 1 Mbaud NSH port without rewiring."""
import argparse
from contextlib import redirect_stdout
import io
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

FRAME = b"SF57DMA:" + bytes(65 + ((17 * i + i // 11) % 26) for i in range(8, 256))


def exchange(uart, echo):
    # Pace the command while the TTY still uses RX interrupts. Only send
    # the binary block in response to the exact challenge, once per ioctl.
    for byte in b"busctl uart\r":
        uart.write(bytes([byte]))
        time.sleep(0.02)
    data = bytearray()
    sent = False
    start = time.monotonic()
    while time.monotonic() - start < 4:
        data.extend(uart.read(512))
        if b"nsh> " in data:
            break
        if echo and not sent and FRAME in data and time.monotonic() - start < 0.9:
            if uart.write(FRAME) != len(FRAME):
                raise SystemExit("FAIL UART short echo write")
            sent = True
    if b"nsh> " not in data:
        raise SystemExit("FAIL NSH did not recover after UART DMA")
    # Print only the diagnostic counters. Avoid logging unsolicited data.
    info = re.search(rb"UART DMA /dev/ttyS0 tx=\d+ rx=\d+ isr=[0-9a-f]+ compare=[01]", data)
    if info:
        print(info[0].decode())
    expected = b"busctl uart PASS ret=0" if echo else b"busctl uart FAIL ret=-110"
    counts = b"tx=256 rx=256 " if echo else b"tx=256 rx=0 "
    if (data.count(FRAME) != 1 or sent != echo or expected not in data
            or not info or counts not in info[0] or info[0][-1:] != (b"1" if echo else b"0")):
        raise SystemExit("FAIL UART DMA frame, result or byte counts")


def main():
    from sf57_test import identify, command, require_port

    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("binary", type=Path)
    args.add_argument("--rounds", type=int, default=3, choices=range(1, 21))
    opts = args.parse_args()
    port = require_port()
    import serial
    image = opts.binary.read_bytes()
    epd = "sf32lb57-epd-gyd7n6"
    board = epd if epd.encode() in image else "sf32lb57-lcd_n16r16_qspi"
    uart = serial.Serial(None, 1000000, timeout=0.05, write_timeout=0.5, exclusive=True)
    uart.port = port
    uart.dtr = uart.rts = False
    with uart:
        with redirect_stdout(io.StringIO()):
            identify(uart, image, board)
            command(uart, "help", r"\bbusctl\b")
        exchange(uart, False)
        for _ in range(opts.rounds):
            exchange(uart, True)
        with redirect_stdout(io.StringIO()):
            command(uart, "echo SF57_TTY_OK", r"^SF57_TTY_OK$")
    print(f"PASS {board} UART DMA timeout, {opts.rounds} echoes, NSH recovery")


if __name__ == "__main__":
    main()
