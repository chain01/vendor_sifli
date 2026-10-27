#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/uart-layered-test.py
#
# Host half of the batch-B UART measurement (H-06).  It talks to the uarttest
# image (configs/uarttest at 1 Mbaud, configs/uarttest115 at 115200), which is a
# single-consumer framed harness with no shell; see chips/sf32/sf32_uarttest.c.
#
# Loss is attributed to a layer instead of being called "UART drops chars":
#
#   hardware   ore > 0                        receiver not serviced in time
#              fe/ne/pe > 0                   line/signal problem
#   software   swdrop > 0                     driver drained RDR, the ring or
#                                             the consumer lost the bytes
#   framing    lost/crc > 0, swdrop == 0      never reached the driver
#   transmit   txlost > 0                     the port refused to take bytes
#
# Modes: raw (fast read), echo (one write per byte, NSH-readline pace),
# stall (deliberate overflow), tx (target generates, host verifies).
#
# Judgement policy (review B1-B4):
#   - a report with missing records or fields is INSTRUMENT-FAIL, never PASS
#   - duplicate/out-of-order frames count
#   - a run that ended early (deadline, noisy line) is not a pass
#   - TX verification requires exact length, complete unique sequence and the
#     requested total payload
#
# Usage:
#   uart-layered-test.py --port COM33 --mode raw --bytes 1048576
#   uart-layered-test.py --port COM33 --baud 115200 --all
#
# Exit status: 0 only when every requested mode met its criterion.
# ##############################################################################

import argparse
import struct
import sys
import time

MAGIC0 = 0x53
MAGIC1 = 0x46
TYPE_DATA = 0x01
TYPE_CTRL = 0x02

REPORT_MARK = b"UT RESULT "

REQUIRED_RECORDS = ("UT RESULT ", "UT DRV ", "UT TIM ", "UT APP ", "UT END")
REQUIRED_FIELDS = {
    "UT RESULT ": ("mode", "expected", "payload", "frames", "lost", "dup",
                   "crc", "resync", "reason"),
    "UT DRV ": ("rdr", "app", "swdrop", "tx", "txw", "txlost", "txfail",
                "ore", "fe", "ne", "pe", "isr"),
    "UT TIM ": ("freq", "isr_max", "isr_sum", "recv_sum", "rxoff_max",
                "isr_gap_max"),
    "UT APP ": ("ms",),
}


# ---------------------------------------------------------------------------
# Framing
# ---------------------------------------------------------------------------

def crc32(data, crc=0xffffffff):
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1))
    return crc ^ 0xffffffff


def build_frame(ftype, seq, payload=b""):
    head = bytes([MAGIC0, MAGIC1, ftype]) + struct.pack("<IH", seq, len(payload))
    return head + payload + struct.pack("<I", crc32(head[2:] + payload))


def parse_frame(buf, offset):
    """Return (ftype, seq, payload, next_offset) or None if incomplete."""
    if len(buf) - offset < 9:
        return None
    if buf[offset] != MAGIC0 or buf[offset + 1] != MAGIC1:
        raise ValueError("bad magic at %d" % offset)
    ftype = buf[offset + 2]
    seq, length = struct.unpack_from("<IH", buf, offset + 3)
    end = offset + 9 + length + 4
    if len(buf) < end:
        return None
    payload = buf[offset + 9:offset + 9 + length]
    got_crc = struct.unpack_from("<I", buf, offset + 9 + length)[0]
    want_crc = crc32(bytes([ftype]) + struct.pack("<IH", seq, length) + payload)
    if got_crc != want_crc:
        raise ValueError("crc mismatch at %d" % offset)
    return ftype, seq, payload, end


def kv(line):
    """'UT DRV a=1 b=2' -> {'a': '1', 'b': '2'}"""
    out = {}
    for token in line.split()[2:]:
        if "=" in token:
            key, value = token.split("=", 1)
            out[key] = value
    return out


# ---------------------------------------------------------------------------
# Serial harness
# ---------------------------------------------------------------------------

