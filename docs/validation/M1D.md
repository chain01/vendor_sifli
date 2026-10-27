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

### 1.6 批次 B：UART 分层测量（H-06，未通过但已定位）

测量镜像 `configs/uarttest`（1 Mbaud）与 `configs/uarttest115`（115200）：无 shell，
init 任务就是唯一的 `/dev/console` 读者，帧协议带序号/CRC，收完即报分层计数。

| 观测 | I-cache 关 | I-cache 开 |
| --- | --- | --- |
| USART ISR 平均 | 339 µs | **36 µs** |
| USART ISR 最长 | 877 µs | 158 µs |
| 其中 `uart_recvchars()` | 227 µs | 16 µs |
| RX 中断最长关闭窗口 | ~88 µs | **5.9 µs** |
| 18 B 突发（raw） | 收到 1 B，`ore=1` | 收到 7 B，`ore=5` |
| 逐字节慢送 | 18/18，`ore=0` | 18/18，`ore=0` |

结论：

1. 丢字在**硬件层**（`ore` 增长），不是 ring、不是行规程：单消费者、无回显、
   `swdrop=rdr-app=0` 时数据一样丢。
2. 根因是**中断服务时间远大于字节时间**（1 Mbaud = 10 µs/字节）。
3. I-cache 是最大单因子（约 9.5×）：代码在 SPI NOR 上 XIP，缓存关闭时每次中断
   都要从外存取指。`CONFIG_SF32_ICACHE` 只在测量镜像启用，正式镜像未改。
4. 36 µs 仍不够，1 Mbaud 需要把中断降到 <10 µs（`.ramfunc` 或减少每字节工作）。

顺带确认的一条事实：`uart_register()` 给 console 默认置
`ECHO|ICANON|ISIG` + `ICRNL` + `OPOST|ONLCR`（实测 `lflag=0x000b`、`iflag=0x0100`、
`oflag=0x0005`），二进制帧在到达应用前就被回显并按行缓存；测量镜像用
`tcsetattr` 切 raw 并打印原始标志，避免把行规程算成驱动丢字。

**H-06 状态：FAIL（已定位，未修复）。** 1 MiB 双向长跑尚未完成：目标在满速
持续输入下会被中断占满，仪器需要用兜底退出才能出报告，两次 115200 尝试中一次
完成（FAIL）、一次只回启动横幅。仪器稳定性和中断优化分别列为下一批的两项。

### 1.7 `.ramfunc` 尝试失败（记录）

把 `sf32_interrupt` 等放进 `.ramfunc` 后首帧即触发
`spin_lock_irqsave_nopreempt`（`arm_hardfault.c:186`）断言，已回退；
`SF32_RAMFUNC` 宏保留但未使用，需要先评审 NuttX 对 RAM 驻留 ISR 的假设。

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
| H-06 1 MiB 回环 | **FAIL（已定位）** | 硬件 ORE 在单消费者 raw 入口即可复现；中断耗时 340 µs（无 I-cache）/ 36 µs（有），远大于 10 µs 字节时间。见 1.6 |
| H-07 30 min 长稳 | NOT TESTED | 需要 tick 与命令循环长时间运行 |
| RX 丢字根因 | **已定位** | 中断服务时间 > 字节间隔，非 ring、非行规程；下一步按 1.6 的结论优化中断路径 |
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

### 1.11 仪器真机验证与优化变量（2026-10-27）

在修好 B1–B4 后，用同一套判定在真机上跑了两档速率。**两档都是 FAIL，但失败层不同**：

| 速率 | 镜像 | payload | swdrop | ore | ISR 最长 | 结束原因 |
| --- | --- | --- | --- | --- | --- | --- |
| 1 Mbaud，无优化 | `10a94590` | 0/16384 | 8322 | 3842 | 1455 µs | deadline |
| 1 Mbaud，-Os | `8793328a` | 0/16384 | 14774 | 1603 | **551 µs** | deadline |
| 115200，-Os | `071a7e6f` | 384/65536 | 12451 | **0** | **18 µs** | quiet |

结论（每档都是这台仪器测出来的，不是推算）：

