"""Check SF32LB57-LCD and DevKit-EPD firmware over NSH."""
import os
import re
import sys
import time
from pathlib import Path


def require_port():
    port = os.environ.get("PORT", "").strip()
    if not port:
        raise SystemExit("请用 PORT 显式指定目标板的调试串口")
    if not Path(port).is_char_device():
        raise SystemExit(f"串口不存在 {port}")
    return port


def redact(text):
    return re.sub(r"(?i)\b(?:[a-f0-9]{2}:){5}[a-f0-9]{2}\b", "<mac>", text)


def command(uart, line, *expected, timeout=15):
    # An unpaced USB packet can overrun the console RX FIFO at 1 Mbaud.
    for byte in (line + "\r").encode("ascii"):
        uart.write(bytes([byte]))
        time.sleep(0.02)
    data = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data.extend(uart.read(4096))
        if b"nsh> " in data:
            break
    response = data.decode(errors="replace").replace("\r", "").replace("\033[K", "")
    if line == "wifictl scan":
        print("\n".join(re.findall(r"^Found \d+ access points$|^Wi-Fi scan failed .*",
                                   response, re.MULTILINE)))
    else:
        print(redact(re.sub(r"(?m)^AP ssid=.*$", "<access point>", response)), end="")
    if "nsh> " not in response:
        raise SystemExit(f"FAIL  等待 NSH 超时 {line!r}")
    for pattern in expected:
        if not re.search(pattern, response, re.MULTILINE):
            raise SystemExit(f"FAIL  {line} 缺少预期输出 {pattern}")
    return response


def identify(uart, image, board="sf32lb57-lcd_n16r16_qspi"):
    time.sleep(1.2)
    print(redact(uart.read_all().decode(errors="replace").replace("\r", "")), end="")
    command(uart, "")
    version = command(uart, "uname -a")
    match = re.search(rf"NuttX[ \t]+\S+[ \t]+(.+?) arm {re.escape(board)}\b", version)
    if not match or match[1].encode() not in image:
        raise SystemExit("FAIL  当前板型或运行版本与本地 hcpu.bin 不匹配")


def boot(uart, image):
    command(uart, "reboot", "openvela SF57 stage2 / NOR XIP",
            r"PSRAM .*status 0", "CO5300: RDDID=331100")
    identify(uart, image)
    tasks = command(uart, "ps", "lvgldemo (widgets|benchmark)")
    command(uart, "lcdtest status", "390x450", r"power=1 brightness=[1-9]\d*",
            r"panel RDDID=331100", r"recoveries=\d+ failed=0",
            "lcdtest status PASS")
    return "lvgldemo widgets" in tasks


def input_status(uart, widgets):
    """Inspect both ends without consuming any hardware events."""
    return command(uart, "inputtest status",
                   r"touch: online=1 id=0x6456 irq=1 .*frames=[1-9]\d* .*dropped=0$",
                   r"adc: PA34 ch=6 samples=[1-9]\d* errors=0 raw=\d+ mv=\d+ key=[0-3]",
                   r"lvgl: pointer=1 keypad=1 objects=" + (r"[1-9]\d*" if widgets else r"\d+"))


def input_check(uart, widgets):
    command(uart, "inputtest selftest", "inputtest: PASS decoder and debounce")
    input_status(uart, widgets)
    if not widgets:
        print("\nSKIP  benchmark 模式不回放 Widgets 输入")
        return

    def display_state():
        state = command(uart, "lcdtest status", "lcdtest status PASS",
                        r"RAMRD 90-point signature=[a-f0-9]+")
        gpu = command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
        return re.search(r"signature=([a-f0-9]+)", state)[1], int(re.search(r"irqs=(\d+)", gpu)[1])

    before, irq = display_state()
    command(uart, "inputtest replay", r"replay: pressed=1 released=1 keys=6 focus=[1-9]\d*",
            "inputtest: PASS synthetic NuttX -> LVGL")
    after, irq_after = display_state()
    if before == after or irq_after <= irq:
        raise SystemExit("FAIL  输入回放后未检测到屏幕内容变化或 EPIC 活动")
    print("\nPASS  合成触摸和按键经过 NuttX 与 LVGL，EPIC 和屏幕回读已更新")


