# M1B 验证记录（实板启动）

- 日期：2026-10-26
- 阶段：M1B（启动入口、数据初始化、栈/堆、异常/IRQ、早期输出）
- 镜像：`evidence/hw-m1b-boot-20261026/nuttx-m1b.bin`
  SHA-256 `cf80ba2f0cffd838a5ec44a5e996d0dbcd319ef1285d69074e7bab2defb494fb`
- 结论：**BOOT57 = PASS（到 `up_idle`，3/3 复位一致）**；NSH57 = NOT TESTED（无 tick、无 console）

---

## 1. 串口启动日志

`evidence/hw-m1b-boot-20261026/console-first-boot.log`（COM33，1 Mbaud，RTS 复位）：

```
SFBL

SF32:P cr1=1000000d brr=00000030 isr=000004c0

SF32:M1B entry
SF32:M1B data ready
SF32:M1B nx_start
```

三次独立 RTS 复位（`boot-run-1..3.log`）输出完全一致，均为 112 字节。

阶段含义：

| 标记 | 含义 | 证明 |
| --- | --- | --- |
| `SFBL` | 引导器自己的横幅 | 引导器运行、串口链路正常 |
| `SF32:P ...` | `__start` 里强制打开 USART1 并打印 CR1/BRR/ISR | 我们的镜像已执行；USART1 已被引导器配置 |
| `SF32:M1B entry` | 向量/MSP/PSP/FPU/VTOR 设置完成 | 启动契约成立 |
| `SF32:M1B data ready` | `.bss` 清零、`.data`/`.ramfunc` 搬运完成 | LMA/VMA 与 `_eronly` 正确 |
| `SF32:M1B nx_start` | 即将进入内核 | 交给 `nx_start()` |

## 2. 调试器证据（J-Link）

运行中的内核状态（`registers.txt` 记录完整读数）：

| 项目 | 值 | 结论 |
| --- | --- | --- |
| `PC` | `0x12215816`（`up_idle`） | 已进入 IDLE 循环 |
| `VTOR` | `0x12200000` | 我们的向量表已安装 |
| `MSP` | `0x20000b50` | 中断栈（`.bss` 内 2 KiB） |
| `PSP` | `0x20003bf8` | 线程栈（IDLE 栈） |
| `MSPLIM` / `PSPLIM` | `0` / `0` | 已清零 |
| `CONTROL` | `0x06` | FPCA + SPSEL=1（线程模式用 PSP） |
| `CFSR` / `HFSR` | `0` / `0` | 无 fault |

在 `up_idle` 下断点，每次启动都命中。

## 3. 本轮定位并修复的启动缺陷

**现象**：镜像写入后串口只有 `SFBL`，无任何 NuttX 输出；加“复位灯塔”也不重启。

**定位**（J-Link 断点 + 单步）：

```
断点落在 reset 向量 0x122004B8:  SP = 0x20003c60  MSPLIM = 0x20040000  IPSR = 0
单步一条 push {r3, lr}:          SP = 0x20040000  IPSR = 3 (HardFault)
                                 CFSR = 0x00100000 (STKOF)  HFSR = 0x40000000 (FORCED)
```

**根因**：SFBL 引导器移交时留下 `MSPLIM = 0x20040000`（它自己的 RAM 栈限），
而应用初始 MSP 是 `0x20003c60`。ARMv8-M 在**每次 SP 更新**时检查 MSPLIM，
因此 NuttX 通用向量跳板的第一条 `push {r3, lr}` 就 STKOF。

**修复**：

- `nuttx/arch/arm/src/arm_m/arm_vectors.c`：`start()` 改为 naked 函数，第一条指令
  清 `MSPLIM/PSPLIM`，再调用 `arm_initialize_stack()`、跳到 `__start`。
- `chips/sf32/sf32_start.c`：`__start()` 里再清一次，确保状态由本文件拥有。
- 有意识保留：`arm_initialize_stack()` 在 `CONFIG_ARMV8M_STACKCHECK_HARDWARE`
  下会重新设置限值，清零不会削弱该功能。

参考对照：SiFli 自己的 `startup_bf0_hcpu.S` 在 `Reset_Handler` 前两条就
`ldr sp, =__StackTop` / `msr msplim, r0`，做的是同一件事。

## 4. 修复后仍存在的边界

1. **没有系统 tick**：`CONFIG_SUPPRESS_TIMER_INTS=y`。内核能 idle，但不会时间片轮转，
   `sleep`/超时/`ps` 的时间字段都不可用。
2. **没有 `/dev/console`**：`CONFIG_DEV_CONSOLE` 关闭。NSH 已配置为入口，但运行时会因为
   没有控制台设备而失败；串口目前只有轮询 `up_putc`。
3. **`up_putc` 仍依赖前级配置的 USART1**（CR1 已被引导器设为 `0x1000000d`）。
   M1C 让 NuttX 自己拥有 pinmux/时钟/BRR。
4. **`SF32:P` 诊断行**只应存在于 bring-up 阶段，M1C 引入真正的串口驱动后移除。

## 5. 写入与恢复

- 写入工具：`boards/sf32lb57gy_lcd/scripts/flash-main.py`（只写 main 分区，先校验向量，
  要求 `--yes`，随后 `sftool --verify` + 独立回读比对）。
- 本轮共写入 6 次，每次回读 SHA-256 都与写入值一致。
- 恢复原厂固件：
  `flash-main.py --image main-0x12200000.bin --profile sdk --yes`
  （备份 SHA-256 `0c84487e646061cb9cb1dd0a9a6948934f1a60e449f77d10552458d36cba4311`）。
- 对照实验：写回原厂镜像后 RTS 复位，串口完整输出到 `msh />`，证明写入/复位/捕获链路正常。

## 6. 验收项状态

| ID | 状态 | 说明 |
| --- | --- | --- |
| H-01 / H-02 | 部分 | 3 次 RTS 复位进入 `up_idle`；未做 50 次、未做断电冷启动 |
| H-03..H-09 | NOT TESTED | 需要 tick 与 console |
| H-10 | 部分 | 每次写入都独立回读比对；未做保护区 hash 前后对比 |
| BOOT57 | PASS（到 IDLE） | 无 NSH 交互 |
