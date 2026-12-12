"""Reopen the SF57 debug console and check an already lit panel, without reboot."""
import argparse
import re
import sys
import time
from pathlib import Path

root = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sf57_test import identify, command, require_port


def check(port, profile, rounds):
    import serial
    image = (root / f"cmake_out/sf57-{profile}/images/hcpu.bin").read_bytes()
    errors = 0
    for n in range(rounds):
        print(f"\n--- {profile} console open {n+1}/{rounds} ---")
        uart = serial.Serial(None, 1000000, timeout=.1, write_timeout=2, exclusive=True)
        uart.port = port
        uart.dtr = uart.rts = False
        with uart:
            identify(uart, image)
            command(uart, "uptime")
            status = command(uart, "lcdtest status")
            rc = command(uart, "echo $?")
            lit = all(re.search(s, status) for s in [
                r"power=1 brightness=[1-9]\d*", "RDDID=331100",
                "lcdtest status PASS", r"recoveries=\d+ failed=0",
                r"nonzero=[1-9]\d*/90"
            ])
            if not (lit and re.search(r"^0$", rc, re.M)):
                errors += 1
                print("FAIL panel after open", n + 1)
            if profile == "epic":
                command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
            command(uart, "ps", "lvgldemo (widgets|benchmark)")
        time.sleep(.5)
    print(f"\n{rounds-errors}/{rounds} panel checks passed")
    if errors:
        raise SystemExit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("profile", choices=["epic", "display"])
    parser.add_argument("--rounds", type=int, default=5)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    check(require_port(), args.profile, args.rounds)
