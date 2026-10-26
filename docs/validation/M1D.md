# M1D 进展记录（进行中）

- 日期：2026-10-26
- 阶段：M1D（异常与边界、依赖核对、压力与恢复）
- 镜像：`evidence/hw-m1d-20261026/nuttx-m1d-final.bin`
  SHA-256 `25d6732cf483e522905e4f4f4e25a515c924d1327a08d02737af65b44fbc9f20`
  （评审第二轮修复后的最终构建；H-05/H-09 的数据来自稍早的同源代码镜像）
- 结论：**部分完成**。H-01/H-02 达标，H-08 有含 IRQ 栈的数据，H-09 部分完成；
  H-06/H-07 仍未完成。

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

### 1.3 H-01：50 次 RTS 复位

**重要更正**：COM33 的 RTS 接的是 **LDO 的 EN**，不是复位脚。
`RTS=高` 断电（实测串口完全无输出）、`RTS=低` 上电。因此本项目的
"RTS 复位"实际上是**断电复位**，比温复位更强。

| 项目 | 结果 |
| --- | --- |
| 复位次数 | 50（RTS 高 200 ms） |
| 进入 `nsh>` | **50/50** |
| 每次执行唯一命令 `echo rN` | 50/50 返回预期字符串 |
| 复位到提示符 | 0.28 / 0.29 / 0.30 s（min/median/max） |

证据：`h01-50-resets.log`。
这同时证明新的 pinmux 代码路径在真实启动里可用（它位于串口初始化之前）。

### 1.3.1 H-02：10 次真断电冷启动

`RTS` 高电平保持 **1.5 s**（等电源轨放电），再释放：

| 项目 | 结果 |
| --- | --- |
| 冷启动次数 | 10 |
| 每次出现 `SFBL`（只有冷启动才打印） | **10/10** |
| 进入 `nsh>` 并完成 `echo cN` | **10/10** |
| 上电到提示符 | 0.27 / 0.28 / 0.29 s |

证据：`h02-10-cold-boots.log`。这一项同时补上了 R1 需要的
"不依赖陈旧 RAM"证据：本轮共 60 次上电（50+10），每次都能进 NSH。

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
| H-02 断电冷启动 | **PASS** | 10/10 真断电（RTS=LDO EN 断开 1.5 s），均有 `SFBL` + 命令回环 |
| H-09 受控异常 | **PASS（部分）** | 专用测试镜像可复现 fault、寄存器/双栈/任务表完整、复位与换镜像均可恢复；寄存器 PC 属处理入口，异常帧未单独打印 |
| H-06 1 MiB 回环 | NOT TESTED | 连续接收丢字节仍未解决（见 M1C 第 5 节），不能只写 NOT TESTED 掩盖失败 |
| H-07 30 min 长稳 | NOT TESTED | 需要 tick 与命令循环长时间运行 |
| RX 丢字根因 | 进行中 | 已排除"降速可缓解"；下一步用固定序号/CRC + raw/no-echo 对照 |
| SRAM 污染注入 | NOT TESTED | 对 R1 的加固测试 |

---

## 3. 下一步顺序

1. ~~H-09 受控异常~~ **已完成（部分）**：见 1.5。
2. ~~H-02 断电冷启动~~ **已完成**：见 1.3.1（10/10）。
3. RX：raw/no-echo 对照实验，确认阻塞窗口归属（tty 回显 vs 驱动 RX 关闭）。
4. H-07 长稳：30 min 周期命令 + `free` 采样。
5. H-06：在 3 的结论上做 1 MiB 序号/CRC 回环。
6. 异常帧打印：`arm_hardfault` 未显式打印 CFBP/EXC_RETURN 里的出错 PC/LR。
