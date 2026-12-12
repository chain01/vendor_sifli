# SF32LB57 LCD 快应用移植与验证

`quickapp` 面向 SF32LB57-LCD N16R16 QSPI（CO5300，390 × 450），上电运行 `com.example.sf57`。触摸屏幕会增加数字，并在蓝、紫背景间切换。此配置适合验证离线 JS 应用、字体和触控。LCD 和墨水屏综合外设配置分别为 `phase2` 和 `epd`。墨水屏快应用使用独立的 `epd-quickapp` 配置。两种快应用配置都支持 [HTTP、录音和播放](SF57_QUICKAPP_MEDIA.md)。

要在 LCD 上测量接口和控件，请使用[性能实验室](SF57_QUICKAPP_BENCH.md)。

五应用菜单、JS 预编译、页面分段计时和实板数据见[页面性能工具](../tools/sf57/quickapp/README.md)。

## 上游变更

黄山派的快应用提交位于 [dev-ai-contest-2026](https://github.com/open-vela/vendor_sifli/tree/dev-ai-contest-2026)，目标为 SF32LB52。57 的移植保留现有板级驱动、启动链和 NOR 分区。

| 上游变更 | 在 57 上的处理 |
| --- | --- |
| [163dcd1 · 启用运行时和依赖](https://github.com/open-vela/vendor_sifli/commit/163dcd14c81c3a2640a6139370efb689c82ab86d) | 增加独立的 [quickapp 配置](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/quickapp/defconfig)，复用四个同为 Cortex-M33 硬浮点的预编译库 |
| [af6f365 · 将应用和字体打入 ROMFS](https://github.com/open-vela/vendor_sifli/commit/af6f365eaa04a674af0467aa1a803bc4c77691ba) | [构建脚本](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/src/quickapp.cmake)打入指定的解包应用与 MiSans-Regular.ttf，默认应用也能离线构建 |
| [PR 30 · 注册 system.app 和 system.router](https://github.com/open-vela/vendor_sifli/pull/30) | 参考其注册方式，在 57 配置下为缺少 JIDL 源文件的预编译模块补齐声明和注册表条目 |

## 构建与上板

下列命令从完整 openvela 源码根目录运行。先按[环境说明](DEV_SETUP.md)准备 SF57 配套分支、主机依赖和工具链。已配置好的工作区可直接构建。

1. 确认清单项目 `vendor/sifli/boards/sf32lb52/libs` 已同步并拉取 Git LFS 实体。本次使用 `libs_sifli_sf32lb52` 的 `1419c8b3ddf23d3669ce17515d89c184068c0099`。所需字体位于 `vendor/openvela/boards/vela/resource/font/MiSans-Regular.ttf`。
2. 新工作区先应用 [Feature、uv 和 JIDL 配套补丁](../patches/README.md)。[脚本](../tools/sf57/apply-quickapp-patches.sh)逐个检查后才写入，已应用的补丁自动跳过。现有改动冲突时先检查对应仓库的 `git diff`。

```sh
vendor/sifli/tools/sf57/apply-quickapp-patches.sh
```

3. 在 macOS 上另需已有的 Darwin 构建环境。上游 JIDL 可执行文件面向 Linux，脚本会为 macOS 上的 SF57 快应用配置启用源码树里的 Python 生成器。在第一次配置前激活虚拟环境。

```sh
python3 -m venv .venv-sf57-qa
. .venv-sf57-qa/bin/activate
python3 -m pip install kconfiglib pyserial 'ply==3.11' 'Mako==1.4.3' 'jsonpath==0.82.2' 'fonttools>=4.50,<5'
```

4. 确认 `PORT` 指向 LCD 板的调试串口。串口为 1,000,000 8N1。烧录使用 `sftool`，安装步骤见[主机工具](../tools/sf57/README.md)。

```sh
sf57=vendor/sifli/tools/sf57/sf57
"$sf57" build quickapp
"$sf57" verify quickapp
export PORT=/dev/ttyACM0  # 换成实际 LCD 串口
"$sf57" backup quickapp
"$sf57" flash quickapp
"$sf57" test quickapp
```

产物在 `cmake_out/sf57-quickapp/images/`。烧录会替换启动表、二级引导和 HCPU 应用。测试会重启板子，默认计数器会收到两次合成点击。要恢复之前的应用，可在核对镜像后烧回相应配置。请保留原始备份。

## LCD 页面切换

快应用可能先隐藏旧页，在后续刷新时才挂载新页。LCD 适配在 UIKit 处理完 `LV_EVENT_REFR_START` 后检查当前屏幕、额外图层和 LVGL 过渡中的前一屏。没有未隐藏的直属控件且没有前一屏时，暂时清除待刷区域，保留面板上一次画面。布局结束后恢复失效通知，并按正常刷新周期重试。这样保留了框架的刷新回调，也无需额外的全屏缓存。

首个有内容的画面会整屏重绘一次。应用主动显示纯色背景且没有子控件时，最长等待 1500 ms 后允许刷新，直至检测到内容再恢复保护。计时从第一次发现空屏开始，在下一次刷新时判定。只有空容器、透明控件或应用自己绘制的白页会按正常页面处理。此逻辑只在 SF57 LCD 快应用配置启用，不影响墨水屏。

可运行 `python3 vendor/sifli/tools/sf57/tests/sf57_qa_refresh.py` 检查刷新事件、隐藏控件、超时、时钟回绕和显示设备隔离。升级 LVGL 后需确认 `_lv_inv_area(disp, NULL)` 仍然清空失效区，并且空帧仍派发 `LV_EVENT_REFR_READY`。

### 内置字体和 JS 模块

LCD 快应用在 FreeType 打开内置 MiSans-Regular.ttf 时查询 ROMFS 文件的 XIP 地址。确认整段位于 HCPU 只读镜像区后，FreeType 直接从 NOR 读取字形。文件未映射、地址越界、其他字体或创建失败时仍使用原文件接口。未改变 LCD 时钟、堆大小和分区。可在主机执行 python3 vendor/sifli/tools/sf57/tests/sf57_qa_font.py 验证边界条件与回退路径。

本版本运行时优先加载 app.jsc 和页面同名的 .jsc。仅使用与固件同源、同字节码格式的 QuickJS 从受信任源码生成。升级引擎时须重新编译。当前应用打包仍需保留 app.js，普通 JS 应用构建方式不变。移除预编译模块时需一并恢复对应页面的 JS 源文件。

## JS 接口与自测

使用[独立自测包](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp/com.example.sf57.check/pages/index/index.js)验证从 JS、JIDL 到板级驱动的调用。测试覆盖下列接口。

| 模块 | 实板检查与使用限制 |
| --- | --- |
| `system.device` | `getInfo()` 返回矩形屏 390 × 450，`getTotalStorage()` 返回 4,194,304 字节，`getAvailableStorage()` 返回有效可用空间 |
| `system.configuration` | `getLocale()` 返回 `zh` 和 `CN`，由 `persist.locale=zh_CN` 初始化 |
| `system.brightness` | 手动模式为 0，亮度范围 0–255。用 `getValue`、`setValue` 验证 255 → 128 → 255。设值后每隔 4 ms 回读面板，最多 12 次。自动亮度和常亮策略返回不支持 |
| `system.file` | 在 `internal://files/sf57-check.txt` 写入、读回并删除中文文本。只读路径 `/manifest.json` 指向当前包。可写的 `files`、`cache`、`tmp`、`mass` 路径映射到 `/data/quickapp/<类型>/<包名>/`。这些目录都在 LittleFS 上，临时文件由应用自行清理 |
| `system.storage` | 每个包独立使用 `/data/quickapp/system/<包名>/usr.db`。检查 `set`、`get`、`key(0)`、`length`、重启后读回和 `delete`。JS 缺省值参数为 `default`，生成的 C++ 字段为 `_default` |
| `system.exchange` | 通过内存中的 `persist.global.sf57qa` 报告自测状态。跨重启的值由 UnQLite 保存 |

沿用上面的 `sf57` 和 `PORT`。自测会写入自己的目录，第一次完成后显示 `SAVED`。测试脚本重启并等待 `RESTORED`，此时已删除测试键和临时文本。保留包目录、数据库及可能的日志文件。历史数据在其他包下，测试不会清空整个数据库或格式化分区。

```sh
board=vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi
SF57_QUICKAPP_DIR="$PWD/$board/quickapp/com.example.sf57.check" "$sf57" build quickapp
"$sf57" flash quickapp
"$sf57" test quickapp

# 切回计数器并测量触摸到刷新完成的时间
"$sf57" build quickapp
"$sf57" flash quickapp
SF57_QA_PERF=1 "$sf57" test quickapp
```

## LCD 开机菜单

指定单包目录时仍直接启动。若需要在一块板上切换，`SF57_QUICKAPP_DIR` 可指向包含以下内容的目录。使用更新后的 LCD defconfig 重新配置一次，确认启用了 LVGL POSIX 默认盘符 A 和 4 MiB JS 堆上限。EPD 堆上限保持 1 MiB。

- `apps/<包名>/manifest.json`、`app.js` 和解包应用文件。菜单接受 2–7 个包，包含 `com.example.sf57.bench`，保留计时探针和本地回环服务。
- `picker.rgb565.z` 为 390 × 450 小端 RGB565 帧的 zlib 数据。
- `picker.txt` 每行写十进制起始行、结束行、包名，单空格分隔，如 `65 127 com.dsh.banddict`。坐标从 0 开始，包含结束行，按纵坐标递增且不重叠，每行均以 LF 结束。触摸区域横坐标为 16–373。

[菜单实现](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/sf57_qa_picker.c)在 vapp 初始化 LVGL 前用 LCD 和触摸驱动选包。按下与松开在同一行才会启动。按复位键可回菜单。启动不写选择记录，资源读取失败回退性能实验室。每次只运行一个应用。NSH 中 `inputtest tap 195 96` 可向菜单第一行注入点击（按实际行号调整）。用串口的 `SF57PICK launch` 和 Feature 的 `package_name` 确认所选包，ps 仍显示启动脚本的默认 URI。菜单固件运行 `test quickapp` 会自动进入性能实验室并重测。

## 换成上游计算器或自己的包

`SF57_QUICKAPP_DIR` 指向专用的应用产物目录，根部须包含 `manifest.json`、`app.js`，并保留页面 JS、`META-INF/build.txt` 和资源。启动 URI 从清单的 `package` 生成。手写的纯 JS 示例在元数据中指定 `protobuf=false`。若缺少元数据，运行时可能尝试加载二进制样式文件。请先解包压缩格式的 RPK 或 HAP。要避免把源码或无关文件打入镜像，请只传入解包目录。

下面从上游固定提交提取原版计算器。构建前请准备好上面定义的 `sf57` 变量。切换目录会刷新应用资源，已验证同一输出目录可以换回默认示例。

```sh
tmp=$(mktemp -d)
rev=af6f365eaa04a674af0467aa1a803bc4c77691ba
app=boards/sf32lb52/lckfb_huangshan_pi/src/etc/data/app/com.calculator.vela
git -C "$tmp" init -q
git -C "$tmp" fetch -q --depth=1 https://github.com/open-vela/vendor_sifli.git "$rev"
git -C "$tmp" checkout -q FETCH_HEAD -- "$app"
SF57_QUICKAPP_DIR="$tmp/$app" "$sf57" build quickapp
"$sf57" flash quickapp
"$sf57" test quickapp
```

请保留输入目录直至完成烧录和验证，校验工具会比对源文件。重新执行不带环境变量的 `"$sf57" build quickapp` 可切回内置计数器。自定义应用只自动检查进程、挂载、屏幕属性、输入设备和非黑面板采样，不会自动点击未知控件。纯黑页面可能无法通过这项检查。

## 移植要点

- **运行时和 ABI**。从 `nsh_cmake` 链接 `libquickapp.a`、`libquickappfeatures.a`、`libquickapp_inspector.a` 和 `libgui_wrapper.a`。本地编译 vapp、UIKit、Feature Manager、QuickJS、LVGL 和 libuv。保留 64 位文件偏移和互斥锁类型，关闭 libuv 的 epoll 后端。编译期检查关键类型大小。升级预编译库时仍需重新确认 ABI 和上板回归。
- **显示和输入**。由 vapp 单独持有 LVGL。libuv 监听触摸屏 `/dev/input0` 的可读事件，按键和显示继续使用 LVGL 定时器。显式传入触摸设备，避免误选按键和轮询不存在的 `/dev/fb0`。EPIC 配合两块 31,200 字节的异步刷新缓冲。整行连续数据一次拷入 PSRAM 影子帧，对齐且满足 LCDC 地址和行跨度要求的刷新块直接从 SRAM 发往 `/dev/lcd0`。其余情况和面板恢复使用 351,000 字节的影子帧。
- **启动和属性**。ROMFS 挂载于 `/etc`，应用和字体分别放在 `/etc/data/app/<包名>`、`/etc/data/font`。启动脚本挂载 tmpfs 并运行 kvdbd，设备属性从 `/etc/build.prop` 加载，运行期间只写内存。必须让 `getprop ro.product.device.screenshape` 返回 `rect`，上游计算器才会选择矩形屏页面。
- **回环网络**。图片缓存初始化会经 curl 在回环接口建立本地连接。同步连接发生在 accept 之前，须打开 `CONFIG_NET_TCPBACKLOG`，否则进程存在但页面可能全黑。Wi-Fi 驱动随板初始化，接入热点需主动配网。
- **分区**。保留 `0x12000000` 启动表、`0x12010000` 二级引导、`0x12020000` HCPU 起址和 7 MiB 上限，`/data` 仍从 `0x128e0000` 开始。打包时检查容量，新增资源需控制在剩余空间内。

## 性能复测

在计数器空闲首页执行 `SF57_QA_PERF=1 "$sf57" test quickapp`。脚本重启后运行 `inputtest perf`，按不同的定时器相位注入 24 次中心点击，检查完整画面和直传块数，再做两次面板内容变化检查。测量期间请勿触碰板子。单独运行 `inputtest perf` 也可以得到每次结果。其余应用不执行这组点击。

2026-12-12 在同一块 SF32LB57-LCD 上，对带测量代码的旧计数器和优化版各重启两次、每次 24 个样本。每次刷新 390 × 450 像素，分 12 块。中位数取中间两值平均，P95 取排序后第 46 个样本。时钟粒度为 1 ms，同一 tick 的差值记作 0。

| 观测项 | 优化前 | 优化后 |
| --- | ---: | ---: |
| 注入释放至 LVGL 释放回调，中位数 / P95 | 7.5 / 16 ms | 0 / 0 ms |
| LVGL 释放回调至 LCDC 写完，中位数 / P95 | 28 / 31 ms | 27.5 / 30 ms |
| 注入释放至最后一块 DMA 完成，中位数 / P95 | 37 / 45 ms | 27.5 / 30 ms |
| 注入释放至最后一块 DMA 完成，最大值 | 47 ms | 31 ms |
| 启动计时至首页最后一次传输，两轮 | 654 / 653 ms | 659 / 659 ms |
| 空闲首页已用堆 | 791,680 B | 793,768 B |
| HCPU 镜像 | 5,314,868 B | 5,468,836 B |

合成释放到 LCD 写完的中位数下降 25.7%，P95 下降 33.3%。主要收益来自消除最多一轮 16 ms 的触摸轮询等待。优化版 576 个刷新块均从 SRAM 直传。两版的 EPIC 故障数、面板恢复次数和输入丢包数均为零。启用新接口后，HCPU 增加 153,968 字节，首页完成时间增加约 5–6 ms。

起点取 NuttX 提交合成释放事件时的时间戳。终点在驱动等到 LCDC DMA 完成且总线空闲后记录。测试不包含手指动作、触控芯片扫描和面板扫描发光的时间。启动数据从 NuttX 系统计时开始。此组数据只能比较同一计数器负载，不能换算为持续动画帧率。

四轮性能测试结束时的触控状态均为 `errors=1 last=-5 recovered=1 resets=0 dropped=0`。每轮有一次总线读错误，重试后恢复。单独的启动检查曾读到 `errors=0`，串口计数器无法确定具体出错时刻。

## 实板结果与范围

以下结果来自加入网络与音频前的版本。在 Apple Silicon 上构建并使用 SF32LB57-LCD N16R16 QSPI 验证。默认镜像含 2,599,936 字节 ROMFS，接口自测镜像 HCPU 为 5,472,932 字节。下表保留首次移植的面板采样记录供对照。自动化检查使用相邻画面变化和 EPIC 作业增长，不硬编码签名。

| 场景 | CO5300 90 点 RAMRD 签名 | 非黑点 | EPIC direct | EPIC faults |
| --- | --- | ---: | ---: | ---: |
| 计数 0 | `717a6ca3` | 86 | 22 | 0 |
| 计数 1 | `87326925` | 86 | 43 | 0 |
| 计数 2 | `f8337acd` | 86 | 65 | 0 |
| 上游计算器首页 | `e075b5fb` | 46 | 13 | 0 |

`inputtest tap` 在 NuttX 输入层注入屏幕中心按下和释放，检查 LVGL 回调、EPIC 和面板 RAMRD。触控芯片在线，实际手指触摸产生的电气信号没有纳入自动化验收。串口可以执行 `inputtest status`、`lcdtest status` 和 `epictl status` 观察实物操作。

上游计算器样例的矩形页面只给“退出”绑定了点击事件，已验证首页布局和文字，未验证算术功能。已接入存储、HTTP 和基础 WAV 录放。上游 Lyra 的完整业务、消息中心和 VelaClaw 尚未验证。尚未覆盖应用商店、动态安装和长期运行。vapp 与 UIKit 都会调用 `lv_init()`，串口会出现一次已初始化提示，实测后续渲染和点击正常。
