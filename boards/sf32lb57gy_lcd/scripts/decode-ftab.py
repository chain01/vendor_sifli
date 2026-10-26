#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/decode-ftab.py
#
# Decode an SF32LB57 FTAB (sec_configuration) image read back from flash and
# sanity-check the HCPU application image at its ftab[] base.
#
# Usage:
#   decode-ftab.py <ftab.bin> [--image <main.bin>@<load-address>]
#
# The structure layout comes from the fixed SDK reference (SiFli-SDK
# d0a932f8, middleware/dfu/dfu.h):
#
#   +0x0000  uint32 magic                (SEC_CONFIG_MAGIC 0x53454346)
#   +0x0004  struct flash_table ftab[16] (16 bytes each: base,size,xip_base,flags)
#   +0x0104  uint8 sig_pub_key[294]
#   +0x0122  uint8 padding[32]
#   +0x1000  struct image_header_enc imgs[14]  (512 bytes each)
#   +0x2c00  struct image_header_enc *running_imgs[4]
#
# Everything here is read-only analysis.  It never touches hardware.
# ##############################################################################

import argparse
import hashlib
import struct
import sys

SEC_CONFIG_MAGIC = 0x53454346
FTAB_OFFSET = 0x0004
FTAB_COUNT = 16
IMGS_OFFSET = 0x1000
IMGS_COUNT = 14
IMAGE_HEADER_SIZE = 512

# flash_table index -> image id, from dfu.h
IDX_TO_NAME = {
    0: "LCPU",
    1: "BL   (bootloader)",
    2: "HCPU (main)",
    3: "BOOT (rom patch)",
    4: "LCPU2",
    5: "BCPU2",
    6: "HCPU2",
    7: "BOOT2",
}

DFU_FLAG_ENC = 0x01
DFU_FLAG_AUTO = 0x02
DFU_FLAG_SINGLE = 0x04
DFU_FLAG_COMPRESS = 0x10


