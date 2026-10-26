# SF32LB57GY LCD 启动契约（M0）

本文件记录 COM33 上这块 SF32LB57GY LCD 板的引导链、镜像协议、内存、中断、时钟、
UART 与恢复路径，并区分**已经实测**、**本板配置快照**、**固定 SDK 源码**和**尚未确认**。

写这份文件的目的不是给出一套“看起来能用”的地址，而是让 M1B 实板启动时的每一个依赖
都有出处、有归属（引导器提供 / NuttX 设置）、有未确认项清单。

> 状态标记
> - `实测`：本板 + 本机串口/工具的实际观测，附证据路径。
> - `配置快照`：本板现有工程的配置文件/工具快照，未经 Flash 读回验证。
> - `SDK 源码`：固定参考快照 `references/SiFli-SDK`（`d0a932f8b6c26b69b669b8a4a2be1e13eace69b7`）中的源码事实。
> - `推断`：由上述材料推导，未被板上行为证实。
> - `未确认`：没有足够证据，**不得**当作已实现行为使用。

---

## 1. 结论摘要

| 项目 | 结论 | 级别 |
| --- | --- | --- |
| 应用候选装载地址 | `0x12200000`，2 MiB 分区 | 配置快照 |
| 镜像形态 | 原始二进制，向量表在镜像偏移 0 | 配置快照 + 推断 |
| FTAB 是否必须一起更新 | 必须（引导器从 FTAB 取 base/xip_base/length） | 推断（源码） |
| 引导器跳转约定 | `LDR SP,[dest]; LDR PC,[dest+4]`，不设 VTOR、不清 SysTick | SDK 源码 |
| 本板引导器是否就是该源码版本 | 未确认 | 未确认 |
| 向量表地址/对齐 | `0x12200000`，512 字节对齐（122 项 = 488 字节） | 本文件设置，静态核对通过 |
| 初始 MSP | `0x20003c60`（`_ebss` 之后 4 KiB IDLE 栈顶），8 字节对齐 | 静态核对通过 |
| HCPU 安全/非安全态 | 未确认 | 未确认 |
| HCLK | 固件日志报告 240 MHz，未用仪器测量 | 实测（日志） |
| USART1 内核时钟 | 未确认；本轮不写 BRR | 未确认 |
| SysTick 进入应用时的状态 | 未确认；本轮入口显式关闭 | 未确认 |
| HCPU 可用 RAM | `0x20000000..0x2006fc00`（ptab），本轮只用前 256 KiB | 配置快照 |
| 首次上板前的 Flash 备份 | **未完成** | 未确认 |

**一句话**：构建契约已经静态闭合，**上板契约仍未闭合**。镜像可以构建、可以静态核对，
但还不能安全写入 Flash。

---

## 2. 启动链

```
上电 / RTS 复位
  → HPSYS ROM（0x00000000，64 KiB，mem_map.h HPSYS_ROM_SIZE）
  → 片上 Flash 引导器 SFBL @ 0x12010000（64 KiB，flash_board.py 白名单）
      · 从 FTAB @ 0x12000000 读取 sec_configuration
      · 选择 CORE_HCPU 的镜像表项
      · run_img(dest):  LDR SP,[dest]; LDR PC,[dest,4]        ← SDK 源码
  → HCPU main @ 0x12200000（向量表 + .text，XIP）
      · NuttX __start()：屏蔽中断 → 清 BASEPRI → 关 SysTick → 设 VTOR
        → FPU → 清 .bss → 搬 .data → nx_start()
```

证据：

- `research/board/source-baseline/flash.json`：现有固件写 `main.bin @ 0x12200000`、`ftab.bin @ 0x12000000`。
- `research/board/source-baseline/flash_board.py`：白名单 `0x12200000 main.bin (<=0x200000)`、`0x12000000 ftab.bin`、`0x12010000 bootloader.bin`。
- `references/SiFli-SDK/middleware/dfu/dfu.c:852`（`run_img`）、`:986`（`dfu_boot_img_in_flash`）、`:877-879`（base / xip_base 来源）。
- `references/SiFli-SDK/example/boot_loader/project/sf32lb57x/board/main.c`（引导器选择 CORE_HCPU 镜像）。