def observe_input(uart, widgets, seconds):
    """Keep one port open across the observation to avoid RTS power cycles."""
    start = time.monotonic()
    previous = None
    while time.monotonic() - start < seconds:
        time.sleep(min(5, max(0, seconds - (time.monotonic() - start))))
        status = input_status(uart, widgets)
        counts = tuple(int(re.search(field + r"=(\d+)", status)[1])
                       for field in ("frames", "samples"))
        if previous and any(a >= b for a, b in zip(previous, counts)):
            raise SystemExit("FAIL  采样未推进或板卡发生复位")
        previous = counts
    command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
    command(uart, "lcdtest status", "lcdtest status PASS")
    print(f"\nPASS  持续采样 {seconds} 秒，实体操作请核对 point 和 KEY 计数")


def soc_check(uart, status_cmd):
    """The optional part arms real timers. Never overwrite a live alarm."""
    extended = os.environ.get("SF57_SOC_TEST", "0")
    if extended not in {"0", "1"}:
        raise SystemExit("SF57_SOC_TEST 只接受 0 或 1")
    command(uart, "ls /dev", *[rf"^ +{dev}$" for dev in
                              ("adc0", "rtc0", "watchdog0", "watchdog1")])
    command(uart, "ls /dev/uorb", r"^ +sensor_temp0$")
    command(uart, "socctl reason", "reset cause=", "socctl reason PASS ret=0")
    key = r"adc: PA34 ch=6 samples=(\d+) errors=0 "
    before = re.search(key, command(uart, status_cmd, key))
    count = 100 if extended == "1" else 10
    data = command(uart, f"socctl adc {count}",
                   rf"scans={count} mask=0x840$", "socctl adc PASS ret=0")
    for ch in (6, 11):
        raw = re.findall(rf"^ADC ch={ch} raw=(\d+) mv=\d+ cal=(?:nominal|factory)$",
                         data, re.MULTILINE)
        if len(raw) != 2 or any(int(x) > 4095 for x in raw):
            raise SystemExit(f"FAIL  ADC CH{ch} 数据异常")
    if extended == "1":
        command(uart, "socctl alarm", "RTC cancel .*active=0", "RTC relative .*active=0",
                "RTC absolute .*active=0", "socctl alarm PASS ret=0", timeout=18)
        for dev in ("wdt1", "iwdt"):
            command(uart, f"socctl {dev}", "stopped=0", f"socctl {dev} PASS ret=0")
    after = re.search(key, command(uart, status_cmd, key))
    if int(after[1]) <= int(before[1]):
        raise SystemExit("FAIL  GPADC 检测期间按键采样未推进")
    temperature = os.environ.get("SF57_TSEN_TEST", "0")
    if temperature not in {"0", "1"}:
        raise SystemExit("SF57_TSEN_TEST 只接受 0 或 1")
    if temperature == "1":
        command(uart, "socctl sample 10", r"TSEN die_mC=-?\d+$", "socctl sample PASS ret=0")
        command(uart, "socctl blocking", "socctl blocking PASS ret=0")
    else:
        print("SKIP  TSEN 实际测温待验证，SF57_TSEN_TEST=1 要求转换成功")


def extension_check(uart, *, lcd):
    """Run on an idle board. Only enable external test pins by explicit opt-in."""
    extended = os.environ.get("SF57_EXT_TEST", "0")
    wired = os.environ.get("SF57_J3_TEST", "0")
    if {extended, wired} - {"0", "1"}:
        raise SystemExit("SF57_EXT_TEST 和 SF57_J3_TEST 只接受 0 或 1")
    if wired == "1" and not lcd:
        raise SystemExit("J3 跳线测试仅用于 LCD phase2")
    if extended == "1":
        devices = [rf"^ +{prefix}{i}$" for prefix, count in
                   (("timer", 6), ("pwm", 8), ("cap", 4), ("qe", 4))
                   for i in range(count)]
        if lcd:
            devices.append(r"^ +spi2$")
        command(uart, "ls /dev", *devices)
        for test in ("hash", "crc", "jpeg", "ezip", "lz4", "ezip"):
            command(uart, "accelctl " + test, f"accelctl {test} PASS ret=0")
        command(uart, "timerctl selftest", "timerctl PASS timer=0 pwm=0 itr=0 encoder=0")
        command(uart, "busctl i2c 100", "busctl i2c PASS ret=0")
        command(uart, "busctl status", "busctl status PASS ret=0")
        command(uart, "acpuctl test", "echo=32/32", "CRC32=cbf43926",
                "timeout reset complete", "echo=4/4", "ACPU RPMsg test PASS", "ACPU stopped")
        command(uart, "acpuctl bench 500", "bytes=4 frames=500", "bytes=320 frames=500",
                "crc=62dc318a hcpu_crc=62dc318a", "ACPU RPMsg bench PASS", "ACPU stopped")
    if wired == "1":
        # Power down first. J3 31-32, 33-36, 37-40. No DPI panel or other devices.
        for speed in (1, 6, 12):
            command(uart, f"busctl spi2-wire {speed}", f"hz={speed}000000",
                    "cases=24 pio_words=56 dma_words=1320 chunks=20", "busctl spi2-wire PASS")
        for test in ("wire", "quad"):
            command(uart, f"timerctl {test}", f"timerctl {test} PASS ret=0")


