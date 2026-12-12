# SF32LB57 双板构建与验证

本目录的 `phase2` 和 `epd` 使用同一套 SF32LB57x 芯片驱动和独立的板级配置。按[环境指南](DEV_SETUP.md)同步同一功能分支的配套仓库。新机器需检查[额外补丁](../patches/README.md)，尤其是 macOS 构建和蓝牙配置。

| 项目 | LCD · phase2 | DevKit-EPD V1.1 · epd |
| --- | --- | --- |
| 显示 | CO5300 390×450，QSPI、LVGL、EPIC | E0470A03 684×1216，LCDC1 TCON，黑白帧缓冲 |
| 触控与按键 | I²C1 触控、AW9523、PA34 三键 | I²C2 FT5446U、PA34 三键 |
| TF | SDMMC1，1 位，24 MHz | SDMMC2，4 位，协商高速模式，最高 48 MHz |
| AIC8800 | SDMMC2，4 位 | SDMMC1，4 位 |
| 音频 | 此配置未启用 | PDM 双麦录音、DAC 单扬声器播放 |
| 扩展口测试 | SPI2 和定时器可使用 J3 接线 | 不使用 LCD 接线，相关引脚接有板载器件 |

## 构建和板级操作

在 openvela 源码根目录执行。两个板型使用不同输出目录和 Flash 分区，镜像不可混刷。

```sh
board=vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi
bash "$board/tools/build-images.sh" "$PWD/cmake_out/sf57-phase2" phase2
bash "$board/tools/build-images.sh" "$PWD/cmake_out/sf57-epd" epd
```

[主机工具与回归测试](../tools/sf57/README.md)提供备份、校验、烧录和串口检查。先备份每块板的 16 MiB NOR，确认板型、串口及镜像清单后再写入。仅更新 ftab、stage2 和 HCPU。启动串口为 1 Mbaud，8N1。

**墨水屏需按屏签确认 VCOM。** 当前样板为 −1.50 V，配置 `CONFIG_SF57_EPD_VCOM_MV=1500` 表示负压绝对值。更换面板时应按其标签重配。默认不启动高压刷屏。温区由 `CONFIG_SF57_EPD_TEMP_C` 指定，默认 28 °C。使用原生 INIT/DU 波形，未启用 16 灰阶或自动温度切换。见[波形及字体来源](SF57_NOTICES.md)。

- LCD 可运行 `lcdtest status`、`epictl status`、`inputtest status`。LVGL 线程执行面板健康检查和恢复后重绘。
- EPD 可先运行 `epdctl probe`、`epdinput status`。确认面板参数后用 `epdctl checker` 和 `epdctl demo` 主动刷新。前光用 `epdctl light 15` 打开，`epdctl light 0` 关闭。
- `wifictl scan` 扫描热点。`tfctl probe` 只读首扇区，`tfctl compare` 在未挂载时核对单块和多块读取。
- EPD 支持有符号 PCM16 小端、8/16/32/48 kHz。启动时麦克风和功放关闭。`audioctl status` 只检查设备。连接扬声器后，可用 `audioctl record /data/voice.wav 3 16000` 录制新文件，再用 `audioctl play /data/voice.wav 15` 播放。TF 卡可手动 `tfctl mount`，录放 `/mnt/tf/` 根目录的 WAV 文件，结束后执行 `tfctl umount`。

## 芯片驱动与实测范围

下列数据来自 2026-12-12 两块实板，不同卡、负载或固件配置会改变测量结果。