### 2.1 尚未确认

1. 板上实际引导器（`0x12010000`）的版本与 `d0a932f8` 的 `example/boot_loader` 是否一致。
2. ROM 到 SFBL 之间是否还有一次性校验（FTAB magic / 签名）之后才跳到 main。
3. 本板是否启用了 Secure Boot / 镜像加密（`DFU_FLAG_ENC`）。
4. `ftab[HCPU].base` 与 `xip_base` 是否都等于 `0x12200000`（也可能 base 是物理地址、xip_base 是别名）。

**这些必须在 M1B 之前通过读出 `0x12000000..0x12002000` 与 `0x12200000` 头部来确认。**

---

## 3. 镜像与 FTAB

### 3.1 本板分区（配置快照）

| 区域 | 范围（末地址不含） | 来源 |
| --- | --- | --- |
| FTAB | `0x12000000..0x12010000` | `flash_board.py` 白名单 |
| 引导器 SFBL | `0x12010000..0x12020000` | 同上 |
| DFU | `0x12020000..0x12080000` | `ptab.json` `DFU_FLASH_CODE` |
| DFU 下载区 | `0x12080000..0x121a0000` | `ptab.json` |
| KVDB (dfu/ble) | `0x121a0000..0x121a8000` | `ptab.json` |
| **HCPU main** | **`0x12200000..0x12400000`（2 MiB）** | `ptab.json` `main` |
| 资源 / ACPU / fs / wave | `0x12400000` 起 | `ptab.json` |

**`0x12020000` 在本板是 DFU，不是应用入口。** 通用 SDK 示例的默认地址不能用于本板。

### 3.2 FTAB 结构（SDK 源码 + 计算，未读回验证）

来源：`references/SiFli-SDK/middleware/dfu/dfu.h`

```c
struct sec_configuration {
    uint32_t magic;                      /* +0x0000, SEC_CONFIG_MAGIC = 0x53454346 */
    struct flash_table ftab[16];         /* +0x0004, 16 x 16 B = 0x100 */
    uint8_t sig_pub_key[294];            /* +0x0104 */
    uint8_t padding[32];
    uint8_t reserved[...];               /* 对齐到 0x1000 */
    struct image_header_enc imgs[14];    /* +0x1000, 每项 = sizeof(image_header_enc) */
    struct image_header_enc *running_imgs[4];
};

struct flash_table  { uint32_t base, size, xip_base, flags; };
struct image_header_enc {
    uint32_t length; uint16_t blksize; uint16_t flags;
    uint8_t key[32]; uint8_t sig[256]; uint8_t ver[20];
    uint8_t reserved[256 - 32 - 8 - 20];   /* = 196 */
};                                          /* 合计 512 B */
```

推导（`推断`，M1B 需读回核对）：

- `sizeof(image_header_enc)` = 512 B（`DFU_SIG_SIZE` = 256）。
- HCPU 镜像索引 = `DFU_FLASH_IMG_HCPU(4) - DFU_FLASH_IMG_LCPU(2)` = 2，
  所以 HCPU 表项在 `FLASH_TABLE_START + 0x1000 + 2*512 = 0x12001400`。
- `sec_configuration` 实际占用约 0x2C10，远小于 64 KiB 的 FTAB 分区。

### 3.3 对 NuttX 的含义

- 引导器只按 FTAB 的 `base/xip_base` 和 `imgs[].length` 决定跳到哪里、跳多长。
  因此**只写 main、不更新 FTAB 的 length（和启用安全启动时的 sig）是不完整的更新**。