def quickapp_perf(uart):
    """Run on the idle counter, immediately after the reboot."""
    from statistics import median

    output = command(uart, "inputtest perf", "inputtest: PASS perf", timeout=30)
    start = re.search(r"display: last_ms=(\d+) updates=(\d+) pixels=(\d+)", output)
    samples = [tuple(map(int, row)) for row in re.findall(
        r"sample=(\d+) input_ms=(\d+) total_ms=(\d+) updates=(\d+) pixels=(\d+) sram=(\d+)",
        output)]
    if not start or [row[0] for row in samples] != list(range(1, 25)):
        raise SystemExit("FAIL  快应用性能样本不完整")
    if not all(0 <= row[1] <= row[2] < 350 and row[3] > 0 and row[4] == 390 * 450
               for row in samples):
        raise SystemExit("FAIL  计数器未完成预期的整屏刷新")
    tiles = sum(row[3] for row in samples)
    direct = sum(row[5] for row in samples)
    if direct != tiles:
        raise SystemExit(f"FAIL  计数器整屏刷新只有 {direct}/{tiles} 块从 SRAM 直传")
    inputs = sorted(row[1] for row in samples)
    elapsed = sorted(row[2] for row in samples)
    print(f"\nPASS  首页最后一次传输完成 {start[1]} ms，SRAM 直传 {direct}/{tiles} 块，"
          f"24 次合成释放到 LVGL 处理的 P95 为 {inputs[22]} ms，"
          f"释放至 LCD 写完中位数 {median(elapsed):g} ms，"
          f"P95 {elapsed[22]} ms，最大 {elapsed[-1]} ms")


def quickapp_probe_result(uart):
    """A JS callback writes to RAM-backed KVDB after all assertions pass."""
    for _ in range(8):
        response = command(uart, "getprop persist.global.sf57qa")
        result = re.search(r"^(SAVED|RESTORED|FAIL .+)$", response, re.M)
        if result:
            if result[1].startswith("FAIL"):
                raise SystemExit(result[1])
            return result[1]
        time.sleep(0.5)
    raise SystemExit("FAIL  JS 接口自测超时")


def media_check(uart, epd):
    """Exercise the bundled JS package. Recording and network join are opt-in."""
    tap = "epdinput" if epd else "inputtest"
    command(uart, "getprop persist.global.sf57net", r"^PASS LOCAL 200 7B$")
    command(uart, "getprop persist.global.sf57audio", r"^READY$")
    command(uart, "wifictl status", r"SDIO bus=4-bit clock=(24000000|48000000) Hz VID=c8a1 ")
    command(uart, "wifictl scan", r"^Found \d+ access points$", timeout=35)
    audio_check(uart, os.environ.get("SF57_QA_LOOP") == "1")
    voice = os.environ.get("SF57_AUDIO_TEST") == "1"
    if voice or os.environ.get("SF57_QA_TONE") == "1":
        command(uart, f"{tap} tap 195 90", f"{tap}: PASS tap")
        time.sleep(1.5)
        command(uart, "getprop persist.global.sf57audio", r"^PASS TONE$")
    if voice:
        first = command(uart, f"{tap} tap 195 225", f"{tap}: PASS tap")
        time.sleep(5.5)
        last = command(uart, "getprop persist.global.sf57audio", r"^PASS 2000ms$")
        if not re.search(r"record frames=32000 mic_peak=[1-9]\d* result=0", first + last) or \
                "play frames=32000 mic_peak=0 result=0" not in first + last:
            raise SystemExit("FAIL  录音、播放帧数或麦克风峰值异常")
        for folder, entry in (("/data/quickapp/cache/com.example.sf57.media", "record.wav"),
                              ("/data/.sf57-qa-tmp", "com.example.sf57.media"),
                              ("/data/.sf57-qa-bak", "com.example.sf57.media")):
            listing = command(uart, "ls " + folder, re.escape(folder) + ":")
            if re.search(r"^\s+" + re.escape(entry) + r"$", listing, re.M):
                raise SystemExit("FAIL  自测录音未清理")
        print("PASS  JS 录音及回放各 32,000 帧，测试文件已删除")
    ssid = os.environ.get("SF57_QA_WIFI_SSID")
    if ssid:
        from quickapp_net import wifi_check
        wifi_check(uart, ssid, command, tap)