1. **1 Mbaud 的接收服务跟不上**：优化后 ISR 最长仍有 551 µs。注意这**不能**直接
   与 10 µs 字节时间相除得出"硬件必然丢包必须把整个 ISR 压到 10 µs"——整次 ISR
   可能处理多个字节、也服务 TX。能确定的只是：本轮观测到 ORE 增长，说明接收服务
   不及时；每字节服务间隔、软件消费能力与整次 ISR 时长是三个不同的量。
   路线因此改为 **RX DMA**（评审 §3），不再靠压 PIO 中断。
2. **115200 硬件层干净**：ORE = 0、ISR 18 µs、RX 关闭窗口 3.2 µs，说明接收中断
   在这个速率能跟上。剩下 19% 的丢失全部落在软件层（`swdrop = rdr - app`），
   并且一旦丢一个字节，帧解析就失步、后续无法自愈（14 次 CRC 错误、3 帧完整）。
3. **优化确实是独立变量**：同一负载下 ISR 最长值 1455 → 551 µs，
   ORE 3842 → 1603。上表第二、三行的实际编译参数是 **`-Os`**
   （`CONFIG_DEBUG_FULLOPT` 在该 CMake 路径映射为 -Os，不是 -O2）；
   归档的 -O0 数字不能当硬件上限。若要 -O2 需另配自定义优化并核对编译命令。

因此 H-06 的下一步不是继续加压，而是：
- 先修消费端/环形缓冲这条链（115200 下 swdrop 归零），再谈吞吐；
- 帧解析需要能从失步中恢复（当前会长时间锁在错误位置，产生大量 resync/CRC）。

仪器本身已验证可用：它把上面每一档都判成 FAIL 并给出分层计数，而不是判成 PASS。

### 1.12 USART1 RX DMA（批次 C，进行中）

按评审 §3 放弃“把逐字节 PIO 中断压到 10 µs”，转向循环 DMA 接收。

已落地（`chips/sf32/sf32_dmarx.c`，`CONFIG_SF32_UART_DMARX` 默认 n）：

| 项 | 值 / 来源 |
| --- | --- |
| DMAC1 基址 | `0x50081000`（register.h:443） |
| USART1 RX 请求 | `5`（dma_config.h:22），默认映射 DMA1 Channel 7 |
| 通道寄存器 | CCR/CNDTR/CPAR/CM0AR/CBSR，步长 `0x14`，首通道 +0x08 |
| 请求选择 | CSELR1/CSELR2（+0xA8/+0xAC），每通道 8 位，通道 5–8 在 CSELR2 |
| 中断 | `DMAC1_CH7_IRQn = 56` → NuttX IRQ 72（+16 系统异常） |
| 缓冲 | 2 KiB（`SF32_UART_DMARX_BUFSIZE`，1 Mbaud 下 20.48 ms） |

事件计数：`half/full/wraps/errors`，并提供 `sf32_dmarx_position(&wraps)`；
**只读 CNDTR 无法区分“追上生产者”和“已被生产者绕过”**，所以位置与回绕计数一起返回，
消费端必须按回绕差判断覆盖。

**上板状态：NOT TESTED（首次尝试即卡住，未修复）。** 镜像 `975fe59b` 启动后打印
`SF32:DMARX ready buffer=2048`，随后既没有 `pos=` 报告也没有 NSH——说明开启 DMAR 后
系统被卡住（最可能是 DMA 中断未被正确清除或 IRQ 号/挂载有误，中断风暴）。
板子已刷回正式镜像 `9c75f22a` 并确认正常进入 NSH。

因此当前**不启用**该选项，也未把它接入 NuttX serial 环形缓冲；正式 console 仍是 PIO。
下一步（按顺序、每步都要能观察到）：
1. 用 `pos=` 报告前先不使能 USART `CR3.DMAR`，只让 DMA 从 RDR 取数不成立——
   改为先只挂中断、验证 IRQ 72 能进一次并清标志；
2. 再开 DMAR，确认半满/全满事件计数增长且不风暴；
3. 最后接入 NuttX `dmarx`/`dmareceive` 路径，替换逐字节中断；
4. 之后才做短包（IDLE）、跨半缓冲/回绕、持续流与故意过载恢复的验收。

诊断镜像与配置：`configs/dmarx`（`CONFIG_SF32_UART_DMARX=y`），构建
`evidence/build-sf32lb57gy-lcd-dmarx-20261027T034606Z-896`。

### 1.13 DMA 接收接入 NuttX（console 已在 DMA 上工作）

