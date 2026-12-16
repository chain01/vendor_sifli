#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/sf32_image_profile.py
#
# Single source of truth for "is this blob allowed to be written to the HCPU
# main partition of this board?".
#
# Both flash-main.py (the writer) and decode-ftab.py (the read-back decoder)
# import this module, so a decoding report can never accept an image the
# writer would reject (review issue R6 follow-up).
#
# A "profile" only describes the RAM window the image was linked for:
#   nuttx : the current NuttX build, HPSYS RAM0 only (128 KiB)
#   sdk   : the original SiFli firmware backup, whose linked RAM is larger
#
# Everything else (image base, partition size, minimum vector table) is fixed
# by the board and is not profile dependent.
# ##############################################################################

MAIN_BASE = 0x12200000
MAIN_SIZE = 0x00200000

MIN_IMAGE = 512          # 16 + 106 vectors * 4 bytes = 488, rounded up

PROFILES = {
    "nuttx": {
        "ram_lo": 0x20000000,
        "ram_hi": 0x20020000,   # stops before the SFBL RAM image
        "description": "NuttX build, HPSYS RAM0 only (128 KiB)",
    },
    "sdk": {
        "ram_lo": 0x20000000,
        "ram_hi": 0x2006fc00,   # original firmware HCPU RAM partition
        "description": "original SDK firmware backup, full HCPU RAM",
    },
}


def profile(name):
    try:
        return PROFILES[name]
    except KeyError:
        raise SystemExit("unknown profile %r (known: %s)"
                         % (name, ", ".join(sorted(PROFILES))))


def check_image(data, name="nuttx"):
    """Return the list of contract violations for a main-partition image.

    An empty list means the blob is acceptable for its profile.  The checks are
    deliberately about bootability, not about authenticity: the FTAB decides
    whether the image is encrypted or signed.
    """
    prof = profile(name)
    ram_lo = prof["ram_lo"]
    ram_hi = prof["ram_hi"]

    problems = []
    if not data:
        return ["image is empty"]

    if len(data) < MIN_IMAGE:
        problems.append("image is only %d bytes, a full vector table needs %d"
                        % (len(data), MIN_IMAGE))
    if len(data) > MAIN_SIZE:
        problems.append("image is 0x%x bytes, larger than the 0x%x partition"
                        % (len(data), MAIN_SIZE))

    if len(data) < 8:
        return problems          # too short to hold a vector table at all

    msp = int.from_bytes(data[0:4], "little")
    reset = int.from_bytes(data[4:8], "little")

    if not (ram_lo <= msp <= ram_hi):
        problems.append("vector[0] MSP 0x%08x is outside 0x%08x..0x%08x (%s)"
                        % (msp, ram_lo, ram_hi, prof["description"]))
    if msp % 8:
        problems.append("vector[0] MSP 0x%08x is not 8-byte aligned" % msp)
    if not (reset & 1):
        problems.append("vector[1] reset 0x%08x has no Thumb bit" % reset)

    entry = reset & ~1
    if not (MAIN_BASE <= entry < MAIN_BASE + len(data)):
        problems.append("vector[1] reset 0x%08x is outside this image"
                        " (0x%08x..0x%08x)"
                        % (entry, MAIN_BASE, MAIN_BASE + len(data)))
    return problems
