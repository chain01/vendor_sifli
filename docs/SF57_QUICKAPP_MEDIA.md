# SF32LB57 快应用录放音与联网

在 DevKit-EPD V1.1 上选择 [`epd-quickapp`](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/epd-quickapp/defconfig)。默认镜像开机运行 [`com.example.sf57.media`](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp/com.example.sf57.media/pages/index/index.js)。应用先通过 `system.fetch` 请求板内 HTTP 服务。录音、播放、连接 Wi-Fi 和墨水屏高压刷新都需要单独触发。只用串口就能完成媒体和网络测试。

| 项目 | EPD · `epd-quickapp` | LCD · `quickapp` |
| --- | --- | --- |
| 板型 | `sf32lb57-epd-gyd7n6` | `sf32lb57-lcd_n16r16_qspi` |
| 默认包 | 媒体与网络示例 | [触摸计数器](SF57_QUICKAPP.md)，可切换媒体包 |
| 显示 | LVGL 软件绘制，按需刷 E0470A03 | EPIC 绘制，CO5300 自动刷新 |
| 音频驱动 | `CONFIG_SF57_EPD_AUDIO` | `CONFIG_SF57_LCD_AUDIO` |
| 应用数据 | `system.file` 和内存中的 `system.exchange` | 另启用 `system.storage` 和 `system.brightness` |

两块板共享 BSP 目录、[快应用配置](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/quickapp.inc)和 [Wi-Fi 配置](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/wifi.inc)。板型决定引脚、电源和 NOR 分区，**请勿跨板烧录**。原有 `epd` 和 `phase2` 用于外设测试。

## 构建和烧录

