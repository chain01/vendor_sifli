# M1A 验证记录（SF32LB57GY LCD / HCPU / flat）

- 日期：2026-10-26
- 阶段：M0 + M1A（构建契约与静态证据）
- 代码：`vendor/sifli` 分支 `codex/sf32lb57gy-nsh`
- 结论等级：**BUILD57 = PASS（静态）**；**BOOT57 = NOT TESTED**；**NSH57 = NOT TESTED**
- 硬件动作：无。本轮**没有**写 Flash、**没有**断电冷启动、**没有**进入 boot/download 模式。

---

## 1. 构建

| 项目 | 值 |
| --- | --- |
| 命令 | `bash /mnt/c/Users/qq164/Documents/ChatGPT/openvela/scripts/build.sh sf32` |
| 配置目录 | `vendor/sifli/boards/sf32lb57gy_lcd/configs/nsh` |
| 构建目录 | `build/sf32lb57gy-lcd-nsh`（每次从空目录构建） |
| 工具链 | `arm-none-eabi-gcc 13.4.0`，CMake 3.28.3，Ninja 1.12.1 |
| 退出码 | 0 |
| 编译警告 | 0（`grep -c "warning:" build.log` = 0） |
| `.text/.data/.bss` | 188785 / 840 / 10512 B |
| flash 占用 | 189628 B / 2 MiB（9.04%） |
| sram 占用 | 11360 B / 128 KiB（8.67%） |
| ELF SHA-256 | 见证据目录的 `sha256.txt`（每次构建不同，原因见下） |
| 证据目录 | `evidence/latest-sf32lb57gy-lcd-nsh-success.path` 指向的最新 `build-sf32lb57gy-lcd-nsh-*` |

`.data` VMA `0x20000000` / LMA `0x1222e174`；`.text` 长度随代码变化；初始 MSP `0x20003c60`；
堆 `0x20003c60..0x20020000`（112 KiB，128 KiB 窗口）。契约本身见 `boot-contract.md` 第 5.3 节。

> ELF SHA 每次构建不同：NuttX `libs/libc/misc/lib_utsname.c` 把 `__DATE__ " " __TIME__`
> 编译进版本字符串。因此“可重建”指同一源码 + 同一工具链可复现同一段布局与同一套
> 静态结论（`static-check.txt` 全 PASS），**不是**逐字节可复现。
> 若要逐字节比对，应以 `nuttx.bin` 的代码段为准，或后续引入 `SOURCE_DATE_EPOCH`。

> 注意：`build.sh` 复用 `build/sf32lb57gy-lcd-nsh`。当 defconfig 变化而构建目录已存在时，
> CMake 不会重新初始化 `.config`（`NUTTX_DEFCONFIG_SAVED` 命中）。本记录的所有构建都在
> **删除构建目录后**进行，以保证 `.config` 由当前 defconfig 生成。

---

## 2. 逐项状态

### 2.1 M0

| ID | 状态 | 说明 / 证据 |
| --- | --- | --- |
| M0-01 | PASS | 板名/芯片配置/串口/源码版本已对应：`ptab.json`、`flash.json`、`bsp_pinmux.c`、`provenance.json`、COM33 日志。剩余未知项（实物丝印、安全态、watchdog、USART 时钟）已在 `docs/boot-contract.md` 第 4/6/7/9 节逐条列出。 |
| M0-02 | PASS（读回部分） | 引导器→应用链路、FTAB 表项、镜像形态、加密/签名状态已由**实板读回**确认；FTAB / 引导器 / main 三块备份及 SHA-256 已完成（工作区 `evidence/hw-backup-20261026/`）。**未验证**：写后回读与恢复演练（首次写入时由 `flash-main.py` 现场验证）。 |

### 2.2 静态检查（B）

| ID | 状态 | 说明 / 证据 |
| --- | --- | --- |
| B-01 | PASS | 指定 HEAD + 未提交差异可重建；CMake/Ninja 返回 0；芯片代码 0 警告；无未解析符号。`environment.txt`、`configure.log`、`build.log`。 |
| B-02 | PASS | ELF 为 ARMv8-M.mainline / Cortex-M33，`Tag_FP_arch: FPv5/FP-D16`、`Tag_ABI_VFP_args: VFP registers`；`nuttx`/`nuttx.bin`/`nuttx.map`/`compile_commands.json`/`sha256.txt` 齐备。`elf.txt`、`static-check.txt` 第 4 节。 |
| B-03 | PASS | `_vectors = 0x12200000` 且位于 `.text` 起始、512 B 对齐；初始 MSP `0x20003c60`，在 RAM 窗口内且 8 B 对齐；向量[1] = `0x12200269`（Thumb），跳板 `start` → `arm_initialize_stack()` → `bx __start`。`static-check.txt` 第 1 节；`ld.script` 中 `ASSERT(_vectors == ORIGIN(flash))` 等。 |
| B-04 | PASS | `.data` VMA `0x20000000`、LMA 在 `0x1222e1xx`（随代码变化）；`_eronly == LOADADDR(.data)`；`.bss` `0x20000350..0x20002c60`；IDLE 栈 4 KiB，堆 `0x20003c60..0x20020000`（112 KiB）；`CONFIG_ARCH_RAMFUNCS` 未启用故 `.ramfunc` 为空；未加入 PSRAM、未侵入引导器 RAM / ACPU / mailbox。`static-check.txt` 第 2/3 节；`nuttx.map`。 |
| B-05 | PASS | IRQ 表来自 `register.h`：106 条线、`NR_IRQS=122`、3 bit 优先级；保留编号（21..31/40..45/68/77/102/104）初始化时关闭并清 pending，不安装处理函数；系统异常只有一套 ARMv8-M 实现（不复制 52 的向量）。`chips/sf32/include/irq.h`、`sf32_irq.c`。 |
| B-06 | PASS | 过渡依赖 0：6 个显式编译单元、无 HAL glob、无 `USE_HAL_DRIVER`、无 `rt_*`、无预编译库、无未定义符号。`docs/dependency-ledger.md`、`static-check.txt` 第 5 节、`compile_commands.json`。 |
| B-07 | PASS（静态） | 有限等待：`up_putc()` 的 `TXE`/`TC` 轮询有 200000 次上限；未启用功能一律 `#error`（串口/SysTick/GPIO/cache/MPU/非 flat）。**未做注入测试**（无上板）。`sf32_lowputc.c`、`dependency-ledger.md` 第 5 节。 |