def quickapp_check(uart, image, epd=False, binary=None):
    match = re.search(rb'vapp "hap://app/([\w.]+)" &', image)
    if not match:
        raise SystemExit("FAIL  镜像中缺少 QuickApp 启动命令")
    package = match[1].decode("ascii")

    if epd:
        time.sleep(2)
        identify(uart, image, "sf32lb57-epd-gyd7n6")
        command(uart, "ps", rf"vapp hap://app/{re.escape(package)}\s*$")
        command(uart, "mount", "/data type littlefs", "/etc type romfs")
        command(uart, "epdctl probe", "E0470A03 684x1216 /dev/fb0 Y8 mono VCOM=-1500mV ",
                r"pmic=0x[0-9a-f][56] ", r"errors=0 last=0$")
        command(uart, "epdinput status", r"touch: online=1 id=0x54 irq=1 .*dropped=0$")
        if os.environ.get("SF57_EPD_REFRESH") == "1":
            command(uart, "epdinput refresh", "epdinput: PASS refresh", timeout=30)
            command(uart, "epdctl status", "known=1", "errors=0 last=0")
        if package == "com.example.sf57.media":
            media_check(uart, True)
        command(uart, "free")
        print(f"\nPASS  SF32LB57 EPD QuickApp {package}")
        return

    def restart():
        command(uart, "reboot", "openvela SF57 stage2 / NOR XIP",
                r"PSRAM .*status 0", "CO5300: RDDID=331100")
        time.sleep(1)
        identify(uart, image)

    identify(uart, image)
    if package == "com.example.sf57.check":
        # Opening a serial adapter can cause an extra reset. Never reset
        # while the package is still writing its own database.
        if quickapp_probe_result(uart) == "RESTORED":
            restart()
            if quickapp_probe_result(uart) != "SAVED":
                raise SystemExit("FAIL  自测键写入失败")
        restart()
        if quickapp_probe_result(uart) != "RESTORED":
            raise SystemExit("FAIL  重启后未读回并删除自测键")
    else:
        restart()
    if b"SF57PICK ready " in image:
        rows = command(uart, "cat /etc/data/picker.txt")
        row = re.search(rf"^(\d+) (\d+) {re.escape(package)}$", rows, re.M)
        if not row:
            raise SystemExit("FAIL  启动菜单缺少默认应用")
        y = (int(row[1]) + int(row[2])) // 2
        command(uart, f"inputtest tap 195 {y}", "SF57PICK launch hap://app/" + re.escape(package))
        time.sleep(2)
        command(uart, "")
    tasks = command(uart, "ps", rf"vapp hap://app/{re.escape(package)}\s*$", r"lvgl_lcd\b")
    if "lvgldemo " in tasks:
        raise SystemExit("FAIL  同时启动多个 LVGL 应用")
    command(uart, "mount", "/data type littlefs", "/etc type romfs")
    command(uart, "getprop ro.product.device.screenshape", r"\brect\b")
    command(uart, "ls /etc/data/font", "MiSans-Regular.ttf")
    command(uart, "ls /etc/data/app/" + package, "manifest.json", "app.js")
    input_status(uart, False)

    def display_state():
        state = command(uart, "lcdtest status", "390x450", r"power=1 brightness=[1-9]\d*",
                        "panel RDDID=331100", "recoveries=0 failed=0",
                        r"signature=[a-f0-9]+ nonzero=[1-9]\d*/90", "lcdtest status PASS")
        gpu = command(uart, "epictl status", r"EPIC mode=all .*faults=0$",
                      r"direct=\d+ staged=\d+")
        jobs = re.search(r"direct=(\d+) staged=(\d+)", gpu)
        return re.search(r"signature=([a-f0-9]+)", state)[1], int(jobs[1]) + int(jobs[2])

    before, jobs = display_state()
    if package == "com.example.sf57":
        if os.environ.get("SF57_QA_PERF") == "1":
            quickapp_perf(uart)
            input_status(uart, False)
            before, jobs = display_state()
        for count in (1, 2):
            command(uart, "inputtest tap", "tap: pressed=1 released=1 keys=0",
                    "inputtest: PASS tap")
            after, next_jobs = display_state()
            if before == after or next_jobs <= jobs:
                raise SystemExit(f"FAIL  第 {count} 次点击后未同时检测到屏幕与 EPIC 更新")
            before, jobs = after, next_jobs
        print("\nPASS  QuickApp 计数器连续两次合成点击后均有 EPIC 绘制和面板内容变化")
    elif package == "com.example.sf57.bench":
        import quickapp_bench
        quickapp_bench.run(uart, command, display_state, binary)
        input_status(uart, False)
    elif package == "com.example.sf57.media":
        media_check(uart, False)
        display_state()
    elif package == "com.example.sf57.check":
        command(uart, "lcdtest status", "brightness=255", "RDBRIGHT=ff")
        print("\nPASS  设备信息、地区、亮度设置和恢复、中文文件、包内资源、跨重启键值读写")
    else:
        print("\nSKIP  自定义应用仅检查启动与显示，跳过计数器点击")
    command(uart, "free")
    print(f"\nPASS  SF32LB57 LCD QuickApp {package}")