- `image_header_enc.flags` 若带 `DFU_FLAG_ENC`，main 的内容是密文，
  NuttX 镜像必须以明文写入并由 FTAB 描述加密属性，或保持该标志关闭。
  本轮**无法判断**本板属于哪种情况。
- 现有 `flash_board.py` 只写 main + ftab，说明该流程的上游工具会重新生成 ftab。
  本仓库没有重新生成 ftab 的能力，**所以本轮的 nuttx.bin 不能被直接送入旧烧录脚本**。

---

## 4. 入口、向量与 MSP

### 4.1 引导器提供的进入状态（SDK 源码，`推断`适用于本板）

```c
void run_img(uint8_t *dest) {
    __asm("LDR SP, [%0]" :: "r"(dest));      /* MSP = vector[0] */
    __asm("LDR PC, [%0, #4]" :: "r"(dest));  /* PC  = vector[1] */
}
```

即：引导器**只**设置 MSP 与 PC，**不**设置 VTOR、**不**关闭 SysTick、
**不**清理 BASEPRI / PRIMASK / NVIC pending、`不`保证 FPU 已使能。

### 4.2 NuttX 自己设置的部分（本轮实现）

| 项目 | NuttX 行为 | 文件 |
| --- | --- | --- |
| 向量表位置 | `_vectors` 位于 `.text` 起始 = `0x12200000`，`KEEP(*(.vectors))`，512 B 对齐 | `boards/sf32lb57gy_lcd/scripts/ld.script` |
| VTOR | `__start()` 与 `up_irqinitialize()` 各写一次 `SCB->VTOR = _vectors` | `chips/sf32/sf32_start.c`, `sf32_irq.c` |
| 入口 | `ENTRY(__start)`；向量[1] 指向 ARMv8-M 通用 `start()`，它调用 `arm_initialize_stack()` 后跳 `__start` | 静态核对通过 |
| 初始 MSP | `_vectors[0] = _ebss + CONFIG_IDLETHREAD_STACKSIZE` = `0x20003c60`，8 B 对齐 | 静态核对通过 |
| 中断屏蔽 | 入口 `cpsid i`；随后 `msr basepri, #0`（防止前级遗留 BASEPRI 永久屏蔽） | `sf32_start.c` |
| SysTick | 入口显式 `SYST_CSR=0`、`SYST_RVR=0`、`SYST_CVR=0`、置 `PENDSTCLR` | `sf32_start.c` |
| NVIC | `up_irqinitialize()` 关闭全部 106 条线并清 pending | `sf32_irq.c` |
| 向量项数 | 16 + 106 = 122（NR_IRQS），`ARMV8M_PERIPHERAL_INTERRUPTS` = 106 | `chips/sf32/include/irq.h` |
| 优先级 | 3 bit（step 0x20）：MAX 0x00 / DEFAULT 0x80 / MIN 0xe0；SVCall 0x60；PendSV 0xe0 | `chips/sf32/include/irq.h` |

### 4.3 尚未确认

1. **安全态**：CPU 进入 main 时是 Secure 还是 Non-secure。本轮不写 SAU、不写 VTOR_S，
   也不按 Non-secure 假设编程；若实际为 Secure 且引导器已配置 SAU，行为不变；
   若引导器切到 Non-secure，则 `VTOR` 写入的是 Secure 别名，需要改为 `VTOR_S`。
   → M1B 需读 `SCB->AIRCR`/`0xE000ED08` 实际值与 `DHCSR`/启动日志确认。
2. **FAULTMASK**：入口未显式清除（只清 PRIMASK/BASEPRI）。若前级留下 FAULTMASK，
   HardFault 会升级为 lockup。M1B 需读 `xPSR` 快照确认。
3. **向量表内容**：向量[2..13] 由 ARMv8-M 通用实现填充（`exception_common` / `exception_direct`），
   本轮没有为保留向量（7..10、13）安装处理函数；被误触发时走通用分发并报错。

---

## 5. 内存