在 §1.12 的基础上把 DMA 数据接入 NuttX 串口环形缓冲：

| 部分 | 实现 |
| --- | --- |
| 交付 | `sf32_dmarx_deliver()`：按 `wraps*size + pos` 取生产位置，写入 `dev->recv` 环形缓冲；环形满时计 `dropped`；落后超过一个缓冲时计 `overwrite` 并显式跳过（不重放过期数据） |
| 短包 | `CR1.IDLEIE`（bit 4，SDK usart.h:45）+ ISR 清 `IDLECF` 后交付；否则 31 字节那种突发在跨过半满边界前不会被交付 |
| 归属 | `DMAR` 置位后 ISR 不再读 RDR（会偷走 DMA 字节），只处理 IDLE/错误 |
| 启动 | `arm_serialinit()` 注册设备后启动 DMA；启动失败 `PANIC()`，不降级冒充成功 |

板上验证（镜像 `3fdde74b`）：

```
SFBL
SF32: USART1 receive on DMA (2048 byte ring)
NuttShell (NSH)
nsh> uname -a
NuttX 0.0.0 b4422404 Oct 27 2026 12:51:46 arm sf32lb57gy-lcd
```

`uname -a` 只有 9 字节，没有跨任何半满/全满边界，所以这条同时证明 **IDLE 短包路径**
生效。证据：`evidence/hw-dmarx-20261027/console-over-dma.txt`。

**注意边界**：这证明"console 输入可以走 DMA 并正常工作"，**不等于** H-06 通过。
H-06 仍需在 DMA 路径上重跑双向各 1 MiB 的序号/CRC 数据，并覆盖跨半缓冲、回绕、
持续流和故意过载恢复；`dropped/overwrite` 计数要在那些场景里读出来。
另外 `CONFIG_SF32_UART_DMARX` 目前只在该诊断镜像启用，正式 `configs/nsh` 仍是 PIO。

### 1.14 在 DMA 路径上测量 1 Mbaud（进展与新的瓶颈）

仪器镜像增加 `configs/uarttest-dma`（1 Mbaud + `CONFIG_SF32_UART_DMARX=y`），
与 PIO 版同负载对比，16 KiB / 128 B 帧：

| 接收路径 | payload | swdrop | ore | ISR 最长 | 结论 |
| --- | --- | --- | --- | --- | --- |
| PIO（-Os，`8793328a`） | 0 / 16384 | 14774 | 1603 | 551 µs | 硬件溢出，整帧无法存活 |
| DMA，环形 256 B（`1109879f`） | 128 / 16384 | 36272 | **0** | 496 µs | 硬件不再溢出；环形被一次半满交付冲垮 |
| DMA，环形 2048 B（`6b73e30`） | 1792 / 16384 | 34224 | **0** | **2658 µs** | 逐字节 `peek` 拷贝把 ISR 拉长到超过缓冲补充时间 |
| DMA + `memcpy` 交付（`50ff7a23`） | 1920 / 16384 | 34224 | **0** | **496 µs** | 拷贝不再是瓶颈；剩余丢失仍在"交付批次 vs 消费速度" |

确定的结论：

1. **DMA 解决了硬件侧问题**：三档 DMA 运行 `ore` 全为 0，而 PIO 在同样负载下
   ORE 1603。接收服务不及时这条已经消除。
2. **`swdrop` 现在是软件侧丢失**（它等于 `rdr_reads - app`，DMA 模式下 `rdr_reads`
   就是"交付进环的字节"）。34224 字节的量级说明：一次半满事件交付 1024 B 时，
   环形已有大量未消费数据 → 溢出。
3. **ISR 里做批量拷贝的代价可测**：逐字节 `peek` 760 µs 级（2658 µs 那次），
   换 `memcpy` 后降到 496 µs。496 µs 仍然偏高（1024 B 拷贝本应 ~10 µs），
   说明还有很大优化空间，但已不再主导。

下一步（按这个顺序，每步都有可观测判据）：
1. 把"每事件一次大交付"改成**按环形剩余空间分片交付**，即一次事件里只搬到环满，
   剩余留在 DMA 缓冲并立即再次触发交付（避免 1024 B 硬塞进小环）；
2. 或把交付移出 ISR（工作线程从 DMA 缓冲取数），ISR 只记游标；
3. 复核 496 µs 的来源（`memcpy` 实现/缓存状态），目标是把交付降到 50 µs 以内；
4. 之后再跑 16 KiB → 1 MiB，并要求 `swdrop=0`、没有帧缺口。

