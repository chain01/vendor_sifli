# M1D 进展记录（进行中）

- 日期：2026-10-26
- 阶段：M1D（异常与边界、依赖核对、压力与恢复）
- 镜像：`evidence/hw-m1d-20261026/nuttx-m1d.bin`
  SHA-256 `2eef15d1900cd4d7db1db3b716ab0474bad7d02b0d5f45dbf345d1b50a40c077`
- 结论：**部分完成**。H-01 达标，H-08 有数据；H-09/H-06/H-02 仍未完成。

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

| 项目 | 结果 |
| --- | --- |
| 复位次数 | 50 |
| 进入 `nsh>` | **50/50** |
| 每次执行唯一命令 `echo rN` | 50/50 返回预期字符串 |
| 复位到提示符 | 0.28 / 0.29 / 0.30 s（min/median/max） |

证据：`h01-50-resets.log`。
这同时证明新的 pinmux 代码路径在真实启动里可用（它位于串口初始化之前）。

### 1.4 H-08：任务栈水位（`CONFIG_STACK_COLORATION` + `/proc`）

| 线程 | StackSize | StackUsed | 余量 |
| --- | --- | --- | --- |
| PID 0 IDLE | 4072 | 680 | 83% |
| PID 1 hpwork | 4024 | 392 | 90% |
| PID 2 nsh_main | 4048 | 1632 | **60%** |

全部高于验收要求的 25% 余量（当前负载）。证据：`h08-stack-watermark.log`。

**未覆盖**：IRQ 栈没有通过 procfs 暴露；它的下界由硬件 `MSPLIM`
（= `g_intstackalloc` = `0x200006a8`）约束，运行中已读回确认。
"IRQ 栈越界注入"仍属未做项。

---

## 2. 仍未完成（M1D 剩余）

| 项 | 状态 | 说明 |
| --- | --- | --- |
| H-02 断电冷启动 | NOT TESTED | 未做真正断电；对 R1 的最终确认仍缺 |
| H-09 受控异常 | NOT TESTED | 需要专用测试入口（故意 HardFault 并检查 PC/LR/栈回显 + 复位恢复） |
| H-06 1 MiB 回环 | NOT TESTED | 连续接收丢字节仍未解决（见 M1C 第 5 节），不能只写 NOT TESTED 掩盖失败 |
| H-07 30 min 长稳 | NOT TESTED | 需要 tick 与命令循环长时间运行 |
| RX 丢字根因 | 进行中 | 已排除"降速可缓解"；下一步用固定序号/CRC + raw/no-echo 对照 |
| SRAM 污染注入 | NOT TESTED | 对 R1 的加固测试 |

---

## 3. 下一步顺序

1. H-09 受控异常：加专用测试配置（不进入 nsh defconfig），触发 HardFault，
   记录 `arm_hardfault` 的输出与复位恢复。
2. RX：raw/no-echo 对照实验，确认阻塞窗口归属（tty 回显 vs 驱动 RX 关闭）。
3. H-07 长稳：30 min 周期命令 + `free` 采样。
4. H-02：断电冷启动（需要用户配合断电）。