class Harness:
    # Control frames are paced byte by byte.  The measurement is the data
    # burst, always sent at full speed; the control channel must not be the
    # thing that fails, or a lost control frame would look like data loss.
    ctrl_gap = 0.002

    def __init__(self, port, baud, reset):
        import serial
        self.ser = serial.Serial(port, baud, timeout=0.2, write_timeout=10)
        self.ser.reset_input_buffer()
        if reset:
            # COM33 RTS drives the LDO enable: high = power off.
            #
            # Purge while the board is off only: calling reset_input_buffer()
            # shortly after power-on leaves this Windows driver returning
            # nothing at all, which looks exactly like a dead board.
            self.ser.rts = True
            time.sleep(1.5)
            self.ser.reset_input_buffer()
            self.ser.rts = False
            time.sleep(0.2)

    def close(self):
        self.ser.close()

    def wait_ready(self, timeout=10.0):
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            chunk = self.ser.read(256)
            if chunk:
                buf.extend(chunk)
                if b"UT READY" in buf:
                    return bytes(buf)
        raise SystemExit("INSTRUMENT-FAIL: no UT READY within %.1fs (got %r)"
                         % (timeout, bytes(buf)[-120:]))

    def read_until(self, needle, timeout):
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf.extend(chunk)
                if needle in buf:
                    return bytes(buf)
        return bytes(buf)

    def send_ctrl(self, text):
        frame = build_frame(TYPE_CTRL, 0, text.encode())
        for byte in frame:
            self.ser.write(bytes([byte]))
            time.sleep(self.ctrl_gap)

    def send_ctrl_ok(self, text, timeout=4.0):
        self.send_ctrl(text)
        buf = self.read_until(b"UT OK ", timeout)
        if b"UT OK " not in buf:
            buf += self.read_until(b"UT FAIL ", 0.5)
        return [line for line in buf.decode("latin-1").replace("\r", "").split("\n")
                if line.startswith("UT ")]

    def send_data(self, payload_bytes, frame_len):
        sent = 0
        seq = 0
        while sent < payload_bytes:
            n = min(frame_len, payload_bytes - sent)
            payload = bytes(((seq * 31 + i) & 0xFF) for i in range(n))
            self.ser.write(build_frame(TYPE_DATA, seq, payload))
            sent += n
            seq += 1
        return seq

    def read_replies(self, timeout):
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf.extend(chunk)
                if b"UT END" in buf:
                    return [line for line in
                            bytes(buf).decode("latin-1").replace("\r", "").split("\n")
                            if line.startswith("UT ")], bytes(buf)
        return [line for line in
                bytes(buf).decode("latin-1").replace("\r", "").split("\n")
                if line.startswith("UT ")], bytes(buf)


# ---------------------------------------------------------------------------
# Report parsing (strict)
# ---------------------------------------------------------------------------

def parse_report(lines):
    """Return (fields, missing): missing records/fields mean instrument failure."""

    fields = {}
    seen = set()

    for line in lines:
        for prefix in REQUIRED_RECORDS:
            if prefix == "UT END":
                continue
            if line.startswith(prefix):
                seen.add(prefix)
                fields.update(kv(line))

    if any(line.startswith("UT END") for line in lines):
        seen.add("UT END")

    missing = [record.strip() for record in REQUIRED_RECORDS if record not in seen]
    for prefix, names in REQUIRED_FIELDS.items():
        if prefix not in seen:
            continue
        for name in names:
            if name not in fields:
                missing.append(name)

    return fields, missing


# ---------------------------------------------------------------------------
# Modes
# ---------------------------------------------------------------------------

