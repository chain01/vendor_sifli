# SF57 性能实验室

[com.example.sf57.bench](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp/com.example.sf57.bench/pages/index/index.js) 是 SF32LB57 LCD 390 × 450 的独立快应用。运行时来自现有 QuickApp、QuickJS、LVGL 和 EPIC 配置。应用内所有时间和结果由当前设备生成。

## 使用

1. 点击 **总览 → 开始测试**。一次约 25 秒。期间避免手动触摸。结束后显示通过、失败、缺失和跳过数量，按钮变成“再次测试”。
2. 点击 **API** 翻页查看每个方法的状态、样本数、中位数和 P95。读取硬件信息会校验实际值。检测不到模块或方法显示缺失，异常、超时、实际值不符显示失败。会改变亮度、弹出提示、开麦或发声的用例跳过。
3. 点击 **控件**。第 1 页可以拨动开关、拖动滑块和点击计数按钮。第 2 页显示二维码。第 3–4 页对比控件更新至 LCD 传输完成的时延。第 5–6 页显示 JS、LVGL、LCD 及提交像素数。支持前后循环翻页。
4. 最近一轮报告保存在 `internal://files/latest.json`，对应 `/data/quickapp/files/com.example.sf57.bench/latest.json`。新的测量会覆盖这份报告。启动时尝试读回，无报告时等待首次点击。写报告失败时保留本轮屏幕结果。

## 构建和复测

沿用[快应用构建环境](SF57_QUICKAPP.md)。从含有 `build.sh` 的源码根目录执行。需要新的 TCP 回调配置，如复用旧构建目录时提示配置过期，请先备份并移走旧的 `cmake_out/sf57-quickapp` 后再构建。确认目标串口，烧录会替换启动镜像。

```sh
sf57=vendor/sifli/tools/sf57/sf57
board=vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi
export PORT=/dev/ttyACM0  # 换成 LCD 调试串口
SF57_QUICKAPP_DIR="$PWD/$board/quickapp/com.example.sf57.bench" "$sf57" build quickapp
"$sf57" verify quickapp
"$sf57" backup quickapp
"$sf57" flash quickapp
"$sf57" test quickapp
```

测试会重启并注入点击。主机读取 JSON，复算每行的 P50、P95，核对两个状态的画面指纹及面板采样，实际操作开关、滑块和按钮并检查 JS 事件返回值。结果写到 `cmake_out/sf57-quickapp/quickapp-bench.json`。可用 `node vendor/sifli/tools/sf57/tests/sf57_qa_bench.mjs` 单独测试成功、错误、超时和清理条件。重新执行不带 `SF57_QUICKAPP_DIR` 的构建即可切回原计数器。

## 如何解读

- **API**。计时从发起调用到同步返回或异步成功回调。读操作执行 5 或 21 次，写入或删除只执行 1 次，避免反复擦写。单次结果不计算尾延迟。HTTP 校验本机 `127.0.0.1:18080/sf57` 的状态码与正文。本应用不连外网。测试键和临时文本均只写入本包，测试后删除，保留本包目录、数据库和最近一次报告。
- **控件**。七种基础场景为 text、div、progress、slider、switch、input/button、qrcode。另有整卡重建和局部更新两种复合场景。所有场景先预热 2 次，再测量 20 次，交替显示两种状态。每次待画面稳定后，在计时窗口外读取 320 × 150 的 RGB565 影子帧区域，逐像素计算指纹。两种状态必须可区分，且各自重复出现时都需匹配。对比卡片的两组指纹也必须分别一致。独立的 CO5300 RAMRD 90 点采样用于整页交互验证。
- **原始数据**。每个控件的 `samples` 用 `fields` 给出的顺序保存。所有耗时均为微秒。中位数对偶数样本取中间两项平均并四舍五入，P95 取最近秩。5 个样本的 P95 等于其中最大值。
- **误差来源**。测量包含当前构建的 Feature 日志、JS 桥接和调度。相邻两次读时钟的中位差写在 `overhead`，不做扣减。绘制与传输有重叠，各列不能相加。此演示测量离散更新，不代表持续动画帧率，也没有计入物理手指、触控扫描、面板扫描发光的时间。
- **优化范围**。两张卡片都使用相同的固定布局和相同字号。基线用两个条件分支重建整卡，优化版保留卡片与静态文字，只有固定宽高的百分比文本发生变化。优化比例描述此处的组件写法，不能套用到所有框架控件。

| JSON 字段 | 测量范围 |
| --- | --- |
| `us` | JS 开始赋值至最后一个 LCDC 分块完成 |
| `js` | 响应式属性赋值返回，包括读取时钟的桥接成本 |
| `draw` | LVGL RENDER_START 至 RENDER_READY，可能包含等待 DMA 的时间，不包含之前的布局 |
| `lcd` | 本次各次阻塞式 LCDC blit 的累计时长 |
| `px`、`tiles`、`frames` | 提交像素、传输块和渲染次数 |
| `gpu`、`direct` | EPIC 作业数、源地址位于 SRAM 的传输块数 |

[计时探针](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp_features/bench_probe.c)和 `system.bench` 在本演示及包含本演示的 LCD 开机菜单固件中链接。LCD 快应用配置允许按需分配 TCP 连接和设备接口回调，限制总连接数为 32。首次加入按键组的控件暂缓自动聚焦，避免滑块构造期间提前触发布局。按键导航仍保留。滑块的 change 事件读取 `e.progress`。
