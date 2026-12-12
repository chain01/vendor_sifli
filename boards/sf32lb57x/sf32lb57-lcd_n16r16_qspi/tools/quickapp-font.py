#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build a compact MiSans from the selected EPD application resources."""
from pathlib import Path
import re
import sys

try:
    from fontTools import subset
    from fontTools.ttLib import TTFont
except ImportError:
    sys.exit("EPD QuickApp requires fonttools in the active Python environment")

source, package, target = map(Path, sys.argv[1:])
points = set(range(32, 127))
for asset in package.rglob("*"):
    if asset.is_file() and asset.suffix.lower() in {".js", ".json", ".txt", ".css", ".ux"}:
        text = asset.read_text(encoding="utf-8")
        points.update(map(ord, text))
        points.update(int(m, 16) for m in re.findall(r"\\u([a-fA-F0-9]{4})", text))

font = TTFont(source, recalcTimestamp=False)
opts = subset.Options()
opts.hinting = False
worker = subset.Subsetter(options=opts)
worker.populate(unicodes=points)
worker.subset(font)
font.save(target)