def run_mode(h, mode, nbytes, frame_len, stall_ms, timeout):
    h.send_ctrl_ok("reset")

    start = time.time()
    lines = h.send_ctrl_ok("run %s %d %d" % (mode, nbytes, stall_ms))
    if not [line for line in lines if line.startswith("UT OK run")]:
        raise SystemExit("INSTRUMENT-FAIL: target refused run: %r" % lines)

    frames = h.send_data(nbytes, frame_len)
    lines, raw = h.read_replies(timeout)
    elapsed = time.time() - start

    fields, missing = parse_report(lines)
    mark = raw.rfind(REPORT_MARK)
    echo_bytes = len(raw[:mark]) if mark > 0 else 0

    return {
        "mode": mode,
        "sent_payload": nbytes,
        "sent_frames": frames,
        "echo_rx": echo_bytes,
        "host_elapsed_s": round(elapsed, 3),
        "result": fields,
        "missing": missing,
    }


def verify_tx_stream(body, frames, frame_len):
    """Strict verification of a target-generated stream (pure function).

    Review C3: the sequence must arrive *in order*, the binary part must be
    consumed exactly (no trailing bytes, no half frame) and only DATA frames
    are accepted.  Length, duplicate, CRC and total payload checks are kept.
    """

    seqs = []
    payload_bytes = 0
    crc_bad = 0
    bad_payload = 0
    bad_len = 0
    bad_type = 0
    off = 0

    while off + 9 <= len(body):
        try:
            parsed = parse_frame(body, off)
        except ValueError:
            crc_bad += 1
            break
        if parsed is None:
            break
        ftype, seq, payload, off = parsed
        if ftype != TYPE_DATA:
            bad_type += 1
            continue
        if len(payload) != frame_len:
            bad_len += 1
        want = bytes(((seq * 31 + i) & 0xFF) for i in range(len(payload)))
        if payload != want:
            bad_payload += 1
        payload_bytes += len(payload)
        seqs.append(seq)

    # Anything left over is a truncated frame or noise (C3).
    trailing = len(body) - off

    in_order = seqs == list(range(frames))
    duplicate = len(seqs) != len(set(seqs))

    return {
        "mode": "tx",
        "sent_frames": frames,
        "frame_len": frame_len,
        "verified_frames": len(seqs),
        "sequence_gaps": 0 if in_order else 1,
        "duplicate_frames": duplicate,
        "short_frames": bad_len,
        "bad_payload": bad_payload,
        "bad_type": bad_type,
        "trailing_bytes": trailing,
        "crc_errors": crc_bad,
        "bytes_received": payload_bytes,
    }


def run_tx(h, frames, frame_len, timeout):
    """Request a TX run and capture the stream *and* its closing report.

    Review C1: the old code sent the control frame through the text-handshake
    helper, which waited for "UT OK"/"UT FAIL" and read for up to 4.5 s.  The
    target emits frames immediately and has no ACK, so that helper ate the
    whole stream.  Here the control frame is written and nothing is read until
    the stream arrives; the trailing report is parsed out of the same buffer.

    Review C2: a TX run without its complete report is an instrument failure,
    not a pass.
    """

    h.send_ctrl("tx %d %d" % (frames, frame_len))

    buf = bytearray()
    deadline = time.time() + timeout
    while time.time() < deadline:
        chunk = h.ser.read(4096)
        if chunk:
            buf.extend(chunk)
            if b"UT END" in buf:
                break

    # The report starts at the first "UT RESULT " that follows the binary
    # stream; everything before it must be frames (verified strictly).
    mark = buf.rfind(b"UT RESULT ")
    body = bytes(buf[:mark]) if mark > 0 else bytes(buf)
    tail = bytes(buf[mark:]) if mark > 0 else b""

    lines = [line for line in tail.decode("latin-1").replace("\r", "").split("\n")
             if line.startswith("UT ")]
    fields, missing = parse_report(lines)

    result = verify_tx_stream(body, frames, frame_len)
    result["report"] = fields
    result["missing"] = missing
    return result


# ---------------------------------------------------------------------------
# Criteria
# ---------------------------------------------------------------------------

