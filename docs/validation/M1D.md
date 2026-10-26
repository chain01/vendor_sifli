# M1D 进展记录（进行中）

- 日期：2026-10-26
- 阶段：M1D（异常与边界、依赖核对、压力与恢复）
- 镜像：`evidence/hw-batch-a-20261026/nuttx-batch-a.bin`
  SHA-256 `eadd1446387a52ee9cd2183154ba56f723e2b2a8ea08798250ca855502da5aee`
  （第三轮 R1 修复后、从已提交树构建；**本文件本轮的板上数据都绑定到这个 hash**）
- 源码：`vendor/sifli 117fd8ff`、`nuttx b4422404`、`apps 17304318`
- 结论：**部分完成**。R1 已闭环，H-01/H-02 达标（60 次上电全部带完整命令矩阵），
  H-08 有含 IRQ 栈的数据，H-09 部分完成；H-06/H-07 仍未完成。

---

## 1. 本轮完成

### 1.1 接管 console pinmux（评审 4.6 的欠账）

- 新增 `chips/sf32/sf32_pinmux.[ch]`：只负责 HPSYS pad 的读-改-写，
  **不是** GPIO 驱动；`CONFIG_DEV_GPIO` 仍然编译失败。
- 字段按 `hpsys_pinmux.h` 核对：`FSEL[7:0]`、`PE[8]`、`PS[9]`、`IE[10]`、
  `IS[11]`、`SR[12]`、`DS0[13]`、`DS1[14]`、`POE[15]`；helper 只改这些位，
  保留更高位的保留字段。
- PA18/PA19 配置为 `FSEL=1`（DED_USART1_RXD/TXD）+ 上拉 + 输入使能 +
  schmitt + `DS=0b10`，即实测可用值 `0x4f01`；写入后**回读校验**，
  不一致就打印错误并让 `arm_earlyserialinit()` 失败（不静默）。
- 时序：`arm_earlyserialinit()` → pinmux → `sf32_setup()`，都在 `.data/.bss`
  就绪之后。
- **USART1 时钟门控核对**：`hpsys_rcc.h` 里只有 `ENR1.USART2`(bit 4)、
  `ENR2.USART3`(bit 12) 等，**没有 USART1 的使能位**——它是专用调试口，
  该寄存器组里没有门控。因此没有"打开时钟"这一步需要做，文档里写清楚。

### 1.2 默认关闭诊断噪声（评审 4.4 / 4.5）

| 配置 | EARLY_DEBUG | 启动输出 |
| --- | --- | --- |
| `configs/nsh`（默认，`build.sh sf32` 使用） | `n` | `SFBL` → `NuttShell (NSH)` → `nsh>` |
| `configs/nsh-diag` | `y` | 额外 `SF32:P cr1/brr/isr`、`M1B entry/runtime ready/nx_start` |

`nsh-diag` 用 `#include "../nsh/defconfig"` + 一行覆盖，避免复制整份配置。

### 1.3 H-01 / H-02：60 次上电，每次都跑完整命令矩阵

**重要更正**：COM33 的 RTS 接的是 **LDO 的 EN**，不是复位脚。
`RTS=高` 断电（实测串口完全无输出）、`RTS=低` 上电。因此本项目的
"RTS 复位"实际上是**断电复位**，比温复位更强。

最终一轮（批次 A，镜像 `eadd1446…`，见文件头）把两个项目合成一次运行：

| 项目 | 结果 |
| --- | --- |
| H-02 冷启动：断电 **1.5 s** × 10 | **10/10**，每次都有 `SFBL` |
| H-01 断电复位：断电 **0.5 s** × 50 | **50/50**，每次都有 `SFBL` |
| 每周期命令矩阵 `uname -a` / `ps` / `free` / `echo <唯一标记>` | **60 × 4/4** |
| 上电到提示符 | 0.28 / 0.29 / 0.30 s（min/median/max） |

证据：`evidence/hw-batch-a-20261026/m1d-matrix.log`（逐周期 PASS 行）。

两点说明：

- **命令必须逐字发送**（`--char-delay 0.002`）。1 Mbaud 连发会丢字符（H-06
  未解决），所以矩阵的通过条件不能用来掩盖 RX 问题；H-06 由批次 B/C 单独判。
