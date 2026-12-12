# SF32LB57 LCD 快应用菜单和页面性能

面向 SF32LB57-LCD N16R16 QSPI，CO5300，390 × 450。上电从菜单选择一个应用，按 RESET 返回菜单。仓库提供[性能实验室](../../../docs/SF57_QUICKAPP_BENCH.md)、菜单生成器和四个外部示例的适配脚本。构建前先按[快应用移植说明](../../../docs/SF57_QUICKAPP.md)准备依赖、配套补丁和 Python 环境。以下命令在 openvela 源码根目录运行。

## 查看已有实测

```sh
qa=vendor/sifli/tools/sf57/quickapp
python3 "$qa/report.py" "$qa/samples.csv" /tmp/sf57-pages.html
```

2026-12-12 在同一块板上采集 27 次启动和应用内切换，共 89 条记录。三组都启用换页空帧保护。表中为稳定画面的中位数，单位 ms。每轮从复位开始，数学助手三组各 5、3、5 轮，今日任务各 3 轮，掷骰子各 2、1、2 轮。骰子仅作小样本参考。

| 场景 | 原版 JS | 只预编译 | 综合优化 |
| --- | ---: | ---: | ---: |
| 数学助手启动 | 478.7 | 378.4 | 276.7 |
| 打开计算器 | 944.3 | 742.2 | 602.6 |
| 从计算器返回 | 152.0 | 145.7 | 135.2 |
| 返回后首次打开函数图像 | 1245.7 | 842.7 | 815.7 |
| 今日任务启动 | 373.9 | 301.9 | 239.5 |
| 打开任务详情 | 427.7 | 364.0 | 270.7 |
| 从详情返回列表 | 112.2 | 113.7 | 107.8 |
| 掷骰子启动 | 222.1 | 176.8 | 152.3 |
| 打开历史 | 173.6 | 148.7 | 127.9 |

从菜单调用 vapp 或 LVGL 收到合成触摸释放开始计时，到当前操作观察窗口内最后一帧的最后一块 LCDC 写完结束。绘制与传输重叠，未计入触控硬件扫描和面板发光延迟。测试固件有诊断钩子，正式构建不带钩子。三组稳定后的 LCD 90 点采样一致。聚合数据只包含测量值和屏幕采样签名。

- 函数图像页的源码编译约 405.8 ms，预编译后解码约 10.3 ms。综合版首次绘制前仍需 685.8 ms，下一步可细分初始化、控件创建和布局。
- 任务详情页去掉不匹配的屏型规则后，样式处理从 131.1 降到 49.6 ms，包含相应日志开销。
- 计算器把键盘和光标作为初始数据，整屏绘制从 3 次减至 2 次。综合版还使用了内置字体的只读 NOR 映射。各项收益存在重叠。

## 构建菜单

第三方源码、原始 RPK、字体与固件不随脚本一同分发。请核对[来源、版本和许可](SOURCES.md)。在独立工作目录准备以下输入，脚本只修改生成的副本。

| 工作目录内的路径 | 内容 |
| --- | --- |
| upstream/ | open-vela/packages_apps 的 66be7f4b5ca3c68064640dea19c5dcf5ff137b23，含 wearable/dice、wearable/multi_screen_todolist 和 LICENSE |
| candidates/byxz-mathassistant/ | zhonglisycn/byxz-mathassistant 的 a8023e4b8e747e303e3da0f4cabae3807483827d，含 src、package.json 和 LICENSE |
| candidates/com.dsh.banddict.debug.1.2.1.rpk | 查单词 1.2.1 调试包，脚本会检查 SHA-256 |
| candidates/xiaomi-band-dict.LICENSE | 与查单词相同版本的许可证 |

使用 Python 3.12、Node.js 23 和主机 C 编译器测试。下面的工作目录为示例。第二次生成时 prepare.py 会把旧 bundle 改名保留，compile_bundle.py 要求输出目录尚不存在。

```sh
qa=vendor/sifli/tools/sf57/quickapp
sf57=vendor/sifli/tools/sf57/sf57
work="$HOME/sf57-quickapp"
mkdir -p "$work/offline"
python3 -m pip install 'Pillow==13.0.0'
npm install --prefix "$work/offline" --ignore-scripts --no-audit --no-fund \
    aiot-toolkit@2.0.5 terser@5.51.4 acorn@8.19.2 acorn-walk@8.3.5 json5@2.2.3

python3 -B "$qa/prepare.py" "$work" --optimize-lcd
python3 -B "$qa/check_words.py" "$work"
python3 -B "$qa/compile_bundle.py" "$work/bundle" "$work/compiled"
SF57_QUICKAPP_DIR="$work/compiled" "$sf57" build quickapp
python3 "$qa/compare_defs.py" cmake_out/sf57-quickapp/compile_commands.json
"$sf57" verify quickapp
```

原始 JS 对照组省略 --optimize-lcd，直接用生成的 bundle 构建。只预编译组使用同一份 JS 运行 compile_bundle.py。对两次生成的 bundle 运行 node "$qa/check_styles.cjs" "$work" "$original_bundle" "$optimized_bundle" 核对 9 个页面的有效样式和顺序。上述实测的前两组构建于加入字体映射之前。

工具从当前源码树的 QuickJS 编译模块，使用独立运行时反序列化检查。只处理可信源码，不接受来源不明的字节码。更换引擎或编译配置后请重新生成。为控制 7 MiB 应用区占用，compiled 中每个页面只保留 .jsc，同级 app.js 和 app.jsc 均保留，性能实验室仍使用 JS。恢复源码模式请指向原始 bundle 重新构建。

## 重新采集

[计时补丁](diagnostic.patch)依赖本次运行时符号，只用于五应用菜单。若要同时记录内置字体是否映射成功，还可以叠加[字体跟踪补丁](trace-font.patch)。确认本地改动不会冲突，再在独立测试副本中应用。核对 PORT 指向 LCD 板。烧录会覆盖启动表、二级引导和 HCPU 应用，请先备份。

```sh
git -C vendor/sifli apply --check tools/sf57/quickapp/diagnostic.patch
git -C vendor/sifli apply tools/sf57/quickapp/diagnostic.patch
SF57_QUICKAPP_DIR="$work/compiled" "$sf57" build quickapp
"$sf57" verify quickapp
"$sf57" backup quickapp
"$sf57" flash quickapp
python3 -B "$qa/sample.py" fast math todo dice --out "$work/traces"
```

脚本依赖打开串口时板卡自动复位。数学助手和今日任务使用固定数据的屏幕签名。骰子历史随已有记录而变，三组之间需保持历史一致。按相同操作为三组分别采集 raw、jsc 和 fast，重复试验用 --repeat 和 --start 选择次数和起始编号。分析前保留三组的同名 JSON 和串口日志。各组需要独立构建、写入并验证对应固件。

```sh
python3 "$qa/analyze.py" "$work/traces" --csv "$work/pages.csv"
python3 "$qa/report.py" "$work/pages.csv" "$work/pages.html"
git -C vendor/sifli apply --reverse tools/sf57/quickapp/diagnostic.patch
```

若另加了字体跟踪补丁，先逆向应用该补丁。完成后重新构建并烧写无诊断版本。不要发布设备备份、原始串口日志或凭据。