def judge(record):
    """Return (verdict, reasons) for one run record."""

    if record["mode"] == "tx":
        reasons = []
        if record["verified_frames"] != record["sent_frames"]:
            reasons.append("verified %d/%d frames"
                           % (record["verified_frames"], record["sent_frames"]))
        if record["sequence_gaps"]:
            reasons.append("sequence out of order or incomplete")
        if record["duplicate_frames"]:
            reasons.append("duplicate sequence numbers")
        if record["short_frames"]:
            reasons.append("%d frames with the wrong length"
                           % record["short_frames"])
        if record["bad_payload"]:
            reasons.append("%d frames with the wrong payload"
                           % record["bad_payload"])
        if record.get("bad_type"):
            reasons.append("%d unexpected frame types" % record["bad_type"])
        if record.get("trailing_bytes"):
            reasons.append("%d trailing bytes after the last frame"
                           % record["trailing_bytes"])
        if record["crc_errors"]:
            reasons.append("%d crc errors" % record["crc_errors"])
        want = record["sent_frames"] * record["frame_len"]
        if record["bytes_received"] != want:
            reasons.append("payload %d != requested %d"
                           % (record["bytes_received"], want))

        # C2: the closing report is part of the result.
        missing = record.get("missing") or []
        if missing:
            return "INSTRUMENT-FAIL", ["incomplete report: %s"
                                       % ", ".join(sorted(set(missing)))]

        report = record.get("report") or {}
        if report.get("mode") != "tx":
            reasons.append("report mode %r != tx" % report.get("mode"))
        if int(report.get("expected", -1)) != want:
            reasons.append("report expected %s != %d"
                           % (report.get("expected"), want))
        if report.get("reason") != "complete":
            reasons.append("target ended TX early: %s"
                           % (report.get("reason") or "no reason given"))
        if int(report.get("txlost", 0)):
            reasons.append("%d bytes the port refused to send"
                           % int(report.get("txlost", 0)))

        return ("PASS" if not reasons else "FAIL"), reasons

    missing = record.get("missing") or []
    if missing:
        return "INSTRUMENT-FAIL", ["incomplete report: %s"
                                   % ", ".join(sorted(set(missing)))]

    res = record["result"]
    reasons = []

    if res.get("mode") != record["mode"]:
        reasons.append("report mode %r != requested %r"
                       % (res.get("mode"), record["mode"]))
    if int(res.get("expected", -1)) != record["sent_payload"]:
        reasons.append("report expected %s != sent %d"
                       % (res.get("expected"), record["sent_payload"]))

    lost = int(res["lost"])
    dup = int(res["dup"])
    crc = int(res["crc"])
    swdrop = int(res["swdrop"])
    ore = int(res["ore"])
    txlost = int(res["txlost"])
    payload = int(res["payload"])
    reason = res.get("reason", "")

    if payload != record["sent_payload"]:
        reasons.append("payload %d != sent %d"
                       % (payload, record["sent_payload"]))
    if lost:
        reasons.append("%d frame gaps" % lost)
    if dup:
        reasons.append("%d duplicate/out-of-order frames" % dup)
    if crc:
        reasons.append("%d crc errors" % crc)
    if swdrop:
        reasons.append("%d software drops" % swdrop)
    if ore:
        reasons.append("%d hardware overruns" % ore)
    if txlost:
        reasons.append("%d bytes the port refused to send" % txlost)
    if reason != "complete":
        reasons.append("run ended early: %s" % (reason or "no reason given"))

    if record["mode"] == "stall":
        # Deliberate overload: loss is expected, but it must be counted.
        accounted = (lost + dup + crc + swdrop + ore) > 0
        if not accounted:
            reasons.append("stall produced no countable loss at all")
        return ("ACCOUNTED" if accounted else "FAIL"), reasons

    return ("PASS" if not reasons else "FAIL"), reasons