### 5.1 芯片与分区（SDK 源码 / 配置快照）

| 区域 | 范围 | 来源 |
| --- | --- | --- |
| HPSYS RAM0（DTCM + retention） | `0x20000000..0x20020000`（128 KiB） | `mem_map.h` |
| HPSYS RAM1 | `0x20020000..0x20040000`（128 KiB） | `mem_map.h` |
| HPSYS RAM2 | `0x20040000..0x20080000`（256 KiB） | `mem_map.h` |
| HCPU RAM（ptab） | `0x20000000..0x2006fc00` | `ptab.json` |
| ACPU 预留 | `0x2006fc00..0x2007f800` | `ptab.json` |
| IPC mailbox | `0x2007f800..0x20080000`（4 × 512 B） | `mem_map.h` |
| bootloader patch code | `0x20050000..0x20060000` | `mem_map.h` |
| bootloader patch data | `0x20060000..0x20070000` | `mem_map.h` |
| PSRAM | `0x60000000`，16 MiB | `ptab.json` / `mem_map.h` |

### 5.2 本轮 NuttX 只用前 256 KiB

`ld.script` 的 `sram` = `0x20000000` + `0x40000`；`up_allocate_heap()` 的上界同样是
`0x20040000`。**有意不使用 RAM2**，原因：

- `mem_map.h` 把 `0x20050000..0x20070000` 用作 ROM 引导器 patch 的 code/data；
  应用运行期间这块是否仍然有效**未确认**，贸然当堆使用可能直接破坏引导器。
- RAM2 与 ACPU 预留、mailbox 相邻，本轮没有任何证据说明 ACPU 不会启动。

代价是可用堆从约 430 KiB 降到约 240 KiB（实测布局：heap `0x20003c60..0x20040000`）。
这是**保守取舍，不是硬件限制**；确认 patch 与 ACPU 后可以扩到 `0x2006fc00`。

### 5.3 布局与边界（静态核对，见证据目录）

| 段 | VMA | LMA | 说明 |
| --- | --- | --- | --- |
| `.text`（含 `.vectors`） | `0x12200000` | `0x12200000` | 从 XIP 执行，长度 `0x2e075` |
| `.data` | `0x20000000` | `0x1222e080` | 由 `__start` 搬运（`_eronly`） |
| `.ramfunc` | 空 | 空 | `CONFIG_ARCH_RAMFUNCS` 未启用 |
| `.bss` | `0x20000350..0x20002c60` | — | `__start` 清零；`_ebss` 8 B 对齐 |
| IDLE 栈 | `0x20002c60..0x20003c60` | — | 4 KiB，栈顶即初始 MSP |
| 堆 | `0x20003c60..0x20040000` | — | 240 KiB |
| 中断栈 | `.bss` 内 `0x20000350` 起 2 KiB | — | `arm_exception.S` 分配 |

（以上数值取自最新成功证据目录（`evidence/latest-sf32lb57gy-lcd-nsh-success.path`）；重新构建会改变
LMA 与大小，但基址与边界断言不变。段落大小会随代码变化，断言不会。）

链接脚本里的 ASSERT 覆盖：向量表在镜像基址且 512 B 对齐、`.data` LMA 在 Flash 窗口内、
`.data`/`.bss` 在 RAM 窗口内、IDLE 栈不越过 RAM 上界、剩余堆不少于 32 KiB、
RAM 窗口不越过 `0x20040000`。板级 `_Static_assert` 覆盖 Kconfig 与芯片内存表的一致性。

### 5.4 尚未确认

1. ROM 引导器 / SFBL 是否把 HPSYS RAM0 的 retention 部分用于其它目的。
2. RAM0 是 DTCM：本轮无 DMA，暂不构成限制；**一旦启用 DMA，缓冲区不能默认放在 RAM0**。
3. bootloader patch code/data 在应用运行期间是否有效（决定能否使用 RAM2）。
4. ACPU 是否会被引导器启动（决定 `0x2006fc00` 之后是否可用）。