- 50 次那组的断电间隔只取 0.5 s，比 H-02 的 1.5 s 短，因此两组分开报数，
  不相加成一个"60 次冷启动"。

回归口径：这一轮在**提交后从干净树**重建（`environment.txt` 里 git status 为空、
HEAD 为 `117fd8ff`），镜像比提交前的构建只差 `lib_utsname.c` 嵌的
`Oct 26 2026 18:44:34 → 22:49:57` 这 5 个字节，代码完全一致，
对照见 `binary-diff-vs-precommit.txt`。

历史记录（镜像 `25d6732c…`，R1 未修完的候选）：`h01-50-resets.log` 50/50、
`h02-10-cold-boots.log` 10/10，只有 `echo rN` 单命令回环。该批数据仍有效但
**不对应最终镜像**，不能用来支撑本轮结论。

### 1.3.1 R1 闭环：完整初始化链的 6 个失败注入

第三轮评审指出 `arm_serialinit()` 用裸 `sf32_setup()` 重试，绕过了指针身份、
字段和 pinmux 检查。修复方式是把检查链抽成唯一的 `sf32_console_init()`：

```
指针身份 → base/clock → console pinmux → USART setup
```

`arm_earlyserialinit()` 和 `arm_serialinit()` 都只调用它；重试就是重跑整条链。

主机侧测试 `scripts/test-serial-init-chain.py` 按大括号匹配**从真实
`sf32_serial.c` 抽取函数体**生成 C 测试（不是手抄副本），每个场景独立进程：

| 场景 | 期望 | 实测 |
| --- | --- | --- |
| normal | 注册 2 个设备、不 panic、pinmux 1 次 | PASS |
| badptr（非空外来指针） | 不解引用、不注册、panic | PASS |
| badstate（base/clock 不符） | 不注册、panic | PASS |
| pinmux-fail（一直失败） | 不注册、panic、pinmux 2 次 | PASS |
| setup-fail（一直失败） | 不注册、panic | PASS |
| pinmux-retry（早期失败、重试成功） | 注册 2 个、pinmux **2** 次 | PASS |

**反向对照**（`r1-negative-control.txt`）：把缺陷代码原样（裸 `sf32_setup()`
重试）喂给同一个测试，4 个场景按评审描述失败——

```
FAIL  badptr        crashed (exit -11)      ← 坏指针在重试时被解引用
FAIL  badstate      registered=2 panicked=0 ← 不检查字段就注册
FAIL  pinmux-fail   registered=2 panicked=0 ← pinmux 失败后仍注册
FAIL  pinmux-retry  pinmux_calls=1          ← 重试没有重跑 pinmux
```

也就是说：测试确实能抓住这个缺陷，修复版的全 PASS 才有意义。
证据：`r1-init-chain.txt`、`r1-negative-control.txt`，脚本本体一并归档。

### 1.3.2 三个配置独立构建

`scripts/build.sh` 增加 `sf32-diag` / `sf32-fault` 两个目标（之前是用临时
cmake 命令构建的，不可复现）。三者各自独立构建目录与证据目录：

| 目标 | 配置 | 关键开关 | 镜像 hash | warning |
| --- | --- | --- | --- | --- |
| `sf32` | `configs/nsh` | 无诊断/无故障注入 | `eadd1446…` | 0 |
| `sf32-diag` | `configs/nsh-diag` | `SF32_EARLY_DEBUG=y` | `96d0c86b…` | 0 |
| `sf32-fault` | `configs/faulttest` | `SF32LB57GY_FAULT_TEST=y` | `5206061c…` | 0 |

默认镜像里 `# CONFIG_SF32_EARLY_DEBUG is not set` 且
`# CONFIG_SF32LB57GY_FAULT_TEST is not set`，即交付镜像不含探针和崩溃命令。
静态检查（`static-check.sh`）在默认镜像上 PASS。
证据：`evidence/hw-batch-a-20261026/builds.txt`。

### 1.4 H-08：任务栈水位（`CONFIG_STACK_COLORATION` + `/proc`）

