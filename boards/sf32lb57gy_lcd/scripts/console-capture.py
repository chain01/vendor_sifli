#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/console-capture.py
#
# Capture the SF32LB57GY LCD debug console (USART1 on PA18/PA19, 1 Mbaud 8N1)
# and optionally perform the board reset that the COM33 harness provides.
#
# The reset sequence is the one already measured on this board:
#   RTS asserted (reset), DTR deasserted, 200 ms, RTS released.
# DTR must be driven True to request the ROM boot/download mode, and it is
# only used by sftool; this tool keeps it low so the normal boot path runs.
#
# Usage:
#   console-capture.py --port COM33 --seconds 10 --out capture.log
#   console-capture.py --port COM33 --seconds 10 --reset
#
# Runs on the Windows host (the COM port is not visible inside WSL).
# ##############################################################################

import argparse
import time
from pathlib import Path

try:
    import serial
except ImportError:
    raise SystemExit("FAIL: pyserial is required (pip install pyserial)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM33")
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--out", default="console.log")
    ap.add_argument("--reset", action="store_true",
                    help="perform the RTS reset before capturing")
    ap.add_argument("--reset-delay", type=float, default=0.2)
    ap.add_argument("--settle", type=float, default=2.0,
                    help="seconds to capture before the first command")
    ap.add_argument("--cmd", action="append", default=[],
                    help="command to send (repeatable); '\\r' is appended")
    ap.add_argument("--cmd-gap", type=float, default=1.0,
                    help="seconds to wait after each command")
    ap.add_argument("--char-delay", type=float, default=0.0,
                    help="seconds between characters of a command (0 = send "
                         "the whole line at once).  The SF32LB57 USART has a "
                         "single-byte receive register and no FIFO, so "
                         "back-to-back input at 1 Mbaud can overrun; a small "
                         "delay makes automated typing reliable.")
    args = ap.parse_args()

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)

    dev = serial.Serial(port=None, baudrate=args.baud, timeout=0.1,
                        write_timeout=3)
    dev.rts = False
    dev.dtr = False
    dev.port = args.port
    dev.open()

    try:
        if args.reset:
            dev.rts = True
            dev.dtr = False
            time.sleep(args.reset_delay)
            dev.reset_input_buffer()
            dev.rts = False
            time.sleep(0.05)

        raw = bytearray()

        def drain(seconds):
            deadline = time.time() + seconds
            while time.time() < deadline:
                chunk = dev.read(4096)
                if chunk:
                    raw.extend(chunk)

        # Let the board boot (and show its prompt) before typing at it.

        drain(max(args.settle, 0.0))

        for command in args.cmd:
            line = (command + "\r").encode("ascii")
            if args.char_delay > 0:
                for byte in line:
                    dev.write(bytes([byte]))
                    dev.flush()
                    time.sleep(args.char_delay)
            else:
                dev.write(line)
                dev.flush()
            drain(max(args.cmd_gap, 0.1))

        # Trailing capture window.

        remaining = args.seconds - (args.settle + args.cmd_gap * len(args.cmd))
        drain(max(remaining, 0.5))

        out.write_bytes(bytes(raw))
    finally:
        dev.close()

    print("port      : %s @ %d 8N1" % (args.port, args.baud))
    print("reset     : %s" % ("RTS pulse" if args.reset else "none"))
    print("commands  : %s" % (", ".join(args.cmd) if args.cmd else "none"))
    print("bytes     : %d" % len(raw))
    print("log       : %s" % out)
    if raw:
        text = bytes(raw).decode("ascii", "replace")
        print("--- first 800 characters ---")
        print(text[:800].replace("\r", "\\r"))
    else:
        print("--- no bytes received ---")


if __name__ == "__main__":
    main()
