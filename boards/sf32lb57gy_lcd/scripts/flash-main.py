#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/flash-main.py
#
# Limited-write flash helper for the SF32LB57GY LCD board.
#
# It writes ONE image to the HCPU "main" partition at 0x12200000 and nothing
# else.  It never touches the FTAB (0x12000000) or the bootloader
# (0x12010000).  The FTAB read back from this board says:
#
#   ftab[4] base = xip_base = 0x12200000, size = 0x00200000, flags = 0
#   imgs[2] flags = 0x0002 (AUTO, not encrypted), key/sig = all zero
#
# so a plain binary is executed in place and no table update is required.
#
# Usage (Windows host, COM port must be free):
#   flash-main.py --image nuttx.bin                  # dry run, no write
#   flash-main.py --image nuttx.bin --yes            # write + verify
#   flash-main.py --image main-0x12200000.bin --profile sdk --yes  # restore the backup
#
# The write is followed by an independent read-back and a byte comparison;
# the result is printed as a small evidence block.
# ##############################################################################

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sf32_image_profile as profile  # noqa: E402

MAIN_BASE = profile.MAIN_BASE
MAIN_SIZE = profile.MAIN_SIZE
MIN_IMAGE = profile.MIN_IMAGE


def find_sftool(explicit):
    if explicit:
        p = Path(explicit)
        if not p.is_file():
            raise SystemExit("FAIL: --sftool does not name a file: %s" % p)
        return p
    home = Path.home()
    root = home / ".sifli" / "tools" / "sftool"
    candidates = sorted(root.glob("*/sftool.exe"), reverse=True) if root.is_dir() else []
    if candidates:
        return candidates[0]
    import shutil

    found = shutil.which("sftool")
    if found:
        return Path(found)
    raise SystemExit("FAIL: sftool not found; pass --sftool")


def check_image(data, name="nuttx"):
    """Board contract check, shared with decode-ftab.py."""
    return profile.check_image(data, name)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True, help="binary to write")
    ap.add_argument("--port", default="COM33")
    ap.add_argument("--baud", default="1000000")
    ap.add_argument("--chip", default="SF32LB57")
    ap.add_argument("--memory", default="nor")
    ap.add_argument("--sftool")
    ap.add_argument("--expect-sha256", help="refuse to write if it differs")
    ap.add_argument("--profile", choices=["nuttx", "sdk"],
                    default="nuttx",
                    help="validation profile: 'nuttx' for a NuttX build (128 KiB"
                         " RAM window), 'sdk' when restoring the original"
                         " firmware backup (larger RAM layout)")
    ap.add_argument("--yes", action="store_true",
                    help="actually write; without it only the plan is printed")
    args = ap.parse_args()

    image = Path(args.image)
    if not image.is_file():
        raise SystemExit("FAIL: no such file: %s" % image)
    data = image.read_bytes()
    sha = hashlib.sha256(data).hexdigest()

    print("=== flash plan (limited write) ===")
    print("image      : %s" % image)
    print("bytes      : %d (0x%x)" % (len(data), len(data)))
    print("sha256     : %s" % sha)
    print("write area : 0x%08x..0x%08x  (main partition only)"
          % (MAIN_BASE, MAIN_BASE + len(data)))
    print("untouched  : FTAB 0x12000000, bootloader 0x12010000, "
          "everything above 0x%08x" % (MAIN_BASE + len(data)))

    problems = check_image(data, args.profile)
    if problems:
        print()
        for p in problems:
            print("FAIL: %s" % p)
        return 2
    print("image check: OK (profile %s: MSP/reset/size under the board contract)"
          % args.profile)

    if args.expect_sha256 and args.expect_sha256.lower() != sha:
        print("FAIL: sha256 mismatch: expected %s" % args.expect_sha256)
        return 2

    sftool = find_sftool(args.sftool)
    cmd = [str(sftool), "-c", args.chip, "-m", args.memory,
           "-p", args.port, "-b", str(args.baud),
           "write_flash", "--verify", "%s@0x%08x" % (image, MAIN_BASE)]

    if not args.yes:
        print()
        print("dry run: nothing was written.  Command that would run:")
        print("  " + " ".join(cmd))
        print("Re-run with --yes to write and verify.")
        return 0

    print()
    print("writing ...")
    rc = subprocess.run(cmd).returncode
    if rc != 0:
        print("FAIL: sftool write_flash returned %d" % rc)
        return rc

    # Independent read-back of exactly the bytes we wrote.
    with tempfile.TemporaryDirectory() as tmp:
        rb = Path(tmp) / "readback.bin"
        cmd = [str(sftool), "-q", "-c", args.chip, "-m", args.memory,
               "-p", args.port, "-b", str(args.baud), "read_flash",
               "%s@0x%08x:0x%x" % (rb, MAIN_BASE, len(data))]
        print("read-back ...")
        rc = subprocess.run(cmd).returncode
        if rc != 0:
            print("FAIL: read_flash returned %d" % rc)
            return rc
        back = rb.read_bytes()

    back_sha = hashlib.sha256(back).hexdigest()
    print()
    print("=== result ===")
    print("written sha256 : %s" % sha)
    print("read-back sha  : %s" % back_sha)
    if back == data:
        print("RESULT: PASS (independent read-back matches)")
        return 0
    print("RESULT: FAIL (read-back differs from the written image)")
    return 1


if __name__ == "__main__":
    sys.exit(main())