在完整 openvela 源码根目录执行。先按[开发环境](DEV_SETUP.md)和 [LCD 快应用依赖](SF57_QUICKAPP.md#构建与上板)准备配套源码、SF52 Git LFS 库、MiSans、工具链、Python 环境及 `sftool`。EPD 额外使用 `fonttools`。以下命令假定已激活构建用 Python 虚拟环境。

```sh
sf57=vendor/sifli/tools/sf57/sf57
board=vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi
python3 -m pip install 'fonttools>=4.50,<5'
vendor/sifli/tools/sf57/apply-quickapp-patches.sh
unset SF57_QUICKAPP_DIR
"$sf57" build epd-quickapp
"$sf57" verify epd-quickapp
```

如果从旧版快应用配置升级，请先将原有的 `cmake_out/sf57-quickapp` 或 `cmake_out/sf57-epd-quickapp` 改名备份，再做完整构建。已有 CMake 构建目录可能沿用旧的 Kconfig 值。

产物位于 `cmake_out/sf57-epd-quickapp/images/`。构建时只把选定的一个解包应用写入 ROMFS。[EPD 分区表](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/include/sf57_epd_layout.h)将 HCPU 镜像限制在 `0x003b8000` 字节以内。为保留资源、波形、数据及 DFU 分区，[字体脚本](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/tools/quickapp-font.py)只打包可打印 ASCII 和包内 JS、JSON、TXT、CSS、UX 中出现的字符。要显示服务端动态返回的中文，可在包里放一份 UTF-8 字符清单 `charset.txt` 后重新构建。

核对实际调试串口，关闭其他串口程序，保留 16 MiB NOR 原始备份。烧录工具写入并校验启动表、二级引导和 HCPU。板端启动时挂载 `/data`，仅在确认整个数据分区已擦除后才初始化 LittleFS。

```sh
export PORT=/dev/ttyACM0  # 替换成 EPD 板的实际调试串口
"$sf57" backup epd-quickapp
"$sf57" flash epd-quickapp
"$sf57" test epd-quickapp
```

LCD 板使用同一个媒体包时，先把 `PORT` 改到 LCD 板，再按下列步骤操作。下文各项测试把配置名换为 `quickapp`。取消 `SF57_QUICKAPP_DIR` 后重新构建即可恢复默认应用。

```sh
SF57_QUICKAPP_DIR="$PWD/$board/quickapp/com.example.sf57.media" "$sf57" build quickapp
"$sf57" backup quickapp
"$sf57" flash quickapp
"$sf57" test quickapp
```

## 分项测试

[主机脚本](../tools/sf57/sf57_test.py)默认检查启动状态、文件系统、显示与输入设备、Wi-Fi 扫描、音频设备参数和板内 HTTP 回环。媒体包首次显示时写入 `READY`，请求 `http://127.0.0.1:18080/sf57`，确认返回 `200` 和正文 `SF57_OK`。这一步只验证 JS 到板内 TCP 服务的通路。只有选中媒体包时，[启动脚本](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/src/etc/init.d/rcS.quickapp.in)才启动 [`qaloop`](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/qaloop.c)。

在空闲板上按需选用下列开关。同一次 `test` 可以组合多个开关。每次独立测试前让应用从初始状态启动，避免上次操作的结果替代 `READY`。录音和声学回环会开启麦克风，请先确认周围环境适合采集，并接好扬声器。

| 开关 | 触发的操作和判据 |
| --- | --- |
| `SF57_QA_TONE=1` | JS 以 12% 音量播放包内 `/test.wav`，等待 `PASS TONE` |
| `SF57_AUDIO_TEST=1` | 先播测试音，再录 2 秒并以 20% 音量回放。要求录放各 32,000 帧、麦克风峰值非零、JS 返回 `PASS 2000ms`，并检查录音、暂存及备份文件已清理 |
| `SF57_QA_LOOP=1` | 额外运行底层 `audioctl loop`，对比两个麦克风通道在发声前、发声时和结束后的 1 kHz 分量。该项不保存 PCM |
| `SF57_QA_WIFI_SSID` | 交互式配网，获取 IPv4 地址，使用 JS 向主机临时 HTTP 服务发起 GET |
| `SF57_EPD_REFRESH=1` | 仅 EPD，检查首页时主动请求一次面板刷新，先核对下节的 VCOM |

```sh
SF57_QA_LOOP=1 SF57_AUDIO_TEST=1 "$sf57" test epd-quickapp
```

采集和播放帧数可验证数据传输。判断扬声器是否实际发声可结合听感或声学回环。合成点击绕过触摸芯片，需用手指另测物理触摸。

## EPD 屏幕和手动操作

**先核对屏签再启用刷新。** 样板配置 `CONFIG_SF57_EPD_VCOM_MV=1500` 对应 −1.50 V，温区默认 28 °C。换屏后按实际屏签配置并重建。主机脚本的探测断言也按 −1.50 V 编写。电压未知时保持默认的串口测试方式，详情见[双板说明](SF57_BOARDS.md)。

[显示适配](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/sf57_qa_epd.c)将 390 × 450 的 RGB565 画面等比放大到 650 × 750，写入 684 × 1216 的 `/dev/fb0` Y8 画布。左上角为物理坐标 `(17, 233)`。LVGL 刷新只更新内存，所以屏幕可能保留旧图。手指坐标会换算到逻辑画面。串口注入直接使用逻辑坐标，无需自行换算。

用 `"$sf57" console epd-quickapp` 进入 NSH，串口为 1,000,000 8N1。下列三个点击依次对应测试音、录音回放和网络请求。按需逐条运行，等待上一步的异步操作结束后再查看结果。首页从上到下依次为测试音、录音回放和网络请求，物理坐标可选 (342, 383)、(342, 608)、(342, 820)。

```sh
epdctl probe
epdinput status
epdinput tap 195 90
epdinput tap 195 225
getprop persist.global.sf57audio
epdinput tap 195 352
getprop persist.global.sf57net
```

核对 VCOM 后，在页面稳定、录放音结束时执行 `epdinput refresh`，再用 `epdctl status` 查看更新次数和错误。画布尚未就绪时命令会返回忙，稍后再试。驱动根据画面变化决定是否扫描，首次刷新会初始化屏幕。避免在录放音或页面动画期间反复刷屏。LCD 用 `inputtest tap x y`，无需手动刷新。

## Wi-Fi 与临时凭据

在主机交互式终端运行。确保板子起初未关联，主机与目标 Wi-Fi 网络可互通，接入点隔离和主机防火墙允许板端访问该主机的临时 TCP 端口。主机用一次性路径向板端提供短文本，只接受来自板端 IPv4 地址的请求。

```sh
printf '测试网络 SSID '
read -r ssid
SF57_QA_WIFI_SSID="$ssid" "$sf57" test epd-quickapp
unset ssid
```

[配网脚本](../tools/sf57/quickapp_net.py)接受 1 到 32 个 ASCII 字母、数字、点、下划线或短横线组成的 SSID。密码在隐藏提示中输入，长度为 8 到 63 字节。脚本确认板端 `wifictl connect` 已关闭回显并显示输入提示后才经串口发送。请使用可信串口，关闭原始串口抓包。密码无需放入环境变量、命令行、JS、固件或日志。

测试检查关联、DHCP、主机收到的 GET、JS 报告的 HTTP 状态和响应长度。若还需访问指定测试服务，可在同一次命令中设置 `SF57_QA_HTTP_URL`，仅使用无敏感内容、不带查询参数的短 `http://` 地址，最长 47 字节。该选项依赖 `SF57_QA_WIFI_SSID`。脚本结束时尝试恢复回环地址、断开 Wi-Fi 并检查状态。脚本中断后可在 NSH 执行 `wifictl status` 和 `wifictl disconnect`。局域网测试不覆盖公网可达性、HTTPS 证书校验或长连接。

手动联调时可在 NSH 执行以下命令。配网成功后查看 DHCP 地址，再切换测试地址。网络按钮默认只访问板内回环。不要把密码附在命令后面。

```sh
wifictl connect YOUR_SSID
wifictl status
setprop persist.global.sf57url http://example.com/
epdinput tap 195 352
getprop persist.global.sf57net
setprop persist.global.sf57url http://127.0.0.1:18080/sf57
wifictl disconnect
wifictl status
```

## JS 接口范围

参考示例的 [manifest.json](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp/com.example.sf57.media/manifest.json) 声明 `system.record`、`system.audio`、`system.fetch`、`system.exchange`，以及 `hapjs.permission.RECORD` 和 `hapjs.permission.INTERNET`。录放音由[板级 JIDL 绑定](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/quickapp_features/media.cpp)通过 libuv 工作线程调度，[底层驱动适配](../boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/apps/sf57_qa_audio.c)负责 PCM 和 WAV 文件。接口为板级子集。

- `record.start({duration, sampleRate:16000, numberOfChannels:1, format:"wav", success, fail, complete})` 的时长单位为毫秒。支持 1 到 60000，省略或传 0 时以 60 秒为上限。`record.stop()` 提前结束并保存已采集的完整缓冲。成功返回 `{uri, duration}`，失败调用 `fail(message, code)`，参数错误为 202、设备忙为 205、其他错误为 200。不支持流式帧回调。
- 双麦数据取平均，保存成 16 kHz、单声道、16 位有符号小端 PCM WAV。录音路径固定为 `internal://cache/record.wav`，对应 `/data/quickapp/cache/<包名>/record.wav`。成功录音会替换同包上一次文件，`record.remove()` 是返回布尔值的板级扩展。示例回放后调用它。意外断电或应用中断可能留下文件。录音只在本板回放，HTTP 请求不上传音频。
- 先设置 `audio.src` 和 `audio.volume`，再调用 `audio.play()`。可播放上述录音、本包 `internal://files/` 下的 WAV 和包内只读 `/test.wav` 等资源。扩展名须为小写 `.wav`，格式与录音相同，最长 60 秒。音量为 0 到 1，默认 0.2，启动时读取。支持 `audio.stop()` 和 `onplay`、`onended`、`onstop`、`onerror` 函数赋值。`onplay` 表示已提交播放任务，最终结果以结束或错误回调为准。
- 每次仅运行一个 JS 录音或播放任务。音频在内存中整段缓存，每秒 PCM 占 32,000 字节。60 秒需要约 1.92 MB 连续空间，录音还需留足 LittleFS 写入空间。暂存和备份分别在 `/data/.sf57-qa-tmp/` 与 `/data/.sf57-qa-bak/` 下按包名隔离。包名和目录中的单个路径分量限 32 字节。
- 示例使用 `fetch.fetch({url, method:"GET", responseType:"text", timeout:5000, success, fail, complete})`。读取 `reply.code` 和 `reply.data`，通过 `system.exchange` 将状态写入 `persist.global.sf57net` 和 `persist.global.sf57audio`。这些属性由临时 KVDB 保存，重启后重新初始化。

## 2026-12-12 实板与构建记录

SF32LB57 DevKit-EPD V1.1 实测屏幕为 E0470A03，VCOM 为 −1.50 V。测试点通过 NuttX 触摸设备注入，未做手指操作验收。启用录音的测试只在板内处理音频，回放后检查了缓存、暂存和备份目录。测试包未嵌入热点凭据。

| 验证项目 | 结果 |
| --- | --- |
| JS 录音、回放、清理 | 录音与回放各 32,000 帧，2,000 ms，麦克风峰值 7,357，回调成功，录音已删除 |
| 独立声学回环 | 播放 1 kHz 测试音时双麦同频幅值从 1、1 升至 3,117、5,230，结束后均为 0 |
| JS 放音与屏幕 | 包内 WAV 播放 9,600 帧。手动刷新完成 61 帧，面板错误计数 0 |
| JS HTTP GET | 板内回环 200、7 字节。Wi-Fi 访问主机临时服务 200、29 字节。公网域名 `http://example.com/` 返回 200、577 字节 |
| Wi-Fi 生命周期 | 同一启动内连续两轮关联、DHCP、断开成功，随后扫描到 26 个热点。断开后网卡仍可能显示上一次的 IPv4，关联状态以 `Wi-Fi link` 为准 |
| EPD 镜像 | HCPU 3,778,436 字节，分区余量 120,956 字节，静态 RAM 356,600 字节。三个镜像独立读回一致，校准、资源和波形区与烧录前相同 |
| LCD 媒体镜像 | HCPU 6,514,824 字节，静态 RAM 417,992 字节。最终配置完成编译和镜像校验。LCD 板未接扬声器，录放音验收使用 EPD |

录音回放和声学回环在网络断开修复前的构建完成。最终构建复测了 JS 测试音、刷屏、联网、断开和重连。未验证 HTTPS、MP3、网络音频流或长时间稳定性。

使用共享 Wi-Fi 配置的 128 个 I/O 缓冲，覆盖 AIC8800 驱动注册时预留的 48 个 TX 和 64 个 RX 缓冲。旧的 48 个总缓冲会导致 AIC 初始化返回 −22。实板对照中仅关闭 `CONFIG_CANCELLATION_POINTS` 后，断开 Wi-Fi 时的串口无响应消失。AIC 在删除任务后立即回收同步对象，延迟取消时存在时序风险。两个配置均在烧录前检查这两项设置。恢复 TF、ADB 等综合外设时请核对板型、端口及备份后切回原 `epd` 或 `phase2` 配置。
