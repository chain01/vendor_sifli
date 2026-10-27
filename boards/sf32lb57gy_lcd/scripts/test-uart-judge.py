#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/test-uart-judge.py
#
# Offline negative tests for the host-side judgement of the UART harness
# (review B3/B4).  No board required: the review reproduced these by feeding
# synthetic reports and frame streams, so this file does the same, permanently.
#
# Each case states what the review expects: an incomplete report is an
# instrument failure, duplicate/lost frames are failures, and an empty or
# duplicated TX stream must not pass.
#
# Usage: test-uart-judge.py    (exit 0 = all cases behave as required)
# ##############################################################################

import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "ult", os.path.join(HERE, "uart-layered-test.py"))
ult = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ult)


def report(mode="raw", expected=1024, payload=1024, lost=0, dup=0, crc=0,
           resync=0, reason="complete", drop=()):
    """Build the field dict a complete UT report would produce."""
    fields = {
        "mode": mode, "expected": str(expected), "payload": str(payload),
        "frames": "4", "lost": str(lost), "dup": str(dup), "crc": str(crc),
        "resync": str(resync), "reason": reason,
        "rdr": str(payload + 20), "app": str(payload + 20), "swdrop": "0",
        "tx": "0", "txw": "0", "txlost": "0", "txfail": "0",
        "ore": "0", "fe": "0", "ne": "0", "pe": "0", "isr": "42",
        "freq": "144000000", "isr_max": "1000", "isr_sum": "42000",
        "recv_sum": "20000", "rxoff_max": "900", "isr_gap_max": "5000",
        "ms": "11",
    }
    for name in drop:
        fields.pop(name, None)
    return fields


CASES = []


def case(name, expect, vulnerabilities=None):
    def decorate(fn):
        CASES.append((name, expect, fn))
        return fn
    return decorate


@case("complete raw report", "PASS")
def _clean():
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": report()})


@case("missing UT DRV record (B3)", "INSTRUMENT-FAIL")
def _missing_record():
    return ult.judge({"mode": "raw", "sent_payload": 1024,
                      "missing": ["UT DRV "], "result": report()})


@case("UT DRV present but without ore/rdr (B3)", "INSTRUMENT-FAIL")
def _missing_fields():
    return ult.judge({"mode": "raw", "sent_payload": 1024,
                      "missing": ["UT DRVore", "UT DRVrdr"],
                      "result": report(drop=("ore", "rdr"))})


@case("duplicate frames counted (B3)", "FAIL")
def _dup():
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": report(dup=1)})


@case("run ended by deadline (B1)", "FAIL")
def _deadline():
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": report(payload=0, reason="deadline")})


@case("payload short of the request", "FAIL")
def _short():
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": report(payload=512)})


@case("target reports a different mode", "FAIL")
def _mode_mismatch():
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": report(mode="echo")})


@case("port refused to send bytes (B2)", "FAIL")
def _txlost():
    fields = report()
    fields["txlost"] = "17"
    return ult.judge({"mode": "raw", "sent_payload": 1024, "missing": [],
                      "result": fields})


def frame(seq, payload):
    head = bytes([ult.MAGIC0, ult.MAGIC1, ult.TYPE_DATA])
    import struct
    head += struct.pack("<IH", seq, len(payload))
    body = bytes([ult.TYPE_DATA]) + struct.pack("<IH", seq, len(payload)) + payload
    return head + payload + struct.pack("<I", ult.crc32(body))


def stream(seqs, length):
    return b"".join(
        frame(seq, bytes(((seq * 31 + i) & 0xFF) for i in range(length)))
        for seq in seqs)


@case("TX complete 0..3", "PASS")
def _tx_ok():
    r = ult.verify_tx_stream(stream([0, 1, 2, 3], 64), 4, 64)
    return ult.judge(r)


@case("TX empty frames (B4)", "FAIL")
def _tx_empty():
    r = ult.verify_tx_stream(stream([0, 1, 2, 3], 0), 4, 64)
    return ult.judge(r)


@case("TX sequence 0,1,2,2 (B4)", "FAIL")
def _tx_dup():
    r = ult.verify_tx_stream(stream([0, 1, 2, 2], 64), 4, 64)
    return ult.judge(r)


@case("TX missing final frame", "FAIL")
def _tx_gap():
    r = ult.verify_tx_stream(stream([0, 1, 2], 64), 4, 64)
    return ult.judge(r)


def main():
    failures = 0
    for name, expect, fn in CASES:
        try:
            verdict, reasons = fn()
        except Exception as exc:                      # noqa: BLE001
            print("FAIL  %-38s raised %r" % (name, exc))
            failures += 1
            continue

        ok = (verdict == expect)
        print("%s  %-38s verdict=%s%s"
              % ("PASS" if ok else "FAIL", name, verdict,
                 "" if ok else " (expected %s; %s)" % (expect, reasons)))
        if not ok:
            failures += 1

    print()
    print("RESULT: %s (%d cases)" % ("PASS" if failures == 0 else "FAIL",
                                     len(CASES)))
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
