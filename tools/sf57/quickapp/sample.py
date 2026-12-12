#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Collect display/JS timings from the diagnostic gallery build only."""
import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import re
import struct
import sys
import time

import serial

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sf57_test import command, identify, redact

out = Path(__file__).resolve().parents[5] / "cmake_out/sf57-quickapp"
tests = {
    "math": [(195,300,0.72,"9a2b05f0"),(132,121,0.70,"413a81fa"),(72,56,0.22,"9a2b05f0"),(138,255,0.95,"1005983d")],
    "todo": [(195,230,0.65,"59d76f79"),(176,126,0.50,"789c6350"),(190,410,0.27,"59d76f79")],
    "dice": [(195,162,0.65,"ca5e0fad"),(180,395,0.43,None)],
}


def sample(uart, name, test, diagnostic):
    time.sleep(1.3)
    identify(uart, (out/"images/hcpu.bin").read_bytes())
    for i,(x,y,pause,signature) in enumerate(tests[test]):
        command(uart, f"inputtest tap {x} {y}", "SF57PICK launch" if i==0 else "PASS tap")
        deadline = time.monotonic()+pause
        while time.monotonic()<deadline:
            block = uart.read(4096)
            if block:
                print(redact(block.decode(errors="replace").replace("\r","")),end="")
        # Dice history depends on the device's saved rolls. Check that
        # navigation changed the panel here and compare builds in analyze.py.
        response = command(uart, "lcdtest status", "recoveries=0 failed=0", "lcdtest status PASS")
        actual = re.search(r"signature=([0-9a-f]{8})", response)[1]
        if signature and actual != signature:
            raise ValueError(f"{test} step {i}: {actual}, expected {signature}")
        if not signature and actual in ("00000000", tests[test][0][3]):
            raise ValueError(f"{test} step {i}: empty or unchanged panel")
    if diagnostic:
        symbols = (out/"System.map").read_text()
        base = re.search(r"^(\w+) B qa_perf$", symbols, re.M)[1]
        with contextlib.redirect_stdout(io.StringIO()):
            dump = command(uart, f"xd {base} 2304")
        data = bytearray()
        for ofs,raw in re.findall(r"^([0-9a-f]+): ((?:[0-9a-f]{2} ){1,16})",dump,re.M):
            assert int(ofs,16)==len(data)
            data.extend(bytes.fromhex(raw))
        assert len(data)==2304
        rows = sorted(r for r in struct.iter_unpack("<3I",data) if r[0])
        assert len(rows)<192 and rows[0][1]==1
        name.with_suffix(".json").write_text(json.dumps(rows)+"\n")
        print("PASS", len(rows), "events")
    print("PASS", name)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("label")
    p.add_argument("tests",nargs="+",choices=tests)
    p.add_argument("--port",default=os.getenv("PORT"))
    p.add_argument("--out",type=Path,default=Path("logs/sf57/pageperf"))
    p.add_argument("--repeat",type=int,default=1)
    p.add_argument("--start",type=int,default=1)
    p.add_argument("--release",action="store_true")
    a=p.parse_args()
    if not a.port: p.error("set PORT to the LCD board")
    assert (" B qa_perf\n" in (out/"System.map").read_text()) != a.release
    a.out.mkdir(parents=True,exist_ok=True)
    for i in range(a.start,a.start+a.repeat):
        for test in a.tests:
            name=a.out/f"{a.label}-{test}-{i}"
            print(time.strftime("%T"),name,flush=True)
            uart=serial.Serial(None,1000000,timeout=0.1,write_timeout=2,exclusive=True)
            uart.port=a.port
            uart.rts=uart.dtr=False
            with name.with_suffix(".log").open("x") as log, uart, contextlib.redirect_stdout(log):
                sample(uart,name,test,not a.release)