| 模块 | 接口和测量结果 |
| --- | --- |
| GPADC、RTC、双看门狗 | `socctl adc 100`、`socctl alarm`、`socctl wdt1`、`socctl iwdt`。两板均实测，闹钟和看门狗测试须在设备空闲时运行 |
| [UART、SPI 和 I²C](../chips/sf32lb57x/include/sf57_bus.h) | `SF57IOC_UART_DMA` 支持 1 至 256 B 的同步块传输，常规 TTY 走中断。双板各 20 轮 256 B 回显及超时恢复通过。I²C 分别验证了 LCD 100/400 kHz 和 EPD 100 kHz，每板 5 次显式复位及连续 ID 读取 |
| [ACPU 与 RPMsg](../chips/sf32lb57x/include/sf57_acpu.h) | CMake 将 ACPU 固件嵌入 HCPU 镜像，按需启动。C3/C4 邮箱通道 0 连接 NuttX RPMSG_PORT。远端 acpu，固定端点 61 回显、62 CRC32、64 并行负载。一次一个请求，最大 320 B。无动态服务发现 |
| [HASH 和 CRC](../chips/sf32lb57x/include/sf57_accel.h) | `accelctl hash` 验证 SHA-1、SHA-224、SHA-256、SM3。`accelctl crc` 验证 CRC32、CRC32C、MODBUS、CCITT-FALSE 和 CRC8。各 14 组，含分块或尾字节边界 |
| JPEGD 和 eZip | `accelctl jpeg`、`accelctl ezip`、`accelctl lz4` 验证基线单扫描 4:2:0 JPEG 转 I420、原生索引图转 BGRA、RGB565、ARGB8565 和受限 LZ4 块。硬件无目标写入上限，只用于可信本地资源 |
| [定时器](../chips/sf32lb57x/include/sf57_timer.h) | `/dev/timer0` 至 `timer5` 对应 GPTIM1/2、ATIM1/2、BTIM1/2。同一实例的计时、PWM、捕获、编码器模式互斥。用 `sf57_timer_setpins` 分配空闲 PA，未用通道填 −1。默认不分配测试引脚 |

`acpuctl test` 验证远端回显、CRC32、故意失联后的停核与重启。`acpuctl bench 500` 在 240 MHz 下测得 LCD、EPD 的 4 B 平均往返分别约 17.32、16.46 µs，320 B 请求与回包双向合计分别为 10.69、13.40 MB/s。并行校验时两核各计算 81920 B 软件 CRC32，并与主机 zlib 比对。该测试会启停远核，运行前确保 ACPU 空闲。

EPD 四线 TF 在一张卡上协商到 48 MHz，使用 32 扇区多块 DMA。19 轮累计每方向 50 MiB 的文件测试，顺序读 9.77 MB/s、写 5.54 MB/s，包含同步、重挂和 CRC32 读回校验。后续双板集成回归仅做 2、32、33 扇区读取比对。

### 仅 LCD 使用 J3 回环

断开全部供电并确认未接并行 DPI 屏、J3 无外设。按 J3 **物理脚号**连接 31 ↔ 32、33 ↔ 36、37 ↔ 40。39 是地。复测完毕断电拆线再接其他外设。不要将这些连接用于墨水屏板。

- `busctl spi2-wire 1`、`busctl spi2-wire 6`、`busctl spi2-wire 12` 分别以 1、6、12 MHz 通过 PA53 → PA54 收发。每档 12 轮，共 864 例，覆盖模式 0 至 3、8/16 位、PIO 和跨段 DMA，计数确认 720 段 DMA。
- `timerctl selftest` 在两板验证定时中断和内部触发。`timerctl wire` 使用 PA47 → PA48，轮换 8 路 PWM 输出和 4 路输入捕获。500/1000/2000 Hz 与 25/50/75% 的测试组合均与设定相符。
- `timerctl quad` 增加 PA50 → PA49，GPIO 产生两相序列。四个硬件编码器分别正转 8 周期计到 32，反转 8 周期回到 0。

双板均在 48、96、144、192、240 MHz 运行过定时器、加速器和双核通信测试。LCD 的外部接线项目也做了五档主频回归。SPI、捕获和编码器使用板端回环，没有外部波形仪器校准。

### 已知限制

LCD 触控空闲轮询仍会偶发 I²C NACK，整板回归中 392 帧出现 2 次，重试恢复。可结合 `busctl status` 和 `inputtest status` 检查。TSEN 尚未在两块样板上得到有效转换，读取会报超时。USART2/3 DMA、SPI1 和 10 位 I²C 从机未接实物。低功耗电流和 ACPU 与蓝牙 LCPU 并发均未测量。
