# M1C 验证记录（SysTick + 原生串口 + NSH）

- 日期：2026-10-26
- 阶段：M1C（固定时钟、SysTick、最小原生 UART 下半部、NSH）
- 镜像：`evidence/hw-m1c-nsh-20261026/nuttx-m1c.bin`
  SHA-256 `bfa3983ee40e85e09367c3b354f7e497594e8c437378846f59877a45a52594e7`
- 结论：**NSH57 首轮 PASS**（交互式命令、`free`、`ps`、tick 精度均实测）；
  1 Mbaud 连续背靠背输入的丢字节问题已量化并归因（见第 5 节）。

---

## 1. 启动与命令日志

`nsh-command-matrix.log`（COM33，1 Mbaud，RTS 复位）：

```
SFBL

SF32:P cr1=1000000d brr=00000030 isr=000004c0

SF32:M1B entry
SF32:M1B data ready
SF32:M1B nx_start
SF32:M1C board_app_initialize reached, /proc mounted

NuttShell (NSH)
nsh> uname -a
NuttX 0.0.0 cfe582db Oct 26 2026 15:35:25 arm sf32lb57gy-lcd
nsh> free
      total       used       free    maxused    maxfree  nused  nfree name
     114760       9008     105752       9368     105752     25      1 Umem
nsh> ps
  PID GROUP PRI POLICY   TYPE    NPX STATE    EVENT     SIGMASK            STACK COMMAND
    0     0   0 FIFO     Kthread   - Ready              0000000000000000 0004072 CPU0 IDLE
    1     0 192 RR       Kthread   - Waiting  Semaphore 0000000000000000 0004024 hpwork 0x200003c0 0x20000408
    2     2 100 RR       Task      - Running            0000000000000000 0004048 nsh_main
nsh> echo hello-sf32
hello-sf32
nsh> sleep 1
nsh>
```

三次独立 RTS 复位（`m1c-boot-1..3.log`）均进入提示符并成功执行 `free` / `ps`。

## 2. 时钟（实测，不是假设）

| 项目 | 值 | 来源 |
| --- | --- | --- |
| `HPSYS_RCC.CSR.SEL_SYS` | 3 = `RCC_SYSCLK_DLL1` | J-Link 读寄存器 |
| `HPSYS_RCC.DLL1CR` | `0x8203BA55`，STG = 5 | J-Link 读寄存器 |
| DLL1 频率 | `5 × 24 MHz + 24 MHz` = **144 MHz** | SDK 公式 `DLL_STG_STEP/DLL_MIN_FREQ` |
| `HPSYS_RCC.CFGR.HDIV` | 1 | J-Link 读寄存器 |
| **HCLK** | **144 MHz** | 上述 + tick 独立验证 |
| USART1 内核时钟 | 48 MHz（`BRR = 0x30` @ 1 Mbaud） | 运行中读寄存器 |
| USART1 `CR1`（setup 后） | `0x1000002D` = M=10（8 位）+ RXNEIE + UE/RE/TE | 运行中读寄存器 |

> 重要修正：M1B 时我按 SDK 头注释把 DLL1 当成 192 MHz，导致 tick 慢 33%
> （`sleep 1` 实测 1.40 s）。按 `DLL1CR` 解出 144 MHz 后，`sleep 60` 实测
> 60.07 s（0.1%）。**寄存器值优先于注释。**
>
> `CR1` 的 M 字段是两位编码（`bf0_hal_uart.h`：6B=00、7B=01、8B=10、9B=11）。
> 评审 R2 指出原实现"清零 M"实际选的是 6 位；现在显式写 `M=10`，
> 运行中读回 `CR1=0x1000002D` 确认。

## 3. 系统 tick

- `CONFIG_TIMER=y / CONFIG_TIMER_ARCH=y / CONFIG_ARMV8M_SYSTICK=y`，
  `CONFIG_USEC_PER_TICK=1000` → `CLK_TCK = 1000`。
- `up_timer_initialize()`（`chips/sf32/sf32_timer.c`）预置 reload
  `144000000/1000 - 1`，然后交给通用 `systick_initialize(true, 144 MHz, -1)`。
- 只有一套 tick：没有 HAL tick、没有第二个 SysTick 处理函数。

| 测试 | 期望 | 实测 | 误差 |
| --- | --- | --- | --- |
| `sleep 1` | 1.00 s | 1.07 s | 含 ~0.07 s 命令开销 |
| `sleep 3` | 3.00 s | 3.06 s | 同上 |
| `sleep 5` | 5.00 s | 5.07 s | 同上 |
| **`sleep 60`** | **60.00 s** | **60.07 s** | **0.1%** |

（H-05 要求 60 s 窗口误差 ≤1%。本轮用主机墙钟测量，满足；“UART 活动期间持续调度”
仍属 M1D 的长稳测试。）

## 4. 内存与任务

- 堆：`0x20003fb8..0x20020000`，`free` 报告 total 114760 B / used 9008 / free 105752。
  （初始 MSP 与堆起点是 **`0x20003fb8`**；M1B 镜像较小，当时是 `0x20003c60`，
  评审指出不应沿用旧值。）
