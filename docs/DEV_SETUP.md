# SF32LB57 OpenVela 新机器开发环境搭建与继续开发指南

本文档记录如何在新机器（原生 Ubuntu 22.04/24.04 Linux 或 Windows + WSL2）上快速还原 **SF32LB57 OpenVela** 的完整多仓库开发环境，包括源码同步、编译打包、串口烧录、功能验证以及多仓库提交推送流程。

---

## 1. 已 Fork 仓库总览（统一分支：`feat/sf32lb57-vendor-arch`）

所有涉及 SF32LB57 适配的 7 个仓库均已 fork 至 `https://github.com/chain01` 名下，并统一推送到 **`feat/sf32lb57-vendor-arch`** 分支：

| 仓库（GitHub） | 本地路径 | 必要性 | 核心改动说明 |
| --- | --- | --- | --- |
| [`chain01/vendor_sifli`](https://github.com/chain01/vendor_sifli/tree/feat/sf32lb57-vendor-arch) | `vendor/sifli` | **核心必选** | SF32LB57x 芯片驱动、多实例外设 + menuconfig、AIC8800 Wi-Fi、板载蓝牙 HCI/RF、4 线 QSPI CO5300 显示驱动、EPIC 2.5D GPU + 标准 LVGL v9 `lv_draw_epic`、LCD 与 EPD 共 16 个板级配置与测试工具 |
| [`chain01/nuttx`](https://github.com/chain01/nuttx/tree/feat/sf32lb57-vendor-arch) | `nuttx` | **核心必选** | 包含构建、SD 高速模式、音频生命周期、RTC、oneshot、网络校验和，以及原有 SPI 和定时器修复 |
| [`chain01/apps_graphics_lvgl`](https://github.com/chain01/apps_graphics_lvgl/tree/feat/sf32lb57-vendor-arch) | `apps/graphics/lvgl/lvgl` | **`display` / `epic` 必选** | 标准 `CONFIG_LV_USE_DRAW_EPIC` 接入钩子（`Kconfig`、`lv_conf_internal.h`、`lv_init.c`）+ `lv_nuttx_lcd.c` 异步双缓冲刷屏、静态 SRAM partial buffer 和面板健康检查 |
| [`chain01/external_zblue`](https://github.com/chain01/external_zblue/tree/feat/sf32lb57-vendor-arch) | `external/zblue/zblue` | 仅 `bluetooth` 需要 | Section 定义、ATT、Classic AVRCP/L2CAP/SDP 兼容性修复 |
| [`chain01/frameworks_bluetooth`](https://github.com/chain01/frameworks_bluetooth/tree/feat/sf32lb57-vendor-arch) | `frameworks/connectivity/bluetooth` | 仅 `bluetooth` 需要 | IPC socket 客户端、Zephyr SAL GATTS、SPP 工具修复 |
| [`chain01/nuttx-apps`](https://github.com/chain01/nuttx-apps/tree/feat/sf32lb57-vendor-arch) | `apps` | 仅 `xts` / `usbtest` 需要 | `drivertest` 的 `CONFIG_TESTING_DRIVER_GPIO` 宏保护 + `examples/usbrx` |
| [`chain01/apps_benchmarks_coremark`](https://github.com/chain01/apps_benchmarks_coremark/tree/feat/sf32lb57-vendor-arch) | `apps/benchmarks/coremark/coremark` | 仅 CoreMark 跑分需要 | 恢复 EEMBC list 校验和 |

> 本次双板验证使用 openvela 的 `trunk` 清单。`build` 与外层 `external` 使用官方上游，macOS 和蓝牙的附加步骤见[配套补丁](../patches/README.md)。板型选择和验证方法见[双板指南](SF57_BOARDS.md)。

---

## 2. 系统环境准备（Linux / WSL2）

建议使用 **Ubuntu 22.04 或 24.04**（Windows 下优先使用 **WSL2**，文件 I/O 与编译速度比 WSL1 快 3~5 倍；预留至少 **50 GB** 磁盘空间）。

### 2.1 安装基础构建依赖

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  build-essential git curl ca-certificates cmake python3 python3-pip python3-venv python3-dev \
  python3-kconfiglib libc++abi-dev git-lfs ninja-build gperf bison flex libncurses-dev \
  libelf-dev libssl-dev unzip zip rsync bc file xxd wget tree jq pkg-config genromfs cpio \
  autoconf automake libtool gh
```

### 2.2 安装 `repo`、`git-lfs` 与 `menuconfig` 入口

```bash
# 安装 repo
curl -sSL -o /tmp/repo https://storage.googleapis.com/git-repo-downloads/repo
sudo install -m 0755 /tmp/repo /usr/local/bin/repo
git lfs install

# 解决 Ubuntu python3-kconfiglib 缺少 menuconfig 可执行命令的问题
sudo tee /usr/local/bin/menuconfig >/dev/null <<'EOF'
#!/bin/sh
exec python3 /usr/lib/python3/dist-packages/menuconfig.py "$@"
EOF
sudo chmod 0755 /usr/local/bin/menuconfig
```

### 2.3 配置 Git 与 GitHub 认证（用于直接 `git push`）

```bash
git config --global user.name "chain01"
git config --global user.email "<你的邮箱>"
git config --global http.version HTTP/1.1
git config --global http.postBuffer 524288000

# 交互式登录 GitHub（按提示浏览器授权即可，之后 7 个 fork 仓库都可直接 push）
gh auth login
gh auth setup-git
```

---

## 3. 拉取代码（两种方式任选其一）

### 方式 A（推荐）：`repo` + `local_manifest` 一键拉齐全部仓库

利用官方 Gitee 镜像同步上游仓库，仅将上述 7 个仓库通过 `local_manifests` 自动替换为 `chain01` 的 GitHub fork 分支：

```bash
mkdir -p ~/openvela && cd ~/openvela

# 1. 初始化官方 openvela manifest（如在海外可直接把 gitee.com 换为 github.com）
export REPO_URL=https://mirrors.tuna.tsinghua.edu.cn/git/git-repo/
repo init -u https://gitee.com/open-vela/manifests.git -b trunk -m openvela.xml \
          --repo-url="$REPO_URL" --git-lfs --no-repo-verify

# 2. 放入 SF32LB57 local_manifest（自动接管 7 个 fork 仓库到 feat/sf32lb57-vendor-arch）
mkdir -p .repo/local_manifests
curl -fsSL \
  https://raw.githubusercontent.com/chain01/vendor_sifli/feat/sf32lb57-vendor-arch/manifests/sf32lb57-local-manifest.xml \
  -o .repo/local_manifests/sf32lb57.xml

# 3. 同步全部代码（中断可重复执行断点续传）
repo sync -c -j8
```

> **提示**：如果新机器是 **WSL1 + Python 3.14** 出现 `forkserver` `Errno 22`，需在 `.repo/repo/main.py` 顶部强制 `multiprocessing.set_start_method("fork", force=True)`；原生 Linux 与 WSL2 无此问题。

同步完成后，把这 7 个仓库从 detached HEAD 切到本地追踪分支，方便直接修改和推送：

```bash
cd ~/openvela
for d in vendor/sifli nuttx apps/graphics/lvgl/lvgl external/zblue/zblue \
         frameworks/connectivity/bluetooth apps apps/benchmarks/coremark/coremark; do
  git -C "$d" checkout -B feat/sf32lb57-vendor-arch chain01/feat/sf32lb57-vendor-arch
done
```

### 方式 B：新机器已有官方 OpenVela 代码目录，原地切换

如果新机器上已经有现成的 `~/openvela` 目录，直接执行以下脚本将 7 个仓库切到你的 fork 分支即可：

```bash
cd ~/openvela
BRANCH="feat/sf32lb57-vendor-arch"

for pair in \
  "vendor/sifli:vendor_sifli" \
  "nuttx:nuttx" \
  "apps/graphics/lvgl/lvgl:apps_graphics_lvgl" \
  "external/zblue/zblue:external_zblue" \
  "frameworks/connectivity/bluetooth:frameworks_bluetooth" \
  "apps:nuttx-apps" \
  "apps/benchmarks/coremark/coremark:apps_benchmarks_coremark"; do
  dir="${pair%%:*}"
  name="${pair##*:}"
  url="https://github.com/chain01/${name}.git"
  git -C "$dir" remote get-url chain01 >/dev/null 2>&1 \
    && git -C "$dir" remote set-url chain01 "$url" \
    || git -C "$dir" remote add chain01 "$url"
  git -C "$dir" fetch chain01 "$BRANCH"
  git -C "$dir" checkout -B "$BRANCH" "chain01/$BRANCH"
done
```

---

## 4. 编译、配置与打包

同步完成后，在第一次 macOS 构建前应用 `patches/build/0001-darwin-tools.patch`。编译独立 `bluetooth` 配置前将 `patches/external/0001-zblue-psa-and-settings.patch` 应用到外层 `external` 仓库。具体命令见[配套补丁](../patches/README.md)。首次构建 `quickapp` 或 `epd-quickapp` 先执行 `vendor/sifli/tools/sf57/apply-quickapp-patches.sh`，macOS 另需准备 Python 环境，见[快应用说明](SF57_QUICKAPP.md)。

交叉编译工具链（`arm-none-eabi-gcc 13.4.0`）已随 `prebuilts/` 自动拉取，无需单独安装。

### 4.1 一键编译并打包烧录镜像

```bash
cd ~/openvela

# 编译 EPIC GPU 加速版（4 线 QSPI + CO5300 直刷 + 标准 LVGL v9 lv_draw_epic）
bash vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/tools/build-images.sh \
     cmake_out/sf57-epic epic
```

输出镜像位于 `cmake_out/sf57-epic/images/`：
- `ftab.bin`（`0x12000000`）
- `stage2.bin`（`0x12010000`）
- `hcpu.bin`（`0x12020000`）
- `images.json`

### 4.2 支持的全部板级配置（Profile）

切换配置时同时替换输出目录中的 `sf57-epic` 和最后的 `epic` 参数。每个配置使用单独的目录。

| Profile | 用途 |
| --- | --- |
| `quickapp` | LCD 快应用，含 QuickJS、MiSans、触摸计数器、接口自测和媒体示例 |
| [`epd-quickapp`](SF57_QUICKAPP_MEDIA.md) | 墨水屏快应用，默认运行 HTTP、录音和播放示例，手动刷新，需要 fonttools |
| `phase2` | LCD 综合验证，含 LVGL/EPIC、TF、Wi-Fi 和 ACPU |
| `epd` | 墨水屏、双麦和扬声器、四线 TF、Wi-Fi 和 ACPU。烧录前确认 VCOM 与屏签一致 |
| `epic` | **推荐图形配置**：4 线 QSPI + CO5300 零拷贝直刷 + `lv_draw_epic`（LVGL Benchmark 73 FPS） |
| `display` | 基础显示配置：CO5300 4 线 QSPI + 阴影缓冲 + LVGL Widgets（不启用 EPIC） |
| `wifi` | AIC8800 SDIO Wi-Fi（4-bit 48 MHz + 零拷贝 TX + `wifictl`） |
| `bluetooth` | 片上 LCPU 蓝牙控制器 + openvela Host（BLE GATT + Classic SPP） |
| `peripherals` | 全外设验证（USART1..3 / I2C1..4 / SPI1..2 / GPIO / DMA / RTC / WDT / TRNG / AES / SDIO） |
| `nsh` / `nsh-sram` | 最小 NSH / 片内 SRAM 运行配置 |
| `usbtest` / `adb` | MUSB USB 设备 / ADB 调试 |
| `perf-o3` / `amp-os` / `amp-o3` | 性能基准与 HCPU+ACPU 双核核间通信 |
| `rtc` / `xts` | RTC 与 XTS 驱动测试套件 |

### 4.3 使用 `menuconfig` 自定义外设与引脚

```bash
cd ~/openvela
./build.sh ./vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/peripherals \
           --cmake -b cmake_out/sf57-peripherals menuconfig
```

外设路径：`System Type` -> `SF32LB57x Peripheral Selection`（可自由开关 USART1..3、I2C1..4、SPI1..2、LCDC1、EPIC、GPDMA、SDMMC1/2、USBDEV、Bluetooth 及各自 FreeIO 引脚）。

> **注意**：请始终使用 `--cmake` 构建（切勿对同一源码树混跑 legacy `make` / `configure.sh`），否则在 `nuttx/` 下残留的 Make 符号链接（如 `nuttx/drivers/platform`）会干扰 CMake 目标解析。

---

## 5. 烧录与实板验证

### 5.1 安装烧录工具 `sftool`

在 Windows（PowerShell）或 Linux 下安装 `sftool`（Rust/Python 发行版均可，或直接下载 [OpenSiFli/sftool](https://github.com/OpenSiFli/sftool/releases) 二进制并加入 `PATH`）。

### 5.2 烧录命令

假设串口为 Windows `COM3`（Linux 下通常为 `/dev/ttyUSB0` 或 `/dev/ttyACM0`）：

```powershell
# Windows PowerShell（先将 WSL 中 cmake_out/sf57-epic/images/ 复制到 Windows 目录）
sftool -c SF32LB57 -m nor -p COM3 -b 2000000 write_flash --verify `
  images\hcpu.bin@0x12020000 `
  images\stage2.bin@0x12010000 `
  images\ftab.bin@0x12000000
```

```bash
# 原生 Linux
sftool -c SF32LB57 -m nor -p /dev/ttyUSB0 -b 2000000 write_flash --verify \
  cmake_out/sf57-epic/images/hcpu.bin@0x12020000 \
  cmake_out/sf57-epic/images/stage2.bin@0x12010000 \
  cmake_out/sf57-epic/images/ftab.bin@0x12000000
```

### 5.3 串口控制台与常用测试命令

串口参数：**`1000000 8N1`**（无流控）。

- **硬件接线提醒**：运行 `display` / `epic` 时，**拔掉 J3 引脚 21–22（PA38/PA37）的 SPI2 回环跳线帽**即可自动启用 **48 MHz 4 线 QSPI**（若插着跳线帽，启动探测会自动安全回落到 1 线 SPI）。
- **常用 NSH 命令**：
  - `lcdtest verify` / `lcdtest status` — 屏幕通信、色位（16/16）与 RAMRD 校验
  - `epictl check` — 8 种像素格式（SRAM/PSRAM）+ 18 组硬件 VL 旋转/缩放校验（预期 `errors=0`）
  - `epictl panel` — 实屏回读对比 SW 与 EPIC 渲染一致性（预期 `mismatches=0/16`）
  - `epictl speed` — 零拷贝 cycles/pixel 微基准
  - `epictl sw|fill|all|status` — 运行时切换 SW / EPIC 模式及查看硬件统计
  - `lvgldemo benchmark` — 运行 20 场景 LVGL 跑分（预期 EPIC ~73 FPS vs SW ~68 FPS，Rotated ARGB ~121 vs 13 FPS）
  - `wifictl scan` / `wifictl connect <ssid> <pass>` — Wi-Fi 连接测试（`wifi` 配置）
  - `bluetoothd &` 后运行 `bttool` — 蓝牙 BLE/SPP 测试（`bluetooth` 配置）

---

## 6. 多仓库日常开发与提交规范

1. **所有芯片/外设/板级/GPU 绘制改动优先放在 `vendor/sifli`**，保持 `nuttx/` 和 `apps/graphics/lvgl/lvgl/` 改动最小化、通用化。
2. **检查 7 个仓库状态**：
   ```bash
   cd ~/openvela
   for d in vendor/sifli nuttx apps/graphics/lvgl/lvgl external/zblue/zblue \
            frameworks/connectivity/bluetooth apps apps/benchmarks/coremark/coremark; do
     st=$(git -C "$d" status -s)
     [ -n "$st" ] && echo "=== $d ===" && echo "$st"
   done
   ```
3. **提交并推送到对应 fork**：
   ```bash
   cd ~/openvela/vendor/sifli   # 或其他改动的仓库
   git add -A
   git commit -m "sf32lb57x: <变更说明>"
   git push chain01 feat/sf32lb57-vendor-arch
   ```
4. **切机同步**：在另一台机器上，只需对这 7 个仓库执行 `git pull --rebase chain01 feat/sf32lb57-vendor-arch`（不要在有未提交改动时对它们运行 `repo sync --force-sync`）。