---

## 6. 时钟与电源

| 项目 | 现状 | 级别 |
| --- | --- | --- |
| HCLK | 现有固件横幅打印 240000000 Hz；未用仪器测量，也未确认 NuttX 运行时的实际频率 | 实测（日志） |
| HXT / RC / PLL | 由引导器与出厂固件配置；本板无读数 | 未确认 |
| PMU / LDO 电压 | 同上 | 未确认 |
| MPI2 XIP 时钟与 Flash wait states | 由引导器配置；NuttX 未触碰 | 未确认 |
| USART1 内核时钟 | 未确认（SDK 可能来自 HCLK 或独立分频） | 未确认 |
| SysTick 参考时钟 | 未启用（`CONFIG_SUPPRESS_TIMER_INTS=y`） | 本轮设计 |

本轮**不做任何时钟/电源编程**：不写 PLL、不写 PMU/LDO、不改 Flash 时序。
`board.h` 中的 `BOARD_HCLK_FREQUENCY` 仅作文档值，并带 `BOARD_HCLK_CONFIRMED 0`
标记，禁止在 M1C 之前用它计算分频或 tick。

M1C 需要的输入：USART1 的 kernel clock 来源与实测频率、SysTick 可用的 core clock、
`CLK_TCK` 选型、以及 HCLK=240 MHz 的独立测量（或引导器日志）。

---

## 7. 中断与 tick

| 项目 | 现状 | 级别 |
| --- | --- | --- |
| NVIC 线数 | 106（IRQn 0..105） | SDK 源码 `register.h` |
| 有效优先级位 | 3 bit（`__NVIC_PRIO_BITS 3U`） | SDK 源码 `register.h` |
| 未接线编号 | 21..31, 40..45, 68, 77, 102, 104 | SDK 源码 |
| NuttX IRQ 编号 | `NR_IRQS = 122`，`NVIC_IRQ_FIRST = 16` | 本文件设置 |
| 保留编号处理 | 初始化时关闭并清 pending，不安装处理函数 | `sf32_irq.c` |
| 系统异常 | 仅一套实现：ARMv8-M 通用向量 + NuttX `arm_doirq` | 静态核对 |
| PendSV | 最低优先级 0xe0；`CONFIG_DEBUG_FEATURES` 下收到即 PANIC | `sf32_irq.c` |
| SysTick | **当前未启用**；入口显式关闭遗留 tick | `sf32_start.c` |
| PRIMASK/BASEPRI | 入口 `cpsid i` + `msr basepri,#0` | `sf32_start.c` |
| NVIC pending | 初始化时全部清除 | `sf32_irq.c` |

`CONFIG_SUPPRESS_TIMER_INTS=y` 是刻意的：它让 `clock_initialize()` 不去调用
`up_timer_initialize()`，从而**不需要**在 M1A 里放一个空的 SysTick 桩。
配套的 `sf32_timer_unimplemented.c` 保证任何人一旦打开 `CONFIG_TIMER_ARCH`
就会得到编译错误，而不是一个不跳的 tick。

### 尚未确认

1. 引导器离开时 SysTick 是否正在运行（本轮已强制关闭）。
2. 引导器是否留下 pending 的 NVIC 中断（本轮已清除）。
3. 是否存在 Secure 侧的 NVIC（`NVIC_NS`）配置需要同步。

---

## 8. UART / 控制台

| 项目 | 现状 | 级别 |
| --- | --- | --- |
| 引脚 | USART1，PA18=RXD，PA19=TXD | 实测（板级 `bsp_pinmux.c` + 日志） |
| 参数 | 1000000 8N1，无流控 | 实测（COM33 日志） |
| 复位方式 | RTS=True → 200 ms → RTS=False | 实测（COM33） |
| USART1 基址 | `0x50084000` | SDK 源码 `register.h` |
| 内核时钟 / BRR | 未确认；本轮**不写** | 未确认 |

