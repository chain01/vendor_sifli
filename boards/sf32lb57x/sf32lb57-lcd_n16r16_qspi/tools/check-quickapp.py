#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the SF57 QuickApp link and resources before flashing."""
import json
from pathlib import Path
import re
import sys
import zlib


def require(ok, detail):
    if not ok:
        raise SystemExit(f"QuickApp check failed: {detail}")


def check(out):
    board = Path(__file__).resolve().parents[1]
    cfg = set((out / ".config").read_text().splitlines())
    epd = "CONFIG_SF57_BOARD_EPD=y" in cfg
    if epd:
        options = ("SF57_EPD_DISPLAY", "VIDEO_FB", "FB_UPDATE",
                   "SF57_EPD_INPUT", "SF57_EPD_AUDIO")
        extra = ("epdctl_main", "epdinput_main", "sf57_epd_wifi_power", "sf57_tcon_frame")
        for opt in ("SF57_BOARD_DISPLAY", "SF57_LCD_AUDIO", "SF57_AW9523", "SF57_BOARD_INPUT",
                    "SF57_CO5300", "SF57_SDMMC2", "USART1_IFLOWCONTROL", "USART1_OFLOWCONTROL"):
            require(f"CONFIG_{opt}=y" not in cfg, f"EPD conflicts with {opt}")
        for opt in ("SF57_I2C1_SCL_PIN=20", "SF57_I2C1_SDA_PIN=21",
                    "SF57_I2C2_SCL_PIN=4", "SF57_I2C2_SDA_PIN=3"):
            require(f"CONFIG_{opt}" in cfg, opt)
        print(next(line for line in cfg if line.startswith("CONFIG_SF57_EPD_VCOM_MV=")))
    else:
        options = ("SF57_BOARD_DISPLAY", "SF57_BOARD_INPUT", "LV_USE_DRAW_EPIC",
                   "FEATURE_SYSTEM_BRIGHTNESS", "FEATURE_SYSTEM_STORAGE", "UNQLITE",
                   "SF57_LCD_AUDIO")
        extra = ("jse_system_brightness_initFeature", "jse_system_storage_initFeature",
                 "sf57_brightness_register", "uv_db_init", "unqlite_open", "sf57_input_tap",
                 "__wrap_lv_display_send_event", "__wrap_FT_New_Face", "FT_New_Memory_Face")
        require('CONFIG_FEATURE_SYSTEM_STORAGE_PATH="/data/quickapp"' in cfg,
                "writable app data root")
        glue = (out / "jidl_generated/jidl/storage.cpp").read_text()
        require('"default"' in glue and '"_default"' not in glue, "JIDL storage.get default key")
    for option in (*options, "QUICKAPP", "QUICKAPP_VAPP", "INTERPRETERS_QUICKJS",
                   "KVDB_SERVER", "NET_LOCAL", "KVDB_TEMPORARY_STORAGE",
                   "FEATURE_SYSTEM_CONFIGURATION", "FEATURE_SYSTEM_FILE",
                   "FEATURE_SYSTEM_FETCH", "NETUTILS_DHCPC", "SF57_WIFI_AIC", "SF57_GPDMA",
                   "AUDIO", "AUDIO_FORMAT_PCM", "AUDIO_DRIVER_SPECIFIC_BUFFERS",
                   "LV_USE_NUTTX_LIBUV", "NET_TCPBACKLOG", "FS_LARGEFILE"):
        require(f"CONFIG_{option}=y" in cfg, option)
    require("CONFIG_LIBUV_BACKEND_EPOLL=y" not in cfg, "libuv ABI")
    require("CONFIG_CANCELLATION_POINTS=y" not in cfg,
            "disable deferred cancellation for AIC8800 STA teardown")
    # The AIC lower half reserves 48 TX and 64 RX packets during registration.
    require(any(line.startswith("CONFIG_IOB_NBUFFERS=") and int(line.split("=")[1]) >= 112
                for line in cfg), "AIC8800 requires at least 112 I/O buffers")
    symbols = (out / "System.map").read_text()
    for sym in (*extra, "vapp_main", "JS_Eval", "QApplicationCreate",
                "__wrap_lv_nuttx_uv_init", "lv_nuttx_uv_init_partial",
                "jse_system_app_initFeature", "jse_system_router_initFeature",
                "jse_system_device_initFeature", "jse_system_configuration_initFeature",
                "jse_system_exchange_initFeature", "jse_system_file_initFeature",
                "jse_system_fetch_initFeature", "jse_system_record_initFeature",
                "jse_system_audio_initFeature", "sf57_qa_record", "sf57_qa_play",
                "audioctl_main", "sf57_audio_initialize", "sf57_dac_prepare",
                "sf57_pdm_prepare", "wifictl_main", "qaloop_main"):
        require(re.search(rf" T {sym}(?:\(|$)", symbols, re.M), sym)

    image = (out / "images/hcpu.bin").read_bytes()
    rom = (out / "boards/exclude_board/src/romfs.img").read_bytes()
    require(rom.startswith(b"-rom1fs-") and rom in image, "ROMFS image")
    require(b"kvdbd &" in rom and b"ro.product.device.screenshape=rect" in rom and
            b"persist.locale=zh_CN" in rom,
            "board properties")
    selected = (out / "sf57-quickapp-dir.txt").read_text()
    default = "com.example.sf57.media" if epd else "com.example.sf57"
    pkg = Path(selected) if selected else board / "quickapp" / default
    picker = (pkg / "picker.txt").is_file() and not (pkg / "manifest.json").exists()
    require((" T __wrap_vapp_main" in symbols) == picker, "picker linkage")
    if picker:
        bundle = pkg
        pkg = bundle / "apps/com.example.sf57.bench"
    name = json.loads((pkg / "manifest.json").read_text())["package"]
    require(f'vapp "hap://app/{name}" &'.encode() in rom, "boot URI")
    bench = name == "com.example.sf57.bench"
    if bench:
        require(not epd and "CONFIG_NET_ALLOC_DEVIF_CALLBACKS=1" in cfg and
                "CONFIG_NET_TCP_ALLOC_CONNS=1" in cfg and "CONFIG_NET_TCP_MAX_CONNS=32" in cfg,
                "refresh the LCD quickapp defconfig to use the benchmark TCP pools")
        for widget in ("BAR", "BUTTON", "LABEL", "QRCODE", "SLIDER", "SWITCH"):
            require(f"CONFIG_LV_USE_{widget}=y" in cfg, widget)
    require((b"qaloop &" in rom) == (bench or name == "com.example.sf57.media"),
            "HTTP test fixture")
    for symbol in ("jse_system_bench_initFeature", "__wrap_sf57_lcdc_blit"):
        require((f" T {symbol}" in symbols) == bench, f"unexpected instrumentation: {symbol}")
    require(b"lvgldemo widgets &" not in rom, "multiple LVGL owners")
    require((pkg / "app.js").stat().st_size, "empty app.js")
    staging = out / "boards/exclude_board/src/romfs_etc/data/app"
    packages = {name: pkg}
    if picker:
        require(not epd and bench, "picker fallback")
        require({"CONFIG_LV_USE_FS_POSIX=y", "CONFIG_LV_FS_DEFAULT_DRIVE_LETTER=65",
                 "CONFIG_LV_FS_POSIX_LETTER=65", "CONFIG_QUICKAPP_JSHEAPSIZE=4194304"} <= cfg,
                "refresh LCD defconfig for picker image decoding and JS heap")
        for filename in ("picker.txt", "picker.rgb565.z"):
            src = (bundle / filename).read_bytes()
            require(src == (staging.parent / filename).read_bytes() and src in rom, filename)
        require(len(zlib.decompress((bundle / "picker.rgb565.z").read_bytes())) == 390 * 450 * 2,
                "picker dimensions")
        packages = {}
        last = -1
        for row in (bundle / "picker.txt").read_bytes().decode("ascii").splitlines(keepends=True):
            require(len(row) <= 127 and re.fullmatch(r"[0-9]+ [0-9]+ [\w.]+\n", row),
                    "picker row format")
            low, high, package = row.split()
            require(last < int(low) <= int(high) < 450, "picker row geometry")
            last = int(high)
            require(re.fullmatch(r"[A-Za-z]\w*(?:\.[A-Za-z]\w*)+", package, re.ASCII)
                    and package not in packages, "picker package name")
            packages[package] = bundle / "apps" / package
        require(name in packages and 2 <= len(packages) <= 7, "picker entries")
    else:
        require(not (staging.parent / "picker.txt").exists(), "stale picker")
    require({p.name for p in staging.iterdir()} == packages.keys(), "stale package")
    if not selected:
        require((pkg / "pages/index/index.js").stat().st_size, "empty index.js")
        require(b"protobuf=false" in rom, "missing JS application metadata")
    for package, root in packages.items():
        require(json.loads((root / "manifest.json").read_text())["package"] == package
                and (root / "app.js").stat().st_size, f"invalid {package}")
        for asset in root.rglob("*"):
            if not asset.is_file():
                continue
            target = staging / package / asset.relative_to(root)
            source = asset.read_bytes()
            require(source == target.read_bytes() and source in rom,
                    f"missing or stale {asset}")
    font = (staging.parent / "font/MiSans-Regular.ttf" if epd else
            board.parents[3] / "openvela/boards/vela/resource/font/MiSans-Regular.ttf")
    ttf = font.read_bytes()
    require(ttf.startswith(b"\x00\x01\x00\x00") and ttf in rom,
            "MiSans-Regular.ttf")
    print(f"PASS  QuickApp / QuickJS / LVGL / ROMFS ({len(rom)} bytes)")


if __name__ == "__main__":
    try:
        check(Path(sys.argv[1]))
    except (OSError, ValueError, KeyError, zlib.error) as exc:
        raise SystemExit(f"QuickApp check failed: {exc}") from exc
