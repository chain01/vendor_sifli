#!/usr/bin/env python3
"""Build the SF32LB57 NOR ROM table from source; validate both images first."""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

BOARD = Path(__file__).resolve().parents[1]
HEADER = BOARD / "include/sf57_layout.h"
IMAGE_COUNT = 14

def limits(board="lcd"):
    text = HEADER.read_text()
    if board == "epd":
        text = text.split("#ifdef CONFIG_SF57_BOARD_EPD", 1)[0]
        text += HEADER.with_name("sf57_epd_layout.h").read_text()
    return {k: int(v, 16) for k, v in re.findall(
        r"^#define SF57_(\w+)\s+(0x[0-9a-fA-F]+)$", text, re.M)}

def check_image(name, data, run, capacity, ram_first, ram_last):
    if not 8 <= len(data) <= capacity:
        raise ValueError(f"{name}: {len(data)} bytes outside image capacity {capacity}")
    sp, pc = struct.unpack_from("<II", data)
    if sp & 7 or not ram_first < sp <= ram_last:
        raise ValueError(f"{name}: invalid initial stack {sp:#x}")
    if not pc & 1 or not run <= pc - 1 < run + len(data):
        raise ValueError(f"{name}: reset vector {pc:#x} outside image")

def make_table(layout, loader, app):
    l = layout
    image_table = l["TABLE_IMAGES"]
    descriptor = l["TABLE_IMG_SIZE"]
    running = image_table + IMAGE_COUNT * descriptor
    check_image("stage2", loader, l["BOOT_RUN"], l["BOOT_LIMIT"],
                l["BOOT_RUN"] + len(loader), l["BOOT_STACK"])
    check_image("HCPU", app, l["APP_BASE"], l["APP_LIMIT"],
                l["SRAM_BASE"], l["SRAM_BASE"] + l["SRAM_SIZE"])
    end = l["NOR_BASE"] + l["NOR_SIZE"]
    regions = ((l["NOR_BASE"], l["TABLE_SIZE"]),
               (l["CAL_BASE"], l["CAL_SIZE"]),
               (l["BOOT_STORAGE"], l["BOOT_LIMIT"]),
               (l["APP_BASE"], l["APP_LIMIT"]))
    extra = ("RESOURCE", "WAVE", "FS", "DFU") if "WAVE_BASE" in l else ("FS", "BENCH")
    regions += tuple((l[key + "_BASE"], l[key + "_SIZE"]) for key in extra)
    previous_end = l["NOR_BASE"]
    for base, size in regions:
        if base < previous_end or base + size > end or (base | size) & 0xfff:
            raise ValueError("invalid, overlapping, or out-of-NOR board region")
        previous_end = base + size
    if running + 16 > l["TABLE_SIZE"]:
        raise ValueError("ROM table exceeds its partition")
    # 57x ROM ABI: 16 allocation entries, fourteen 512-byte descriptors,
    # then pointers to the active LCPU, bootloader, HCPU and patch images.
    table = bytearray(running + 16)
    struct.pack_into("<I", table, 0, 0x53454346)
    entries = {0: (l["NOR_BASE"], l["TABLE_SIZE"], 0),
               1: (l["CAL_BASE"], l["CAL_SIZE"], 0),
               3: (l["BOOT_STORAGE"], l["BOOT_LIMIT"], l["BOOT_RUN"]),
               4: (l["APP_BASE"], l["APP_LIMIT"], l["APP_BASE"])}
    entries[7] = entries[3]
    entries[8] = entries[4]
    for idx, fields in entries.items():
        struct.pack_into("<4I", table, 4 + idx * 16, *fields, 0)
    for idx in range(IMAGE_COUNT):
        struct.pack_into("<I", table, image_table + idx * descriptor, 0xffffffff)
    for idx, size in ((1, len(loader)), (2, len(app)), (6, len(app))):
        struct.pack_into("<IHH", table, image_table + idx * descriptor,
                         size, descriptor, 2)
    active = [0xffffffff, l["NOR_BASE"] + image_table + descriptor,
              l["NOR_BASE"] + image_table + 2 * descriptor, 0xffffffff]
    struct.pack_into("<4I", table, running, *active)
    return bytes(table)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("loader", type=Path)
    parser.add_argument("app", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--board", choices=("lcd", "epd"), default="lcd")
    args = parser.parse_args()
    l = limits(args.board)
    boot, app = args.loader.read_bytes(), args.app.read_bytes()
    try:
        table = make_table(l, boot, app)
    except ValueError as e:
        parser.error(str(e))
    args.output.mkdir(parents=True, exist_ok=True)
    entries = []
    for filename, base, data in (("hcpu.bin", l["APP_BASE"], app),
                                 ("stage2.bin", l["BOOT_STORAGE"], boot),
                                 ("ftab.bin", l["NOR_BASE"], table)):
        (args.output / filename).write_bytes(data)
        entries.append(dict(file=filename, address=hex(base), size=len(data),
                            sha256=hashlib.sha256(data).hexdigest()))
    (args.output / "images.json").write_text(json.dumps(entries, indent=2) + "\n")

if __name__ == "__main__":
    main()