def phase2_check(uart, image, seconds):
    """No software reset. Only write on an explicit request with J6 unmounted."""
    writing = os.environ.get("SF57_TF_WRITE_TEST", "0")
    if writing not in {"0", "1"}:
        raise SystemExit("SF57_TF_WRITE_TEST 只接受 0 或 1")
    time.sleep(2)
    identify(uart, image)
    soc_check(uart, "inputtest status")
    extension_check(uart, lcd=True)
    command(uart, "help", r"\btfctl\b", r"\badbd\b", r"\bwifictl\b")
    command(uart, "lcdtest status", "panel RDDID=331100", "lcdtest status PASS")
    command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
    command(uart, "inputtest selftest", "inputtest: PASS decoder and debounce")
    command(uart, "wifictl status", r"SDIO bus=4-bit clock=48000000 Hz")
    command(uart, "wifictl scan", r"^Found [1-9]\d* access points$", timeout=35)
    status = command(uart, "tfctl status", r"TF J6: ready=1 present=[01] probing=0 ")
    if "present=0" in status and writing == "0":
        print("\nSKIP  J6 空槽，未验证卡读写")
    elif not re.search(r"SDMMC1: 1-bit /dev/mmcsd0 sectors=[1-9]\d* size=512 writable=[01]", status):
        raise SystemExit("FAIL  未识别到 512 字节扇区的 TF 卡")
    else:
        # The firmware handles at most one idle-slot rescan on a failed
        # initial read. Check capacity again without another host retry.
        before = re.search(r"(sectors=\d+ size=\d+ writable=\d+)", status)[1]
        command(uart, "tfctl probe", "TF sector 0 read PASS bytes=512")
        command(uart, "tfctl status", re.escape(before),
                r"TF DMA clock=24000000 max_blocks=32 .*errors=0$")
        if "/mnt/tf " not in command(uart, "mount"):
            command(uart, "tfctl compare", "TF compare PASS 2/32/33 sectors")
            command(uart, "tfctl status", r"TF DMA .*reads=[1-9]\d* .*errors=0$")
        if writing == "1":
            if "writable=1" not in status or "/mnt/tf " in command(uart, "mount"):
                raise SystemExit("FAIL  TF 卡只读或已挂载，跳过写入")
            command(uart, "tfctl check", "TF PASS bytes=8193 fsync remount readback cleanup",
                    timeout=45)
        else:
            print("\nPASS  J6 已读取首扇区，默认跳过写入")
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            time.sleep(max(0, min(8, deadline - time.monotonic())))
            command(uart, "tfctl probe", "TF sector 0 read PASS bytes=512")
            input_status(uart, True)
    input_status(uart, True)
    print("\nPASS  phase2 实板检查，ADB 主机通信和网络连接需单独验证")