**H-06 状态不变：FAIL。** 但失败层已经从"硬件溢出"移到"软件交付/消费"，
这正是换 DMA 的目的。

### 1.15 DMA 交付仍不完整：数据进了环，应用读不到（下一处要查的点）

在 §1.14 之后又修了两处真实缺陷，但 1 Mbaud 与 115200 都仍失败：

| 修复 | 内容 |
| --- | --- |
| 生产位置的单位 | `wraps` 在半满**和**全满都自增，所以每次代表 `size/2`（1024 B）不是 `size`。原来按 `wraps*size` 计算，生产位置被高估一倍，交付了**根本没到达的数据**（这也是早期 `swdrop` 超过发送量的原因） |
| 交付分片 | 一次中断只搬 `SF32_UART_DMARX_SLICE`（默认 1024 B）并受环形剩余空间限制，剩余留在 DMA 缓冲，由 `sf32_rxint(enable)` 在 tty 层"有空间了"时续传 |

最新两组（DMA，16 KiB / 128 B 帧；115200 用 64 KiB）：

| 速率 | payload | swdrop | ore | ISR 最长 |
| --- | --- | --- | --- | --- |
| 1 Mbaud（`94bf82b4`） | 2560 / 16384 | 16048 | 0 | 492 µs |
| 115200（`621daff2`） | 2816 / 65536 | 52767 | 0 | **19.4 µs** |

关键观察：115200 下硬件完全健康（`ore=0`、ISR 19.4 µs、无帧时序压力），
但**应用只读到了 2.8 KB，而环里被交付了约 55 KB**。也就是说问题不再是速率、
不是硬件、也不完全是分片，而是"交付进环的字节应用取不走"——环几乎一直处于满状态。

下一步必须用**内容可核对的路径**定位，而不是继续调参：
1. 在测量镜像里加一个"环内容自检"：向 `/dev/console` 发已知序列，检查应用读到的
   字节是否严格等于发送序列（能一次区分重复交付、跳过交付、以及根本没读）；
2. 核对 `uart_read` 在本板上的实际返回长度分布（是否每次只有少量字节、是否频繁
   `-EAGAIN`），确认消费端是否被 `read()` 语义限制；
3. 再核 `sf32_dmarx_deliver()` 在 `rxint(enable)` 里被调用的频次，确认续传路径真的
   在跑（当前没有计数）。

**H-06 状态：FAIL。** 硬件层已经干净（ORE 恒 0），剩余问题明确落在"DMA→环→应用"
的交付链上。

### 1.17 交付计数把问题锁定在消费端调度（不是 DMA）

修好配置条件后，115200 上的交付计数终于可信（32 KiB / 128 B 帧）：

| 计数 | 值 | 含义 |
| --- | --- | --- |
| `dcalls` | 1613 | 交付被调用（DMA 事件 + rxint 续传），链路是通的 |
| `drxint` | 1530 | 续传路径确实在工作 |
| `dfull` | 56 | 交付因**环形满**而停止的次数 |
| `dmaovr` | 36 | 落后整整一个 DMA 缓冲、被迫跳过的次数 |
| `dma` / `app` | 37167 / 12069 | 交付进环 vs 应用真正取走 |
| `rdcalls` / `rdeagain` | 445 / 392 | 应用 `read()` 次数 / 其中空返回次数 |

把环形从 1024 提到 4096、分片降到 512 之后，`dfull` 只从 69 降到 56，`app` 只从
10 KB 升到 12 KB。**决定性观察**：整个 7.2 s 里应用只调用了 445 次 `read()`
（约 62 次/秒），说明消费任务本身被拖慢了，而不是 DMA 供数不足——`dcalls` 1613 次、
`dmaovr` 36 次都表明数据一直在来。

下一步是一次**独立的小实验**（不再猜）：在同一个镜像里测
① `read()` 单次耗时的分布（从进入 read 到返回的周期数）；
② 把应用侧处理（CRC 校验）临时关掉、只读不解析，看 `app` 是否立刻跟上；
以此判定慢在 `read()` 语义/调度，还是慢在应用自身的每字节处理。
只有这一个量测清楚之后，才谈把 1 MiB 跑通。