- IRQ 栈：`g_intstackalloc = 0x200006a8`，`g_intstackalloc + 2048 = 0x20000ea8`。
  运行中读回 **`MSPLIM = 0x200006a8`**，即 NuttX 设置的 IRQ 栈下界生效
  （修复前被 BSP 二次清零成 0，见评审 R4）。
- `ps` 显示 3 个对象：IDLE（PRI 0，FIFO）、hpwork（PRI 192，等信号量）、
  nsh_main（PRI 100，Running）。优先级与配置一致。
- `/proc` 由 `board_app_initialize()` 挂载（`CONFIG_NSH_ARCHINIT=y` 触发）；
  挂载失败时保存 `errno`、返回负 errno 并打印错误（评审 R8）。

## 5. 1 Mbaud 连续接收的丢字节（已量化，仍未解决）

| 输入方式 | 结果（驱动计数器） |
| --- | --- |
| 一次写入 9 字节（1 Mbaud） | `rxbytes=1, ore=1` → 丢 8 字节 |
| 一次写入 3 字节（1 Mbaud） | 回显 `ac`（丢中间的 `b`） |
| **一次写入 3 字节（115200）** | **回显 `ac`，仍然丢字** |
| 字符间隔 ≥1 ms | 全部收到，`ore=0` |

115200 实测（评审要求复验）：`BRR = 0x1A1`（= 417 → 48 MHz/417 = 115.1 kbaud），
证明 `sf32_setup()` 确实生效。

**按评审意见收紧结论**：115200 **未消除**本次短串输入的终端缺字；
现有材料没有相同 payload、相同发送节奏、重复次数、RX/ORE/TX 计数和序号/CRC 的
双速率对照，因此**尚未量化改善幅度，也不能把损失严格归因到 RX**。
"丢失与 tty 回显字节数成正比"只是当前假设，不是结论。

因此：**1 Mbaud 保持为默认**（与板级基线一致），115200 不作为已验证的缓解手段。
驱动内置计数器 `g_sf32_usart1_rxbytes/ore/fe/ne/pe` 常驻 `.bss`，
可用调试器读取（H-06 的"溢出可观察"基础）。

按验收文档要求，本轮**不用 DMA 掩盖**。已知事实仅两条：USART 只有单字节 RDR、
无 FIFO；tty 层在行编辑路径中存在关闭 RX 的时刻。M1D 需要：
**raw/no-echo + 带序号数据**区分 RX、TX/回显与主机发送三个环节，
再测最长中断屏蔽时间。逐字延时发送不计作 H-06 通过。

## 6. 本轮新增/修改的驱动边界

| 项目 | 状态 |
| --- | --- |
| USART1 波率/帧格式 | **驱动自己配置**（CR1.M=10 → 8 位、CR2.STOP、BRR） |
| USART1 中断 | RXNE + 错误（CR3.EIE），NuttX IRQ 75，`irq_attach` |
| `/dev/console` / `/dev/ttyS0` | 已注册（`arm_serialinit`） |
| TX | 中断缓冲 + `txint`；`up_putc` 与 TX ISR 的 TXE 检查+写入已原子化（评审 R5） |
| 早期初始化顺序 | `arm_earlyserialinit()` 移到 `.bss/.data/.ramfunc` 之后，并带运行期不变量检查（评审 R1） |
| **PA18/PA19 pinmux** | **仍沿用引导器配置**（实测 pad=0x4F01，FSEL=1=DED_USART1_RXD/TXD）。评审认定这是**原生 console 初始化欠账**，M1D 补两脚 |
| 诊断探针/阶段标记 | 已移到 `CONFIG_SF32_EARLY_DEBUG`（默认 n；本 defconfig 为 bring-up 打开） |

## 7. 验收项

| ID | 状态 | 说明 |
| --- | --- | --- |
| H-01（50 次 RTS） | 部分 | **M1C 镜像 3 次** RTS 复位进入 NSH（M1B 的 4 次到 IDLE 属另一阶段，不合并计数）；未达 50 次 |
| H-02（10 次断电冷启动） | NOT TESTED | 未做真正断电；对 R1 尤其关键 |
| H-03（命令 100 轮） | 部分 | 单轮 `uname/free/ps/echo/sleep` 通过，未做 100 轮 |
| H-05（60 s tick ≤1%） | **部分/初步** | `sleep 60` = 60.07 s 是主机墙钟单次观察；未做外部参考 + 3 次重复 + UART 活动期间持续调度 |
| H-06（1 Mbaud 1 MiB 回环） | **已有失败证据** | 连续输入丢字节已实测（第 5 节）；1 MiB 专用回环未测 |
| H-07/H-08/H-09 | NOT TESTED | 长稳、栈水位、异常注入属 M1D |
| H-10 | 部分 | 每次写入都回读比对；保护区 hash 前后对照未做，逐次原始记录未归档到评审包 |
