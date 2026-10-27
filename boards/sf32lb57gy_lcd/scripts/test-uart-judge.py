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


def _frame(seq, payload):
    head = bytes([ult.MAGIC0, ult.MAGIC1, ult.TYPE_DATA])
    import struct
    head += struct.pack("<IH", seq, len(payload))
    body = bytes([ult.TYPE_DATA]) + struct.pack("<IH", seq, len(payload)) + payload
    return head + payload + struct.pack("<I", ult.crc32(body))


def stream_frames(seqs, length):
    return b"".join(
        _frame(seq, bytes(((seq * 31 + i) & 0xFF) for i in range(length)))
        for seq in seqs)


@case("TX verifier accepts a clean 0..3 stream", "PASS")
def _tx_ok():
    # Pure stream verification: judgement of a full TX run (report included)
    # is covered by the "TX with closing report" case below.
    r = ult.verify_tx_stream(stream_frames([0, 1, 2, 3], 64), 4, 64)
    ok = (r["verified_frames"] == 4 and r["bytes_received"] == 256 and
          r["sequence_gaps"] == 0 and r["trailing_bytes"] == 0 and
          r["crc_errors"] == 0)
    return ("PASS" if ok else "FAIL"), [r] if not ok else []


@case("TX empty frames (B4)", "FAIL")
def _tx_empty():
    r = ult.verify_tx_stream(stream_frames([0, 1, 2, 3], 0), 4, 64)
    return ult.judge(r)


@case("TX sequence 0,1,2,2 (B4)", "FAIL")
def _tx_dup():
    r = ult.verify_tx_stream(stream_frames([0, 1, 2, 2], 64), 4, 64)
    return ult.judge(r)


@case("TX missing final frame", "FAIL")
def _tx_gap():
    r = ult.verify_tx_stream(stream_frames([0, 1, 2], 64), 4, 64)
    return ult.judge(r)


# ---------------------------------------------------------------------------
# Review C1-C3: TX protocol, closing report and stream strictness
# ---------------------------------------------------------------------------

def tx_report(frames, frame_len, reason="complete", txlost=0):
    return (b"UT RESULT TX mode=tx expected=%d payload=%d frames=%d lost=0 "
            b"dup=0 crc=0 resync=0 reason=" + reason.encode() + b"\r\n" +
            b"UT DRV rdr=0 app=0 swdrop=0 tx=%d txw=%d txlost=%d txfail=0 "
            b"ore=0 fe=0 ne=0 pe=0 firsterr=0x00000000 rxoff=1 rxon=1 isr=0\r\n"
            b"UT TIM freq=144000000 isr_max=0 isr_sum=0 recv_sum=0 "
            b"rxoff_max=0 isr_gap_max=0\r\n"
            b"UT APP ms=1 kbps_x10=0\r\nUT END\r\n"
            ) % (frames * frame_len, frames * frame_len, frames,
                 frames * frame_len, frames * frame_len, txlost)


class FakeSerial:
    """Minimal stand-in: write() records, read() drains a preloaded stream."""

    def __init__(self, preloaded):
        self.rx = bytearray(preloaded)
        self.written = bytearray()

    def write(self, data):
        self.written.extend(data)
        return len(data)

    def read(self, n):
        if not self.rx:
            return b""
        out = bytes(self.rx[:n])
        del self.rx[:n]
        return out

    def reset_input_buffer(self):
        pass

    def close(self):
        pass


def fake_harness(preloaded):
    h = object.__new__(ult.Harness)
    h.ctrl_gap = 0
    h.ser = FakeSerial(preloaded)
    return h


@case("TX with closing report (C1/C2)", "PASS")
def _tx_with_report():
    stream = (stream_frames([0, 1, 2, 3], 64) +
              tx_report(4, 64))
    h = fake_harness(stream)
    record = ult.run_tx(h, 4, 64, 1.0)
    record["verdict"], record["reasons"] = ult.judge(record)
    return record["verdict"], record["reasons"]


@case("TX handshake must not eat the stream (C1)", "PASS")
def _tx_no_handshake():
    # The regression: run_tx used to wait for "UT OK" before reading, which
    # consumed the binary stream.  If the control frame is still sent through
    # the text helper, the harness below would return no frames at all.
    stream = (stream_frames([0, 1, 2, 3], 64) + tx_report(4, 64))
    h = fake_harness(stream)
    record = ult.run_tx(h, 4, 64, 1.0)
    ok = record["verified_frames"] == 4 and record["bytes_received"] == 256
    return ("PASS" if ok else "FAIL",
            [] if ok else ["handshake consumed the stream"])


@case("TX without closing report (C2)", "INSTRUMENT-FAIL")
def _tx_no_report():
    h = fake_harness(stream_frames([0, 1, 2, 3], 64))
    record = ult.run_tx(h, 4, 64, 0.3)
    record["verdict"], record["reasons"] = ult.judge(record)
    return record["verdict"], record["reasons"]


@case("TX out of order (C3)", "FAIL")
def _tx_order():
    h = fake_harness(stream_frames([0, 2, 1, 3], 64) + tx_report(4, 64))
    record = ult.run_tx(h, 4, 64, 1.0)
    record["verdict"], record["reasons"] = ult.judge(record)
    return record["verdict"], record["reasons"]


@case("TX trailing byte (C3)", "FAIL")
def _tx_trailing():
    h = fake_harness(stream_frames([0, 1, 2, 3], 64) + b"\x53" +
                     tx_report(4, 64))
    record = ult.run_tx(h, 4, 64, 1.0)
    record["verdict"], record["reasons"] = ult.judge(record)
    return record["verdict"], record["reasons"]


@case("TX trailing frame header (C3)", "FAIL")
def _tx_partial_header():
    h = fake_harness(stream_frames([0, 1, 2, 3], 64) +
                     ult.build_frame(ult.TYPE_DATA, 4, b"")[:9] +
                     tx_report(4, 64))
    record = ult.run_tx(h, 4, 64, 1.0)
    record["verdict"], record["reasons"] = ult.judge(record)
    return record["verdict"], record["reasons"]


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
