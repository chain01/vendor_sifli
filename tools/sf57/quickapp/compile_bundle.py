#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Add local, ordinary QuickJS modules to an SF57 gallery copy. Never run app code."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="source gallery with picker.txt and unpacked JS apps")
    parser.add_argument("dest", type=Path, help="new build output directory (must not exist)")
    parser.add_argument("--quickjs", type=Path, default=Path(__file__).resolve().parents[5] / "apps/interpreters/quickjs/quickjs",
                        help="same QuickJS source directory used by the board")
    parser.add_argument("--cc", default=os.environ.get("HOST_CC", "cc"), help="native compiler")
    args = parser.parse_args()
    src, dest, js = args.source.resolve(), args.dest.resolve(), args.quickjs.resolve()
    if not (src / "picker.txt").is_file() or not (src / "apps").is_dir():
        parser.error("missing picker.txt or apps")
    if dest == src or src in dest.parents or dest.exists() or args.dest.is_symlink():
        parser.error("choose an unused output directory outside the input")
    for asset in src.rglob("*"):
        if asset.is_symlink() or asset.suffix.lower() == ".jsc":
            parser.error(f"refusing links or existing bytecode: {asset}")
    if sys.byteorder != "little":
        parser.error("requires a little-endian build host")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        tool = Path(tmp) / "sf57_jsc"
        files = [js / f for f in ("quickjs.c", "libregexp.c", "libunicode.c", "cutils.c")]
        subprocess.run([args.cc, "-std=gnu11", "-O0", '-DCONFIG_VERSION="2020-11-08"',
                        "-include", "sys/types.h", "-I", js, Path(__file__).with_name("sf57_jsc.c"),
                        *files, "-lm", "-pthread", "-o", tool], check=True)
        out = Path(tmp) / "bundle"
        shutil.copytree(src, out)
        count = total_js = total_jsc = 0
        compiled_pages = []
        for pkg in sorted((out / "apps").iterdir()):
            if pkg.name == "com.example.sf57.bench":
                continue
            # Only compile the declared page entry points, not support files.
            manifest = json.loads((pkg / "manifest.json").read_text())
            pages = manifest["router"]["pages"]
            if manifest["package"] != pkg.name or manifest["router"]["entry"] not in pages:
                raise ValueError(f"unexpected manifest in {pkg.name}")
            modules = [pkg / "app.js"]
            for route, info in sorted(pages.items()):
                component = info["component"]
                if not route.startswith("pages/") or ".." in Path(route).parts or Path(component).name != component:
                    raise ValueError(f"invalid route {route!r} in {pkg.name}")
                modules.append(pkg / route / (component + ".js"))
            compiled_pages.extend(modules[1:])
            for app_js in modules:
                app_jsc = app_js.with_suffix(".jsc")
                subprocess.run([tool, app_js, app_jsc], check=True)
                count += 1
                total_js += app_js.stat().st_size
                total_jsc += app_jsc.stat().st_size
                print(f"{app_jsc.relative_to(out)} {app_js.stat().st_size} -> {app_jsc.stat().st_size}")
        if count == 0:
            parser.error("no JS modules to compile")
        for asset in src.rglob("*"):
            if asset.is_file() and asset.read_bytes() != (out / asset.relative_to(src)).read_bytes():
                raise SystemExit(f"source changed during compile: {asset}")
        # The 7 MiB HCPU partition cannot hold both copies of each page.
        # Keep app.js as required by the picker. Source pages stay in src.
        for page in compiled_pages:
            page.unlink()
        out.rename(dest)
        print(f"PASS {count} modules, compiled {total_js} JS bytes to {total_jsc} JSC bytes")


if __name__ == "__main__":
    main()
