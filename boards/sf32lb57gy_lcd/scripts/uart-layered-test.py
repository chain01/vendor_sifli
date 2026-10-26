#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/uart-layered-test.py
#
# Host half of the batch-B UART measurement (H-06).  It talks to the
# uarttest image (configs/uarttest), which is a single-consumer framed harness
# with no shell; see chips/sf32/sf32_uarttest.c for the target side.
#
# The point is to attribute loss to a layer instead of calling it "UART drops
# characters":
#
#   hardware   ore  > 0                      -> receiver not serviced in time
#              fe/ne/pe > 0                  -> line/signal problem
#   software   swdrop > 0                    -> driver drained RDR but the ring
#                                               or the consumer lost the bytes
#   framing    lost/crc > 0 with swdrop == 0 -> the bytes never reached the
#                                               driver at all (wire/host side)
#   transmit   host RX < target `echoed`/tx  -> loss on the TX direction
#
# Modes:
#   raw    fast read, no output (best case)
#   echo   one write() per received byte, the same pace as NSH's readline echo
#   stall  deliberate stall every 32 bytes: forces ring overflow on purpose
#          (this is the "overload + recovery" test, not a pass/fail of H-06)
#   tx     target generates frames, host verifies sequence, payload and CRC
#
# Usage:
#   uart-layered-test.py --port COM33 --mode raw --bytes 1048576
#   uart-layered-test.py --port COM33 --all
#
# Exit status: 0 only when every requested mode met its criterion.
# ##############################################################################

import argparse
import os
import struct
import sys
import time

MAGIC0 = 0x53
MAGIC1 = 0x46
TYPE_DATA = 0x01
TYPE_CTRL = 0x02
OVERHEAD = 13

REPORT_MARK = b"UT RESULT "


# ---------------------------------------------------------------------------
# CRC-32 (IEEE), same bitwise definition as the target
# ---------------------------------------------------------------------------

def crc32(data, crc=0xffffffff):
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1))
    return crc ^ 0xffffffff


def build_frame(ftype, seq, payload=b""):
    head = bytes([MAGIC0, MAGIC1, ftype]) + struct.pack("<IH", seq, len(payload))
    crc = crc32(head[2:] + payload)
    return head + payload + struct.pack("<I", crc)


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
    if got_crc != crc32(bytes([ftype]) + struct.pack("<IH", seq, length) +
                        payload):
        raise ValueError("crc mismatch at %d" % offset)
    return ftype, seq, payload, end


# ---------------------------------------------------------------------------
# Serial harness
# ---------------------------------------------------------------------------

