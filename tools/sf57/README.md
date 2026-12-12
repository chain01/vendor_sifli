# SF32LB57 构建与测试

将本仓库放在完整 openvela 工作区的 `vendor/sifli`，从含有 `build.sh`、`nuttx/`、`prebuilts/` 的工作区顶层运行下列命令。`epd` 对应墨水屏板，`phase2` 对应 LCD 综合配置。省略配置时默认使用 LCD 的 `epic`。

LCD 的 `quickapp` 配置可用 `build`、`verify`、`flash` 和 `test`。首次构建先运行 `vendor/sifli/tools/sf57/apply-quickapp-patches.sh`，按[快应用说明](../../docs/SF57_QUICKAPP.md)配置依赖。在默认计数器上使用 `SF57_QA_PERF=1` 可追加 24 次触摸延迟测量。换成 `com.example.sf57.check` 后，`test` 自动验证亮度、文件和跨重启存储。

[性能实验室](../../docs/SF57_QUICKAPP_BENCH.md)使用 `com.example.sf57.bench`。运行 `test quickapp` 可自动复测 API、控件和两种卡片更新策略，并将原始结果写到构建目录下的 `quickapp-bench.json`。

墨水屏的 `epd-quickapp` 默认打包媒体示例。配网、录放和屏幕刷新都需要显式触发。请核实板型、屏幕 VCOM 和串口，见[媒体示例与测试开关](../../docs/SF57_QUICKAPP_MEDIA.md)。

## macOS 依赖

Apple Silicon 上使用 Xcode Command Line Tools、Homebrew 的 `python@3.12`、`gnu-sed`、`coreutils`、`cmake`、`ninja` 及 openvela 构建依赖。请先准备好支持 macOS 的 openvela 工作区和 `prebuilts/gcc/darwin-aarch64/arm-none-eabi/bin/` 下的交叉工具链。构建需要 Python 的 `kconfiglib`，串口测试和终端还需 `pyserial`。脚本优先使用已激活的 Python 虚拟环境。

## 构建和离线检查

```sh
sf57=vendor/sifli/tools/sf57/sf57
"$sf57" hostcheck
"$sf57" build epd
"$sf57" build phase2
"$sf57" verify epd
"$sf57" verify phase2
```

`hostcheck` 运行 21 项 Python 离线测试，检测到 Node.js 时另测快应用性能用例，可用 `python3 -B vendor/sifli/tools/sf57/tests/sf57_epd_pack.py` 单独检查分区和串口保护。请勿批量执行所有 Python 文件，部分脚本用于实板或局域网测试。

`build` 使用 CMake 并自动校验。已有产物可用 `verify` 重新导出、打包并逐文件比较。镜像位于 `cmake_out/sf57-<配置>/images/`。日志、NOR 备份和缓存保存在本工具目录下的 `logs/` 和 `.cache/`，Git 会忽略这些文件。

## 实板操作

先确认调试串口对应的板型。每个串口命令都必须显式设置 `PORT`。以下示例中的 `$debug_port` 需替换为实际串口路径。建议先备份，`flash` 会覆盖 NOR 中的固件。

```sh
PORT="$debug_port" "$sf57" backup epd
PORT="$debug_port" "$sf57" flash epd
PORT="$debug_port" "$sf57" test epd
PORT="$debug_port" "$sf57" console epd
```

备份和烧录优先使用 `PATH` 中的 `sftool`。缺少该工具时，可在 Apple Silicon 上显式运行 `"$sf57" tools` 下载并校验固定版本。其他命令不会自动下载烧录工具。

`test epd` 默认不刷新面板、不写 TF 卡。确认面板和卡可用后，按需设置 `SF57_EPD_REFRESH=1` 或 `SF57_TF_WRITE_TEST=1`。另有 `uart` 检查串口 DMA，`bench` 在未挂载的 TF 卡上创建并清理测速文件，二者仅适用于 `epd` 和 `phase2`。

### 选择测试项目

在空闲设备上设置 `SF57_SOC_TEST=1` 可运行 ADC、RTC 闹钟和看门狗测试。`SF57_EXT_TEST=1` 增加总线、硬件加速器、定时器和 ACPU 测试，包含故意失联后重启 ACPU。两项均可在 LCD 和 EPD 上运行。

```sh
PORT="$debug_port" SF57_SOC_TEST=1 SF57_EXT_TEST=1 "$sf57" test phase2
PORT="$debug_port" "$sf57" uart phase2 20
```

仅在 LCD 已按[双板指南](../../docs/SF57_BOARDS.md)接好三组 J3 跳线时添加 `SF57_J3_TEST=1`。墨水屏的 `SF57_AUDIO_TEST=1` 会播放测试音并用双麦同步采样两秒，不保存录音。执行前确认已接扬声器、麦克风周围环境适合录音。