def audio_check(uart, loop):
    """Query both lower halves. The optional two-second test saves no PCM."""
    command(uart, "audioctl status",
            r"^/dev/audio/pcm0 type=0x02 channels=1 formats=0x0020 buffers=6x1024$",
            r"^/dev/audio/pcm1 type=0x01 channels=2 formats=0x0020 buffers=6x1024$")
    if not loop:
        print("\nSKIP  只查询音频设备，未开麦或发声")
        return

    reply = command(uart, "audioctl loop",
                    r"16000 Hz S16_LE tx=32000 rx=32000 frames elapsed=\d+ ms")
    command(uart, "echo $?", r"^0$")
    for ch in ("L", "R"):
        measurements = re.findall(
            rf"^(before|during|after) {ch} samples=(\d+) peak=(\d+) "
            r"rms=\d+ nonzero=(\d+) amp1k=(\d+)$", reply, re.M)
        if [(p, int(n)) for p, n, *_ in measurements] != [
                ("before", 8000), ("during", 12000), ("after", 4000)]:
            raise SystemExit(f"FAIL  {ch} 声道的采样窗口不完整")
        before, during, after = (int(row[4]) for row in measurements)
        if during < max(32, 4 * max(before, after)) or int(measurements[1][3]) == 0:
            raise SystemExit(f"FAIL  {ch} 声道缺少明显的 1 kHz 测试音，请检查扬声器和环境噪声")
    print("\nPASS  双麦接收到扬声器的 1 kHz 测试音")


def epd_check(uart, image, seconds):
    """Default to low-voltage probes and read-only TF checks."""
    writing = os.environ.get("SF57_TF_WRITE_TEST", "0")
    if writing not in {"0", "1"}:
        raise SystemExit("SF57_TF_WRITE_TEST 只接受 0 或 1")
    refresh = os.environ.get("SF57_EPD_REFRESH", "0")
    if refresh not in {"0", "1"}:
        raise SystemExit("SF57_EPD_REFRESH 只接受 0 或 1")
    audio = os.environ.get("SF57_AUDIO_TEST", "0")
    if audio not in {"0", "1"}:
        raise SystemExit("SF57_AUDIO_TEST 只接受 0 或 1")
    time.sleep(2)
    identify(uart, image, "sf32lb57-epd-gyd7n6")
    soc_check(uart, "epdinput status")
    extension_check(uart, lcd=False)
    command(uart, "ls /dev", *[rf"^ +{dev}$" for dev in ("fb0", "input0", "kbd0")])
    command(uart, "help", r"\bepdctl\b", r"\bepdinput\b", r"\btfctl\b", r"\bwifictl\b",
            r"\baudioctl\b")
    audio_check(uart, audio == "1")
    command(uart, "epdctl probe", r"E0470A03 684x1216 /dev/fb0 Y8 mono VCOM=-1500mV ",
            r"pmic=0x[0-9a-f][56] ", r"errors=0 last=0$")
    command(uart, "epdinput probe", r"I2C2 addr=0x38 id=0x54 mode=1 ret=0$")

    def inputs():
        return command(uart, "epdinput status", r"touch: online=1 id=0x54 irq=1 .*frames=[1-9]\d* "
                       r"errors=0 invalid=0 last=0 .*dropped=0$",
                       r"adc: PA34 ch=6 samples=[1-9]\d* errors=0 ")

    inputs()
    command(uart, "wifictl status", r"SDIO bus=4-bit clock=(24000000|48000000) Hz VID=c8a1 ")
    command(uart, "wifictl scan", r"^Found \d+ access points$", timeout=35)
    status = command(uart, "tfctl status", r"TF J1: ready=1 present=[01] probing=0 ")
    if "present=1" in status:
        card = re.search(r"SDMMC2: 4-bit /dev/mmcsd0 sectors=[1-9]\d* size=512 writable=[01]", status)
        if not card:
            raise SystemExit("FAIL  EPD J1 未协商到四线 TF 卡")
        command(uart, "tfctl probe", "TF sector 0 read PASS bytes=512")
        status = command(uart, "tfctl status", re.escape(card[0]),
                         r"TF DMA clock=(24000000|48000000) max_blocks=(32|64) .*errors=0$")
        limit = int(re.search(r"max_blocks=(32|64)", status)[1])
        mounted = "/mnt/tf " in command(uart, "mount")
        if not mounted:
            command(uart, "tfctl compare", f"TF compare PASS 2/{limit}/{limit+1} sectors")
            command(uart, "tfctl status", r"TF DMA .*reads=[1-9]\d* .*errors=0$")
        if writing == "1":
            if "writable=1" not in status or mounted:
                raise SystemExit("FAIL  TF 卡只读或已挂载，跳过写入")
            command(uart, "tfctl check", "TF PASS bytes=8193 fsync remount readback cleanup",
                    timeout=45)
            command(uart, "tfctl status", re.escape(card[0]), r"TF DMA .*errors=0$")
    elif writing == "1":
        raise SystemExit("FAIL  J1 空槽，无法测试写入")
    else:
        print("\nSKIP  J1 空槽，未验证 TF 读取")

    if refresh == "1":
        frames = None
        for name in ("white", "checker", "demo"):
            result = command(uart, "epdctl " + name, r"known=1 .*errors=0 last=0$", timeout=30)
            count = int(re.search(r"frames=(\d+)", result)[1])
            if frames is not None and count <= frames:
                raise SystemExit("FAIL  刷屏后 LCDC 帧计数未增加")
            frames = count
            if name == "checker":
                time.sleep(2)
        repeat = command(uart, "epdctl demo", r"known=1 .*errors=0 last=0$", timeout=30)
        if int(re.search(r"frames=(\d+)", repeat)[1]) != frames:
            raise SystemExit("FAIL  重复提交相同图像仍有刷屏")
        print("\nPASS  LCDC 波形输出完成，白屏、棋盘格和封面需目视确认")
    else:
        print("\nSKIP  未启用面板高压和刷屏")
    inputs()
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        time.sleep(max(0, min(5, deadline - time.monotonic())))
        inputs()
    print("\nPASS  EPD 板型、PMIC、触控、按键采样和 Wi-Fi 扫描")