def print_table(records):
    print()
    print("%-6s %10s %10s %6s %6s %7s %6s %6s %8s %s"
          % ("mode", "payload", "frames", "lost", "crc", "swdrop", "ore",
             "isr", "kbps", "verdict"))
    for record in records:
        if record["mode"] == "tx":
            print("%-6s %10s %10s %6s %6s %7s %6s %6s %8s %s"
                  % ("tx", record["bytes_received"], record["verified_frames"],
                     "-", "-", "-", "-", "-", "-", record["verdict"]))
            continue
        res = record["result"]
        kbps = int(res.get("kbps_x10", 0)) / 10.0 if "kbps_x10" in res else 0.0
        print("%-6s %10s %10s %6s %6s %7s %6s %6s %8.1f %s"
              % (record["mode"], res.get("payload", "?"), res.get("frames", "?"),
                 res.get("lost", "?"), res.get("crc", "?"), res.get("swdrop", "?"),
                 res.get("ore", "?"), res.get("isr", "?"), kbps,
                 record["verdict"]))
        if record["reasons"]:
            print("       %s" % "; ".join(record["reasons"]))

    for record in records:
        res = record.get("result") or {}
        if res.get("freq"):
            freq = int(res["freq"])
            micro = lambda value: (int(value) * 1e6 / freq) if freq else 0
            print()
            print("timing @ %d Hz: isr_max=%.1f us  rxoff_max=%.1f us  "
                  "isr_gap_max=%.1f us"
                  % (freq, micro(res.get("isr_max", 0)),
                     micro(res.get("rxoff_max", 0)),
                     micro(res.get("isr_gap_max", 0))))
            break


def main():
    parser = argparse.ArgumentParser(description="UART layered measurement")
    parser.add_argument("--port", default="COM33")
    parser.add_argument("--baud", type=int, default=1000000)
    parser.add_argument("--mode", choices=["raw", "echo", "stall", "tx"],
                        default="raw")
    parser.add_argument("--bytes", type=int, default=1048576)
    parser.add_argument("--frame", type=int, default=256)
    parser.add_argument("--stall-ms", type=int, default=20)
    parser.add_argument("--tx-frames", type=int, default=4096)
    parser.add_argument("--timeout", type=float, default=180.0)
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--reset", action="store_true",
                        help="power-cycle the board first (RTS = LDO enable)")
    parser.add_argument("--log", default=None)
    args = parser.parse_args()

    harness = Harness(args.port, args.baud, args.reset)
    records = []
    try:
        banner = harness.wait_ready(15 if args.reset else 3)
        print("target: %s" % banner.decode("latin-1").replace("\r", "")
              .strip().replace("\n", " | "))
        print("port=%s baud=%d frame=%d" % (args.port, args.baud, args.frame))

        if args.all:
            plan = [("raw", args.bytes), ("echo", min(args.bytes, 262144)),
                    ("stall", min(args.bytes, 65536))]
            for mode, nbytes in plan:
                record = run_mode(harness, mode, nbytes, args.frame,
                                  args.stall_ms, args.timeout)
                record["verdict"], record["reasons"] = judge(record)
                records.append(record)
                print("ran %-5s %d bytes -> %s"
                      % (mode, nbytes, record["verdict"]))

            record = run_tx(harness, args.tx_frames, args.frame, args.timeout)
            record["verdict"], record["reasons"] = judge(record)
            records.append(record)
            print("ran tx    %d frames -> %s" % (args.tx_frames, record["verdict"]))

            record = run_mode(harness, "raw", 4096, args.frame, 0, 30)
            record["verdict"], record["reasons"] = judge(record)
            records.append(record)
            print("ran raw   recovery -> %s" % record["verdict"])
        elif args.mode == "tx":
            record = run_tx(harness, args.tx_frames, args.frame, args.timeout)
            record["verdict"], record["reasons"] = judge(record)
            records.append(record)
        else:
            record = run_mode(harness, args.mode, args.bytes, args.frame,
                              args.stall_ms, args.timeout)
            record["verdict"], record["reasons"] = judge(record)
            records.append(record)
    finally:
        harness.close()

    print_table(records)

    if args.log:
        with open(args.log, "w", encoding="utf-8") as handle:
            handle.write("# uart-layered-test %s port=%s baud=%d frame=%d\n"
                         % (time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                            args.port, args.baud, args.frame))
            for record in records:
                handle.write(repr(record) + "\n")
        print("\nlog: %s" % args.log)

    failed = [record for record in records
              if record["verdict"] in ("FAIL", "INSTRUMENT-FAIL")]
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
