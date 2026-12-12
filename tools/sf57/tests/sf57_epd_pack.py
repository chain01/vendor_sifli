"""Check SF57 layout isolation, EPD packing limits and the serial guard."""
import importlib.util
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[5]
tools = Path(__file__).resolve().parents[1]
board = root / "vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi"
spec = importlib.util.spec_from_file_location("pack", board / "tools/pack.py")
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)
lcd, epd = pack.limits(), pack.limits("epd")
assert lcd["APP_LIMIT"] == 0x700000 and lcd["FS_BASE"] == 0x128e0000
assert lcd["BENCH_BASE"] == 0x12ff0000 and "BENCH_BASE" not in epd
assert epd["APP_BASE"] + epd["APP_LIMIT"] == 0x123d8000
assert epd["WAVE_BASE"] == 0x12b20000
assert epd["WAVE_BASE"] + epd["WAVE_SIZE"] == epd["FS_BASE"] == 0x12b60000
assert epd["FS_BASE"] + epd["FS_SIZE"] == epd["DFU_BASE"] == 0x12fc0000
assert epd["DFU_BASE"] + epd["DFU_SIZE"] == epd["NOR_BASE"] + epd["NOR_SIZE"]
loader = struct.pack("<II", epd["BOOT_STACK"], epd["BOOT_RUN"] + 1)
app = struct.pack("<II", epd["SRAM_BASE"] + 128, epd["APP_BASE"] + 1)
table = pack.make_table(epd, loader, app)
assert struct.unpack_from("<III", table, 4 + 4 * 16) == (0x12020000, 0x3b8000, 0x12020000)
assert len(table) < epd["CAL_BASE"] - epd["NOR_BASE"]
for layout, data in ((epd, app.ljust(epd["APP_LIMIT"] + 1, b"\0")),
                     ({**epd, "FS_BASE": lcd["FS_BASE"]}, app),
                     ({**epd, "FS_SIZE": epd["FS_SIZE"] + 4096}, app)):
    try:
        pack.make_table(layout, loader, data)
    except ValueError:
        continue
    raise AssertionError("unsafe NOR region accepted")
print("PASS LCD / EPD partition boundaries and oversized image rejection")

# No real images, serial module, flasher or download tools in this workspace.
with tempfile.TemporaryDirectory() as d:
    tmp = Path(d)
    sandbox = tmp / tools.relative_to(root)
    (sandbox / "tests").mkdir(parents=True)
    bindir = tmp / "bin"
    bindir.mkdir()
    for name in ("bash", "dirname", "uname", "tr", "sed", "mkdir"):
        (bindir / name).symlink_to(shutil.which(name))
    env = {"PATH": str(bindir), "HOMEBREW_PREFIX": str(tmp)}
    shutil.copy2(tools / "sf57", sandbox)
    helpers = {
        "sf57_test.py": ["hcpu.bin", "epd"],
        "tests/sf57_bus_uart.py": ["hcpu.bin"],
        "tests/sf57_tf_bench.py": ["hcpu.bin", "phase2", "1", "1"],
        "tests/sf57_panel.py": ["epic"],
        "tests/sf57_usb.py": [],
    }
    for script in helpers:
        shutil.copy2(tools / script, sandbox / script)
    for profile in ("epd", "epd-quickapp", "phase2", "epic", "quickapp"):
        target = tmp / board.relative_to(root) / "configs" / profile
        target.mkdir(parents=True)
        (target / "defconfig").touch()
        for action in ("backup", "flash", "test", "bench", "uart", "console"):
            for settings in (env, {**env, "PORT": ""}):
                result = subprocess.run([sandbox / "sf57", action, profile], cwd=tmp,
                                        env=settings, capture_output=True, text=True, timeout=5)
                assert result.returncode == 2 and "PORT" in result.stderr, result
    for script, args in helpers.items():
        result = subprocess.run([sys.executable, "-B", "-S", sandbox / script, *args],
                                cwd=tmp, env=env, capture_output=True, text=True, timeout=5)
        assert result.returncode == 1 and "PORT" in result.stderr, result
    # A supplied sftool wins over the local cache. This stub cannot flash.
    tool = bindir / "sftool"
    tool.write_text('#!/bin/sh\n[ "$*" = --version ] && echo test-from-path\n')
    tool.chmod(0o755)
    (sandbox / ".cache").mkdir(exist_ok=True)
    cached = sandbox / ".cache/sftool"
    cached.write_text("#!/bin/sh\nexit 1\n")
    cached.chmod(0o755)
    result = subprocess.run([sandbox / "sf57", "tools"], cwd=tmp, env=env,
                            capture_output=True, text=True, timeout=5)
    assert result.returncode == 0 and result.stdout.strip() == "test-from-path", result
print("PASS explicit PORT required for LCD and EPD serial actions")
print("PASS sftool selected from PATH")