本轮只提供 **轮询、只发、有限等待**的 `up_putc()` / `arm_lowputc()`：

- 不写 `CR1`、不写 `BRR`、不配置 pinmux、不接管时钟；
- 若 `CR1.UE|CR1.TE` 未置位（即前级没有把 USART1 留在可用状态），**直接丢弃该字符**；
- `TXE`/`TC` 等待都有上限（默认 200000 次读），超时即返回，不会死等。

因此“能构建出会往 UART 写字的镜像”**不等于**“串口输出正确”。
真正的串口下半部（中断收发、错误处理、BRR）是 M1C，`sf32_serial_unimplemented.c`
保证在它实现之前 `CONFIG_DEV_CONSOLE` / `CONFIG_STANDARD_SERIAL` 会让构建失败。

---

## 9. watchdog / ROM 依赖

| 项目 | 现状 | 级别 |
| --- | --- | --- |
| Watchdog 是否被引导器开启 | 未确认 | 未确认 |
| WDT 超时值 | 未确认 | 未确认 |
| ROM 调用 | 本轮**不调用任何 ROM API**（无 patch、无 flash 驱动、无 PMU 服务） | 本文件设置 |
| bootloader patch 依赖 | 本轮不依赖（也不占用其 RAM） | 本文件设置 |

若引导器开启了 watchdog，M1A 镜像在 `nx_start()` 之后可能因无喂狗而复位。
这是上板（M1B）前必须确认的项目之一；本轮无法从静态材料判断。

---

## 10. 恢复路径

首次替换应用**之前**必须完成，本轮**均未完成**：

| 步骤 | 状态 |
| --- | --- |
| 读出 `0x12000000..0x12010000`（FTAB）并保存 SHA-256 | 未完成 |
| 读出 `0x12010000..0x12020000`（引导器）并保存 SHA-256 | 未完成 |
| 读出 `0x12200000..0x12400000`（现有 main）并保存 SHA-256 | 未完成 |
| 记录可用的 `sftool` 版本（`~/.sifli/tools/sftool/0.2.5`）与 SDK 包 | 未完成 |
| 确认写区白名单与失败恢复步骤 | 未完成（脚本已有白名单，但未跑过写回验证） |

**在这些完成之前，任何情况下不要把本轮生成的 `nuttx.bin` 送入旧烧录脚本。**

---

## 11. M1B 需要的输入（清单）

1. FTAB 前 0x2000 字节的读回转储 + `imgs[2]`（`0x12001400`）的 `length`/`flags`/`ver` 字段。
2. `0x12010000` 处引导器的版本/构建信息（或确认它就是 `d0a932f8` 的 bootloader example）。
3. 安全态证据：进入 main 后 `SCB->VTOR`、`AIRCR.TGE`/`SAU_CTRL` 的实际值。
4. 引导器是否启用 watchdog、是否启用镜像加密（`DFU_FLAG_ENC`）。
5. HCLK 与 USART1 kernel clock 的实测值（示波器/频率计，或引导器日志）。
6. 在上述备份完成、并且 FTAB 更新方案明确之后，才允许第一次写入 `main`。

---

## 12. 相关文件

- 内存/中断常量：`chips/sf32/sf32lb57x/sf32lb57_memorymap.h`、`sf32lb57_irq.h`、`sf32lb57_usart.h`
- 启动与 IRQ：`chips/sf32/sf32_start.c`、`sf32_irq.c`、`sf32_allocateheap.c`、`sf32_lowputc.c`
- 链接脚本与板级检查：`boards/sf32lb57gy_lcd/scripts/ld.script`、`src/sf32lb57gy_boardcheck.c`
- 依赖清单：`docs/dependency-ledger.md`
- 静态证据：`docs/validation/M1A.md` 与工作区 `evidence/build-sf32lb57gy-lcd-nsh-*`
