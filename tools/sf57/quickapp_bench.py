# SPDX-License-Identifier: Apache-2.0
"""Run the LCD QuickApp benchmark and validate the raw on-board observations."""
import contextlib
import io
import json
import math
import re
import time
from pathlib import Path
from statistics import median


def require(ok, why):
    if not ok:
        raise SystemExit("FAIL  QuickApp benchmark " + why)


def validate(data):
    require(data["version"] == 2 and data["clock"] == "monotonic-us" and
            data["runs"] == 20 and data["fields"] ==
            ["us", "js", "draw", "lcd", "px", "tiles", "frames", "gpu", "direct"],
            "未知采样格式")
    api = {r["name"]: r for r in data["api"]}
    require(len(api) == len(data["api"]) == 33, "API 用例缺失或重复")
    skipped = {"brightness.setValue", "prompt.showToast", "record.start", "audio.play"}
    for name, r in api.items():
        expected = "skip" if name in skipped else "missing" if name == "battery.getStatus" else "ok"
        # An implemented battery status API is also a compatible result.
        if name == "battery.getStatus" and r["state"] == "ok":
            expected = "ok"
        require(r["state"] == expected, f"{name} {r['state']} {r['detail']}")
        if expected == "ok":
            require(r["n"] in (1, 5, 21) and 0 <= r["us"] <= r["p95"], name)
        else:
            require(r["n"] == 0 and r["us"] is None and r["p95"] is None, name)
    require(api["fetch.fetch"]["n"] == 5, "本地 HTTP 样本不足")
    print("API", {s: sum(r["state"] == s for r in api.values())
                  for s in ("ok", "missing", "skip", "fail")})
    rows = data["controls"]
    require([r["name"] for r in rows] ==
            ["text", "div", "progress", "slider", "switch", "button", "qrcode", "rebuild", "reuse"],
            "控件用例不完整")
    print("控件             P50 μs   P95 μs   JS μs   绘制 μs   LCD μs    像素")
    for row in rows:
        name = row["name"]
        samples = row["samples"]
        require(row["state"] == "ok" and len(samples) == row["n"] == data["runs"],
                f"{name} {row.get('detail', '')}")
        require(len(set(row["states"])) == len(row["states"]) == 2, f"{name} 画面无变化")
        for us, js, draw, lcd, px, tiles, frames, jobs, direct in samples:
            require(0 <= js <= us and draw > 0 and lcd > 0 and px > 0 and frames > 0 and
                    tiles >= direct >= 0 and tiles > 0 and jobs >= 0, f"{name} 刷新数据异常")
        for i, key in enumerate(("us", "js", "draw", "lcd", "px")):
            require(row[key] == math.floor(median(s[i] for s in samples) + 0.5), f"{name} {key}")
        require(row["p95"] == sorted(s[0] for s in samples)[18], f"{name} P95")
        print(f"{name:14} " + " ".join(f"{row[k]:8}" for k in ("us", "p95", "js", "draw", "lcd", "px")))
    a, b = rows[-2:]
    require(a["states"] == b["states"], "两种更新策略输出不一致")
    print(f"同画面局部更新 P50 {(b['us'] / a['us'] - 1):+.1%}，"
          f"提交像素 {(b['px'] / a['px'] - 1):+.1%}")


def run(uart, command, display_state, binary):
    def tap(x, y):
        return command(uart, f"inputtest tap {x} {y}", "tap: pressed=1 released=1 keys=0",
                       "inputtest: PASS tap")

    # The quickapp test has just rebooted. This property is RAM-only and
    # cannot accidentally refer to a report saved during a previous boot.
    tap(195, 370)
    deadline = time.monotonic() + 65
    while time.monotonic() < deadline:
        time.sleep(1)
        text = uart.read_all().decode(errors="replace")
        require("dump_assert_info" not in text, "vapp 异常退出")
        if "sf57bench,value=DONE" in text or "sf57bench,value=FAIL" in text:
            break
        if "sf57bench,value=DRAW" in text:
            print("正在测试控件")
        # Polling is also supported on builds without Feature log output.
        if not text and deadline - time.monotonic() < 35:
            state = command(uart, "getprop persist.global.sf57bench")
            if re.search(r"^(DONE|FAIL.*)$", state, re.M):
                break
    command(uart, "getprop persist.global.sf57bench", "^DONE$")
    with contextlib.redirect_stdout(io.StringIO()):
        text = command(uart, "cat /data/quickapp/files/com.example.sf57.bench/latest.json")
    require('{"version":' in text, "未收到 JSON 报告")
    data, _ = json.JSONDecoder().raw_decode(text[text.index('{"version":'):])
    dest = Path(binary).resolve().parents[1] / "quickapp-bench.json"
    dest.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print("本轮报告", dest)
    validate(data)
    files = command(uart, "ls /data/quickapp/files/com.example.sf57.bench")
    require("sf57-bench.txt" not in files, "临时文件残留")
    home, jobs = display_state()
    tap(195, 80)
    api, second = display_state()
    tap(310, 80)
    gallery, third = display_state()
    require(len({home, api, gallery}) == 3 and jobs < second < third, "页面切换未生效")
    for x, y in ((300, 148), (125, 260), (125, 316)):
        tap(x, y)
    # Verify JS event payloads as well as the native control redraws.
    command(uart, "getprop persist.global.sf57bench", r"^TAP 0 (1\d|2\d) 1$")
    changed, last = display_state()
    require(changed != gallery and last > third, "交互页未更新")
    tap(76, 80)
    restored, _ = display_state()
    require(restored == home, "未返回总览")
    print("PASS  兼容性、控件刷新、双状态画面校验与交互回归")