### 2.3 实板检查（H）

全部 **NOT TESTED**：本轮没有写入 Flash，也没有启动 NuttX 镜像。

| ID | 状态 |
| --- | --- |
| H-01 RTS 50 次 | NOT TESTED |
| H-02 断电冷启动 10 次 | NOT TESTED |
| H-03 命令 100 轮 | NOT TESTED |
| H-04 任务交接 10000 次 | NOT TESTED |
| H-05 SysTick 精度 | NOT TESTED |
| H-06 USART1 双向 / 1 MiB 回环 | NOT TESTED |
| H-07 30 min 稳定性 | NOT TESTED |
| H-08 栈水位 | NOT TESTED |
| H-09 受控异常 | NOT TESTED |
| H-10 读回比对与恢复 | NOT TESTED（且 M0-02 未完成，禁止开始） |

### 2.4 2026-10-26 实板只读读回（关闭 M0-02 的协议部分）

J-Link 连不上（SWD 与 USART1 共用 PA18/PA19，运行期被 UART 占用），改用 sftool 走 ROM DFU
只读读回。全程未擦写。

| 读回项 | 结果 |
| --- | --- |
| FTAB `0x12000000` 64 KiB | magic `0x53454346`；`ftab[4]` base = xip_base = `0x12200000`，size `0x200000` |
| HCPU 镜像头 `imgs[2]` @ `0x12001400` | length `0x000e6eb4`，blksize `0x200`，**flags `0x0002`（AUTO，非 ENC）**，key/sig 全 0 |
| `sig_pub_key` | 全 0 → 未配置签名校验 |
| 引导器 `0x12010000` 64 KiB | `ftab[3]` 指向 RAM `0x20020000`，`imgs[1].length = 0x9728` |
| ROM patch | `ftab[5]`：`0x10010000` → `0x20050000`，64 KiB |
| 现有 main 向量 | MSP `0x20002000`，reset `0x1220830d`（Thumb） |
| SHA-256 | ftab `4008c881…`、BL `cca3e415…`、main `0c84487e…` |

产物（WSL 工作区）：`evidence/hw-backup-20261026/`（三块备份 + `sha256.txt` + `ftab-decode.txt`）；
控制仓库同名目录只保留哈希与解码文本。
解码工具：`boards/sf32lb57gy_lcd/scripts/decode-ftab.py`。

**由此产生的代码变更**：NuttX RAM 窗口从 256 KiB 收缩到 128 KiB（RAM0），
因为引导器镜像占用了 RAM1 起始的 `0x20020000`。

### 2.5 实板运行（M1B，2026-10-26）

| 项目 | 状态 |
| --- | --- |
| NuttX 镜像写入 main | 已完成（6 次，每次独立回读比对一致） |
| 启动到 `up_idle` | **PASS**，3/3 复位一致，无 fault，VTOR/MSP/PSP 正确 |
| `/dev/console`、NSH 交互 | NOT TESTED（M1C） |
| H-01..H-10 | 部分/NOT TESTED，见 `M1B.md` |

详细证据与根因分析见 [`M1B.md`](M1B.md)。M1B 期间发现并修复了一个启动缺陷：
引导器移交时留下 `MSPLIM = 0x20040000`，导致向量跳板第一条 `push` 即 STKOF；
修复需要 `nuttx/arch/arm/src/arm_m/arm_vectors.c` 的一处 naked 跳板改动
（已在 `dependency-ledger.md` 第 4 节登记）。

---

## 3. 本轮已知的“能构建但不能运行”的边界

1. **没有 `/dev/console`**：`CONFIG_DEV_CONSOLE` 显式关闭，串口下半部属 M1C。
   `nsh_main` 已配置为入口，但运行时会因为没有控制台设备而失败。
2. **没有系统 tick**：`CONFIG_SUPPRESS_TIMER_INTS=y`，SysTick 属 M1C。
   没有 tick 就没有时间片轮转、`sleep`、超时。
3. **早期 putc 依赖前级**：`up_putc()` 只在 USART1 已被引导器/旧固件启用时输出，
   且本轮不写 BRR，波特率/时钟未确认。
4. **镜像不能直接烧写**：FTAB 更新方案与备份未完成（M0-02）。

以上四点不是缺陷掩盖，而是批次边界的显式声明。