class Harness:
    ctrl_gap = 0.002

    def __init__(self, port, baud, reset):
        import serial
        self.ser = serial.Serial(port, baud, timeout=0.2, write_timeout=10)
        self.ser.reset_input_buffer()
        if reset:
            # COM33 RTS drives the LDO enable: high = power off.
            #
            # Purge only while the board is off.  Calling reset_input_buffer()
            # shortly after power-on leaves the port returning nothing at all
            # on this Windows driver (observed repeatedly), which looks exactly
            # like a dead board.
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
        raise SystemExit("FAIL: no UT READY within %.1fs (got %r)"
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

    def send_ctrl_ok(self, text, timeout=4.0):
        """Send a control frame and wait for its UT OK / UT FAIL answer.

        Control commands answer with one line; only run/tx end with UT END, so
        they must not be waited for here.
        """

        self.send_ctrl(text)
        buf = self.read_until(b"UT OK ", timeout)
        if b"UT OK " not in buf:
            buf = self.read_until(b"UT FAIL ", 0.5) or buf
        lines = [l for l in buf.decode("latin-1").replace("\r", "").split("\n")
                 if l.startswith("UT ")]
        return lines

    def send_ctrl(self, text):
        # Control frames are paced byte by byte.  The measurement itself is
        # the data burst, which is always sent at full speed; the control
        # channel exists to start and stop a run and must not be the thing that
        # fails, otherwise a lost control frame would be reported as data loss.
        frame = build_frame(TYPE_CTRL, 0, text.encode())
        for b in frame:
            self.ser.write(bytes([b]))
            time.sleep(self.ctrl_gap)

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

    def read_until_end(self, timeout):
        buf = bytearray()
        deadline = time.time() + timeout
        while time.time() < deadline:
            chunk = self.ser.read(4096)
            if chunk:
                buf.extend(chunk)
                if b"UT END" in buf:
                    return bytes(buf)
        raise SystemExit("FAIL: no UT END within %.1fs (%d bytes)"
                         % (timeout, len(buf)))

    def read_replies(self, timeout=5.0):
        """Read ASCII reply lines until UT END; returns (lines, raw)."""
        raw = self.read_until_end(timeout)
        idx = raw.rfind(REPORT_MARK)
        text = raw[idx:] if idx >= 0 else raw
        lines = [l for l in text.decode("latin-1").replace("\r", "").split("\n")
                 if l.startswith("UT ")]
        return lines, raw


def kv(line):
    """'UT DRV a=1 b=2' -> {'a': '1', 'b': '2'}"""
    out = {}
    for token in line.split()[2:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


# ---------------------------------------------------------------------------
# Modes
# ---------------------------------------------------------------------------

def run_mode(h, mode, nbytes, frame_len, stall_ms, timeout):
    h.send_ctrl_ok("reset")

    start = time.time()
    lines = h.send_ctrl_ok("run %s %d %d" % (mode, nbytes, stall_ms))
    if not [l for l in lines if l.startswith("UT OK run")]:
        raise SystemExit("FAIL: target refused run: %r" % lines)

    frames = h.send_data(nbytes, frame_len)
    lines, raw = h.read_replies(timeout)
    elapsed = time.time() - start

    res = {}
    for line in lines:
        if line.startswith("UT RESULT "):
            res.update(kv(line))
        elif line.startswith("UT DRV "):
            res.update(kv(line))
        elif line.startswith("UT TIM "):
            res.update(kv(line))
        elif line.startswith("UT APP "):
            res.update(kv(line))
    if not res:
        raise SystemExit("FAIL: no result lines in %r" % lines)

    idx = raw.rfind(REPORT_MARK)
    before = raw[:idx] if idx > 0 else b""
    return {
        "mode": mode,
        "sent_payload": nbytes,
        "sent_frames": frames,
        "echo_rx": len(before),
        "host_elapsed_s": round(elapsed, 3),
        "result": res,
    }


def run_tx(h, frames, frame_len, timeout):
    h.send_ctrl("tx %d %d" % (frames, frame_len))
    buf = bytearray()
    deadline = time.time() + timeout
    seen = {}
    seq_ok = 0
    crc_bad = 0
    expected_next = 0
    gaps = 0
    while time.time() < deadline:
        chunk = h.ser.read(4096)
        if chunk:
            buf.extend(chunk)
            if b"UT END" in buf:
                break
    end = buf.rfind(b"UT RESULT ")
    body = bytes(buf[:end]) if end >= 0 else bytes(buf)
    off = 0
    while off < len(body) and off + 9 <= len(body):
        try:
            parsed = parse_frame(body, off)
        except ValueError:
            crc_bad += 1
            break
        if parsed is None:
            break
        ftype, seq, payload, off = parsed
        if ftype != TYPE_DATA:
            continue
        if seq != expected_next:
            gaps += (seq - expected_next) if seq > expected_next else 0
        expected_next = seq + 1
        want = bytes(((seq * 31 + i) & 0xFF) for i in range(len(payload)))
        if payload == want:
            seq_ok += 1
        seen[seq] = True
    return {
        "mode": "tx",
        "sent_frames": frames,
        "frame_len": frame_len,
        "verified_frames": seq_ok,
        "sequence_gaps": gaps,
        "crc_errors": crc_bad,
        "bytes_received": len(body),
    }


# ---------------------------------------------------------------------------
# Criteria
# ---------------------------------------------------------------------------

def judge(r):
    """Return (verdict, reasons) for one run record."""
    reasons = []
    if r["mode"] == "tx":
        ok = (r["verified_frames"] == r["sent_frames"] and
              r["sequence_gaps"] == 0 and r["crc_errors"] == 0)
        if r["verified_frames"] != r["sent_frames"]:
            reasons.append("verified %d/%d frames"
                           % (r["verified_frames"], r["sent_frames"]))
        if r["sequence_gaps"]:
            reasons.append("%d sequence gaps" % r["sequence_gaps"])
        if r["crc_errors"]:
            reasons.append("%d crc errors" % r["crc_errors"])
        return ("PASS" if ok else "FAIL"), reasons

    res = r["result"]
    lost = int(res.get("lost", 0))
    crc = int(res.get("crc", 0))
    swdrop = int(res.get("swdrop", 0))
    ore = int(res.get("ore", 0))
    payload = int(res.get("payload", 0))

    if payload != r["sent_payload"]:
        reasons.append("payload %d != sent %d" % (payload, r["sent_payload"]))
    if lost:
        reasons.append("%d frame gaps" % lost)
    if crc:
        reasons.append("%d crc errors" % crc)
    if swdrop:
        reasons.append("%d software drops" % swdrop)
    if ore:
        reasons.append("%d hardware overruns" % ore)

    if r["mode"] == "stall":
        # Deliberate overload: the run is supposed to lose data, the question
        # is whether it is *counted*.  "PASS" here means "loss is accounted
        # for", not "no loss".
        accounted = (lost + crc + swdrop + ore) > 0
        if not accounted:
            reasons.append("stall produced no countable loss at all, which"
                           " means the overload never happened")
        return ("ACCOUNTED" if accounted else "FAIL"), reasons

    return ("PASS" if not reasons else "FAIL"), reasons


def print_table(records):
    print()
    print("%-6s %10s %10s %6s %6s %7s %6s %6s %8s %s"
          % ("mode", "payload", "frames", "lost", "crc", "swdrop", "ore",
             "isr", "kbps", "verdict"))
    for r in records:
        if r["mode"] == "tx":
            print("%-6s %10s %10s %6s %6s %7s %6s %6s %8s %s"
                  % ("tx", r["bytes_received"], r["verified_frames"], "-", "-",
                     "-", "-", "-", "-", r["verdict"]))
            continue
        res = r["result"]
        kbps = int(res.get("kbps_x10", 0)) / 10.0
        print("%-6s %10s %10s %6s %6s %7s %6s %6s %8.1f %s"
              % (r["mode"], res.get("payload"), res.get("frames"),
                 res.get("lost"), res.get("crc"), res.get("swdrop"),
                 res.get("ore"), res.get("isr"), kbps, r["verdict"]))
        if r["reasons"]:
            print("       %s" % "; ".join(r["reasons"]))

    # Timing summary uses the first non-tx record that has the fields.
    for r in records:
        res = r.get("result") or {}
        if res.get("freq"):
            freq = int(res["freq"])
            us = lambda c: (int(c) * 1e6 / freq) if freq else 0
            print()
            print("timing @ %d Hz: isr_max=%.1f us  rxoff_max=%.1f us  "
                  "isr_gap_max=%.1f us"
                  % (freq, us(res.get("isr_max", 0)),
                     us(res.get("rxoff_max", 0)),
                     us(res.get("isr_gap_max", 0))))
            break


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", default="COM33")
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--mode", choices=["raw", "echo", "stall", "tx"],
                    default="raw")
    ap.add_argument("--bytes", type=int, default=1048576)
    ap.add_argument("--frame", type=int, default=256)
    ap.add_argument("--stall-ms", type=int, default=20)
    ap.add_argument("--tx-frames", type=int, default=4096)
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--all", action="store_true",
                    help="raw 1 MiB, echo, stall, tx, then a recovery run")
    ap.add_argument("--reset", action="store_true",
                    help="power-cycle the board (RTS = LDO enable) first")
    ap.add_argument("--log", default=None, help="write the report here")
    args = ap.parse_args()

    h = Harness(args.port, args.baud, args.reset)
    records = []
    try:
        banner = h.wait_ready(15 if args.reset else 3)
        print("target: %s" % banner.decode("latin-1").replace("\r", "")
              .strip().replace("\n", " | "))
        print("port=%s baud=%d frame=%d" % (args.port, args.baud, args.frame))

        if args.all:
            plan = [("raw", args.bytes), ("echo", min(args.bytes, 262144)),
                    ("stall", min(args.bytes, 65536))]
            for mode, nbytes in plan:
                r = run_mode(h, mode, nbytes, args.frame, args.stall_ms,
                             args.timeout)
                r["verdict"], r["reasons"] = judge(r)
                records.append(r)
                print("ran %-5s %d bytes -> %s" % (mode, nbytes, r["verdict"]))

            r = run_tx(h, args.tx_frames, args.frame, args.timeout)
            r["verdict"], r["reasons"] = judge(r)
            records.append(r)
            print("ran tx    %d frames -> %s" % (args.tx_frames, r["verdict"]))

            # Recovery after the deliberate overload: same image, fresh run.
            r = run_mode(h, "raw", 4096, args.frame, 0, 30)
            r["verdict"], r["reasons"] = judge(r)
            r["reasons"] = []
            if r["verdict"] != "PASS":
                r["verdict"] = "FAIL"
            records.append(r)
            print("ran raw   recovery -> %s" % r["verdict"])
        elif args.mode == "tx":
            r = run_tx(h, args.tx_frames, args.frame, args.timeout)
            r["verdict"], r["reasons"] = judge(r)
            records.append(r)
        else:
            r = run_mode(h, args.mode, args.bytes, args.frame, args.stall_ms,
                         args.timeout)
            r["verdict"], r["reasons"] = judge(r)
            records.append(r)
    finally:
        h.close()

    print_table(records)

    if args.log:
        with open(args.log, "w", encoding="utf-8") as f:
            f.write("# uart-layered-test %s port=%s baud=%d frame=%d\n"
                    % (time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                       args.port, args.baud, args.frame))
            for r in records:
                f.write(repr(r) + "\n")
        print("\nlog: %s" % args.log)

    failed = [r for r in records if r["verdict"] in ("FAIL",)]
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