def decode_flags(flags):
    names = []
    if flags & DFU_FLAG_ENC:
        names.append("ENC(encrypted)")
    if flags & DFU_FLAG_AUTO:
        names.append("AUTO")
    if flags & DFU_FLAG_SINGLE:
        names.append("SINGLE")
    if flags & DFU_FLAG_COMPRESS:
        names.append("COMPRESS")
    return ",".join(names) if names else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ftab", help="FTAB image read back from 0x12000000")
    ap.add_argument(
        "--image",
        action="append",
        default=[],
        metavar="FILE@ADDR",
        help="application image plus its flash address (may be repeated)",
    )
    ap.add_argument(
        "--image-window",
        default="0x12200000:0x200000",
        help="HCPU flash window as ADDR:SIZE (default 0x12200000:0x200000)",
    )
    args = ap.parse_args()

    data = open(args.ftab, "rb").read()
    print("FTAB file      : %s" % args.ftab)
    print("size           : %d bytes (0x%x)" % (len(data), len(data)))
    print("sha256         : %s" % hashlib.sha256(data).hexdigest())

    if len(data) < IMGS_OFFSET + IMAGE_HEADER_SIZE:
        print("FAIL: file is too small to hold the image table")
        return 1

    magic = struct.unpack_from("<I", data, 0)[0]
    print("magic          : 0x%08x %s"
          % (magic, "OK (SEC_CONFIG_MAGIC)" if magic == SEC_CONFIG_MAGIC
             else "MISMATCH"))
    if magic != SEC_CONFIG_MAGIC:
        return 1

    print()
    print("flash_table[]  base       size       xip_base   flags")
    for i in range(FTAB_COUNT):
        off = FTAB_OFFSET + 16 * i
        base, size, xip, flags = struct.unpack_from("<4I", data, off)
        if base == 0 and size == 0 and xip == 0:
            continue
        print("  [%2d] %-10s 0x%08x 0x%08x 0x%08x 0x%08x"
              % (i, IDX_TO_NAME.get(i, ""), base, size, xip, flags))

    print()
    print("imgs[] (image_header_enc, %d bytes each @ +0x%04x)"
          % (IMAGE_HEADER_SIZE, IMGS_OFFSET))
    print("  idx  name              length      blksize flags   ver")
    for i in range(IMGS_COUNT):
        off = IMGS_OFFSET + IMAGE_HEADER_SIZE * i
        if off + IMAGE_HEADER_SIZE > len(data):
            break
        length, blksize, flags = struct.unpack_from("<IHH", data, off)
        if length in (0, 0xFFFFFFFF):
            continue
        ver = data[off + 8 + 32 + 256: off + 8 + 32 + 256 + 20]
        ver = ver.split(b"\x00")[0].decode("ascii", "replace")
        print("  [%2d] %-16s 0x%08x  0x%04x  0x%04x  %-10s %s"
              % (i, IDX_TO_NAME.get(i, ""), length, blksize, flags,
                 decode_flags(flags), ver))

    # HCPU application image check
    (win_addr, win_size) = [int(x, 0) for x in args.image_window.split(":")]

    hcpu_idx = 2                      # DFU_FLASH_IMG_HCPU(4) - DFU_FLASH_IMG_LCPU(2)
    off = IMGS_OFFSET + IMAGE_HEADER_SIZE * hcpu_idx
    length, blksize, flags = struct.unpack_from("<IHH", data, off)
    hcpu_base, hcpu_size, hcpu_xip, hcpu_ftab_flags = struct.unpack_from(
        "<4I", data, FTAB_OFFSET + 16 * 4)
    hcpu_img_len = length

    print()
    print("HCPU contract")
    print("  ftab[4].base     = 0x%08x" % hcpu_base)
    print("  ftab[4].size     = 0x%08x" % hcpu_size)
    print("  ftab[4].xip_base = 0x%08x" % hcpu_xip)
    print("  imgs[2].length   = 0x%08x" % hcpu_img_len)
    print("  imgs[2].flags    = 0x%04x %s" % (flags, decode_flags(flags)))

    rc = 0
    if hcpu_base != hcpu_xip:
        print("  NOTE: base != xip_base (the bootloader would copy/alias)")
    if hcpu_base != win_addr:
        print("  FAIL: HCPU base 0x%08x is not the expected 0x%08x"
              % (hcpu_base, win_addr))
        rc = 1
    if hcpu_size != win_size:
        print("  FAIL: HCPU partition size 0x%08x != expected 0x%08x"
              % (hcpu_size, win_size))
        rc = 1
    if hcpu_img_len > hcpu_size:
        print("  FAIL: image length exceeds the partition")
        rc = 1
    if flags & DFU_FLAG_ENC:
        print("  FAIL: image is flagged encrypted; a plain NuttX image must not"
              " be written here")
        rc = 1

    for spec in args.image:
        path, addr = spec.rsplit("@", 1)
        addr = int(addr, 0)
        img = open(path, "rb").read()
        print()
        print("image          : %s @ 0x%08x, %d bytes (0x%x)"
              % (path, addr, len(img), len(img)))
        print("  sha256       : %s" % hashlib.sha256(img).hexdigest())
        if addr != hcpu_base:
            print("  FAIL: image address does not match ftab[4].base")
            rc = 1
        msp, reset = struct.unpack_from("<II", img, 0)
        msp_in_ram = 0x20000000 <= msp <= 0x20080000
        msp_aligned = msp % 8 == 0
        entry = reset & ~1
        entry_in_window = 0x12000000 <= entry <= 0x12400000
        print("  vector[0] MSP   = 0x%08x (RAM? %s, 8B aligned? %s)"
              % (msp, msp_in_ram, msp_aligned))
        print("  vector[1] reset = 0x%08x (Thumb? %s, in window? %s)"
              % (reset, bool(reset & 1), entry_in_window))

        # Any contract violation is a hard failure, not a printed observation
        # (review issue R6).
        if not msp_in_ram:
            print("  FAIL: MSP is outside the RAM window")
            rc = 1
        if not msp_aligned:
            print("  FAIL: MSP is not 8-byte aligned")
            rc = 1
        if not (reset & 1):
            print("  FAIL: reset vector has no Thumb bit")
            rc = 1
        if not entry_in_window:
            print("  FAIL: reset vector is outside the HCPU image window")
            rc = 1
        # The stored length must at least cover the vector table; a much
        # longer length means trailing padding or stale metadata.
        if hcpu_img_len and hcpu_img_len > len(img):
            print("  NOTE: imgs[2].length (0x%x) is larger than the file "
                  "we read (0x%x)" % (hcpu_img_len, len(img)))
        if len(img) > hcpu_size:
            print("  FAIL: image is larger than the partition")
            rc = 1

    print()
    print("RESULT: %s" % ("OK" if rc == 0 else "FAIL"))
    return rc


if __name__ == "__main__":
    sys.exit(main())