def main(binary, profile="epic"):
    port = require_port()
    import serial
    seconds = int(os.environ.get("SF57_INPUT_WATCH", "0"))
    if seconds < 0:
        raise SystemExit("SF57_INPUT_WATCH 必须是非负秒数")
    image = Path(binary).read_bytes()
    uart = serial.Serial(None, 1000000, timeout=0.1, write_timeout=2, exclusive=True)
    uart.port = port
    uart.dtr = uart.rts = False
    with uart:
        if profile == "epd":
            return epd_check(uart, image, seconds)
        if profile in ("quickapp", "epd-quickapp"):
            return quickapp_check(uart, image, profile == "epd-quickapp", binary)
        if profile == "phase2":
            return phase2_check(uart, image, seconds)
        identify(uart, image)
        initial = command(uart, "lcdtest status")
        initial_ok = bool(re.search(r"power=1 brightness=[1-9]\d*", initial)
                          and re.search(r"recoveries=\d+ failed=0", initial)
                          and "panel RDDID=331100" in initial
                          and "lcdtest status PASS" in initial)
        print("\n连接时面板状态", "PASS" if initial_ok else "FAIL")
        widgets = boot(uart, image)
        input_check(uart, widgets)
        command(uart, "mount", "/data type littlefs", "/etc type romfs")
        command(uart, "cpuclk check", "CHECK khz=")
        command(uart, "echo $?", "^0$")
        command(uart, "lcdtest verify", "black/white 75/75 passed",
                "color bits 16/16 passed", "lcdtest verify PASS")
        command(uart, "epictl check", "NOR to SRAM .*exact=1 ret=0",
                "EPIC check dst=0x2", "EPIC check dst=0x6", r"VL transform 18 cases errors=0$",
                r"EPIC check errors=0$")
        command(uart, "epictl panel", r"sw=([a-f0-9]+) epic=\1 mismatches=0/16 jobs=[1-9]\d* restore=0")
        command(uart, "echo $?", "^0$")
        command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
        # Clear the diagnostic patterns and restore the normal boot demo.
        widgets = boot(uart, image)
        input_status(uart, widgets)
        command(uart, "epictl status", r"EPIC mode=all .*faults=0$")
        if seconds:
            observe_input(uart, widgets, seconds)
    print("\nPASS  SF32LB57 EPIC / LCD 复位后绘制与实屏回读")
    if not initial_ok:
        raise SystemExit("FAIL  连接时面板异常，复位后恢复。请保留本次故障记录。")
    print("PASS  SF32LB57 EPIC / LCD")


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in ("epic", "phase2", "quickapp", "epd", "epd-quickapp")):
        raise SystemExit("用法  PORT=… python3 sf57_test.py hcpu.bin [epic|phase2|quickapp|epd|epd-quickapp]")
    main(*sys.argv[1:])