| 线程 | StackSize | StackUsed | 余量 |
| --- | --- | --- | --- |
| PID 0 IDLE | 4072 | 680 | 83% |
| PID 1 hpwork | 4024 | 392 | 90% |
| PID 2 nsh_main | 4048 | 1632 | **60%** |

全部高于验收要求的 25% 余量（当前负载）。证据：`h08-stack-watermark.log`。

**IRQ 栈水位**由 H-09 的故障转储补上：`irq 1076 / 2048 = 52.5%`（余量 47.5%），
栈基址 `0x200006a8` 与 `MSPLIM` 读回值一致。procfs 不暴露 IRQ 栈，
所以这一项只能从 fault/coredump 路径取得。

### 1.5 H-09：受控异常（专用测试镜像）

- 配置：`configs/faulttest`（`#include ../nsh/defconfig` + `CONFIG_SF32LB57GY_FAULT_TEST=y`）。
  `board_app_initialize()` 末尾故意跳到 `0xfffffffe`（Thumb 位为 0）→
  UsageFault → HardFault。**正常镜像不受影响**（选项默认 n）。
- 输出（`h09-fault-dump.log`）：

```
dump_assert_info: Assertion failed panic: at file: /arch/arm/src/arm_m/arm_hardfault.c:186 task: nsh_main
up_dump_register: R0..R12, SP 20000e08, LR/PC 12209c15, xPSR 60000003, BASEPRI 00000080
dump_stackinfo: IRQ Stack base 0x200006a8 size 2048 sp 0x20000e08
dump_stackinfo: User Stack base 0x20004ba0 size 4048 sp 0x20005ae0
dump_tasks: irq 1076/2048 (52.5%) IDLE 736/4072 hpwork 392/4024 nsh_main 808/4048
```

- 复位恢复：同一镜像再次 RTS 复位 → **可复现地在同一处 fault**
  （`h09-after-reset.log`）；刷回正常镜像 → `nsh>` 正常（`h09-recovery-normal-image.log`）。
- **已知不足**：寄存器转储里的 PC/LR 属于 `arm_hardfault` 入口路径，不是出错指令本身；
  被中断的上下文只能从栈转储读。后续应显式打印异常帧（CFBP/EXC_RETURN）。

---

## 2. 仍未完成（M1D 剩余）

| 项 | 状态 | 说明 |
| --- | --- | --- |
| H-01 断电复位 | **PASS** | 50/50（RTS=LDO EN 断开 0.5 s），每周期 4 条命令全通过 |
| H-02 断电冷启动 | **PASS** | 10/10（断开 1.5 s），均有 `SFBL` + 4 条命令全通过 |
| R1 初始化链 | **PASS** | 6 个场景全部符合预期，且有反向对照证明测试能抓住原缺陷 |
| H-09 受控异常 | **PASS（部分）** | 专用测试镜像可复现 fault、寄存器/双栈/任务表完整、复位与换镜像均可恢复；寄存器 PC 属处理入口，异常帧未单独打印 |
| H-06 1 MiB 回环 | NOT TESTED | 连续接收丢字节仍未解决（见 M1C 第 5 节），不能只写 NOT TESTED 掩盖失败 |
| H-07 30 min 长稳 | NOT TESTED | 需要 tick 与命令循环长时间运行 |
| RX 丢字根因 | 进行中 | 已排除"降速可缓解"；下一步用固定序号/CRC + raw/no-echo 对照 |
| SRAM 污染注入 | NOT TESTED | 对 R1 的加固测试 |

---

## 3. 下一步顺序

1. ~~H-09 受控异常~~ **已完成（部分）**：见 1.5。
2. ~~H-02 断电冷启动~~ **已完成**：见 1.3（10/10）。
3. ~~R1 完整初始化链~~ **已完成**：见 1.3.1。
4. RX：raw/no-echo 对照实验，分别统计硬件 ORE、软件 ring 丢弃、应用接收量。
5. H-07 长稳：30 min 周期命令 + `free` 采样。
6. H-06：在 4 的结论上做 1 MiB 序号/CRC 回环（双向）+ 故意溢出恢复。
7. 异常帧打印：`arm_hardfault` 未显式打印 CFBP/EXC_RETURN 里的出错 PC/LR。
