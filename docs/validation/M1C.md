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

> 重要修正：M1B 时我按 SDK 头注释把 DLL1 当成 192 MHz，导致 tick 慢 33%
> （`sleep 1` 实测 1.40 s）。按 `DLL1CR` 解出 144 MHz 后，`sleep 60` 实测
> 60.07 s（0.1%）。**寄存器值优先于注释。**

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

- 堆：`0x20003c60..0x20020000`，`free` 报告 total 114760 B / used 9008 / free 105752。
- `ps` 显示 3 个对象：IDLE（PRI 0，FIFO）、hpwork（PRI 192，等信号量）、
  nsh_main（PRI 100，Running）。优先级与配置一致。
- `/proc` 由 `board_app_initialize()` 挂载（`CONFIG_NSH_ARCHINIT=y` 触发），
  挂载失败会打印错误并返回错误码，不静默吞掉。

## 5. 1 Mbaud 连续接收的丢字节（已量化）

| 输入方式 | 结果（驱动计数器） |
| --- | --- |
| 一次写入 9 字节（10 µs/字节） | `rxbytes=1, ore=1` → 丢 8 字节 |
| 每次 2 字节 | 每批 `rxbytes=1, ore=1` |
| 字符间隔 ≥1 ms | 全部收到，`ore=0` |

根因（两条都成立）：

1. **SF32LB57 USART 只有单字节 RDR，没有硬件 FIFO**（`usart.h` 里没有
   RXFF/RXFT 位）。
2. NuttX 的 tty 层在收到一个字符后，会在**关闭 RX 中断**的情况下做回显和行编辑，
   这段时间长于 1 Mbaud 下的 10 µs 字符间隔，于是后续字节溢出。

计数器（`g_sf32_usart1_rxbytes/ore/fe/ne/pe`）常驻在 `.bss`，可用调试器读取，
后续也可以挂到 `/proc`：这是 H-06“溢出可观察”的基础。

**对使用的影响**：人工输入、以及按字符间隔发送的自动化（`console-capture.py
--char-delay 0.002`）无丢字节；一次性粘贴长行会丢字节。
**不在 M1C 用 DMA 掩盖**：验收文档明确要求先证明最小中断路径正确，DMA/回环吞吐
属 M1D 的专门测试入口。若最终要求 1 Mbaud 连续无丢，需要 RX DMA 或让 tty 层在
回显期间保持 RX 中断使能，二者都要单独评审。

## 6. 本轮新增/修改的驱动边界

| 项目 | 状态 |
| --- | --- |
| USART1 波率/帧格式 | **驱动自己配置**（CR1.M/PCE/PS、CR2.STOP、BRR） |
| USART1 中断 | RXNE + 错误（CR3.EIE），NuttX IRQ 75，`irq_attach` |
| `/dev/console` / `/dev/ttyS0` | 已注册（`arm_serialinit`） |
| TX | 中断缓冲 + `txint`，`send()` 只写 TDR |
| **PA18/PA19 pinmux** | **仍沿用引导器配置**（实测 pad=0x4F01，FSEL=1=DED_USART1_RXD/TXD）。原生 pinmux 驱动列入 M1D |
| `up_putc` | 保留为 PANIC/早期路径的轮询出口 |

## 7. 验收项

| ID | 状态 | 说明 |
| --- | --- | --- |
| H-01（50 次 RTS） | 部分 | 本轮 3 次 + M1B 4 次，全部进入 NSH/IDLE |
| H-02（10 次断电冷启动） | NOT TESTED | 未做真正断电 |
| H-03（命令 100 轮） | 部分 | 单轮 `uname/free/ps/echo/sleep` 通过 |
| H-05（60 s tick ≤1%） | **PASS** | 60.07 s / 60 s = 0.1% |
| H-06（1 Mbaud 1 MiB 回环） | NOT TESTED | 需专用测试入口；连续接收限制见第 5 节 |
| H-07/H-08/H-09 | NOT TESTED | 长稳、栈水位、异常注入属 M1D |
