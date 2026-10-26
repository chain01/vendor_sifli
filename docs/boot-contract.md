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

> **2026-10-26 更新**：以下标 `实板读回` 的项目，已经用 sftool 经 ROM DFU 从板上读出并校验，
> 证据在**工作区** `evidence/hw-backup-20261026/`（含 FTAB / 引导器 / main 三块备份与
> SHA-256）；控制仓库 `evidence/hw-backup-20261026/` 只保留哈希与解码文本。
> 这关闭了 M0-02 中“镜像协议未知”的部分；仍未完成的是“写后恢复演练”。

| 项目 | 结论 | 级别 |
| --- | --- | --- |
| 应用装载地址 | `0x12200000`，2 MiB 分区，`base == xip_base`（原地 XIP） | **实板读回** |
| 镜像形态 | 原始二进制，向量表在镜像偏移 0 | **实板读回** |
| FTAB 表项字段 | magic `0x53454346`；`ftab[4]` base/xip/size 与 ptab 一致 | **实板读回** |
| 镜像加密 / 签名 | `imgs[2].flags = 0x0002`（AUTO，非 ENC）；`key`/`sig`/`sig_pub_key` 全 0 | **实板读回** |
| FTAB 是否必须一起更新 | **不必**（原地 XIP、无 ENC/签名；`length` 只影响 alias 长度） | **实板读回 + 源码** |
| 引导器跳转约定 | `LDR SP,[dest]; LDR PC,[dest+4]`，不设 VTOR、不清 SysTick | SDK 源码 |
| 引导器运行位置 | 由 `0x12010000` 复制到 **RAM `0x20020000`** 执行（长 `0x9728`） | **实板读回** |
| ROM patch | `0x10010000` → RAM `0x20050000`，64 KiB | **实板读回** |
| 本板引导器是否就是该源码版本 | 行为一致（FTAB 布局、run_img 路径），版本串未读到 | 推断加强 |
| 向量表地址/对齐 | `0x12200000`，512 字节对齐（122 项 = 488 字节） | 静态核对通过 |
| 初始 MSP（NuttX） | `0x20003c60`（`_ebss` 之后 4 KiB IDLE 栈顶），8 字节对齐 | 静态核对通过 |
| HCPU 安全态 | 未确认（efuse SECEN 未读；但 FTAB 无公钥/签名，实践上按非安全启动使用） | 未确认 |
| HCLK | 固件日志报告 240 MHz（由应用自己设置）；**进入 NuttX 时不是 240 MHz** | 实测（日志）+ 源码 |
| USART1 内核时钟 | **48 MHz**（`BRR=0x30` @ 1 Mbaud，运行中读回）；驱动自己写 BRR | **实测** |
| SysTick 进入应用时的状态 | 未确认；本轮入口显式关闭 | 未确认 |
| HCPU 可用 RAM | ptab 声明到 `0x2006fc00`，但引导器镜像占用 `0x20020000` 起 | **实板读回** |
| NuttX RAM 窗口 | **`0x20000000..0x20020000`（128 KiB）** | 本轮设计（受上一条约束） |
| 栈限寄存器（MSPLIM） | 引导器移交时 `0x20040000`；必须在首条压栈前清零 | **实板调试** |
| 首次上板前的 Flash 备份 | **已完成**（FTAB / 引导器 / main + SHA-256） | **实板读回** |
| NuttX 实板启动 | **已到 `up_idle`**，3/3 复位一致，无 fault | **实板运行** |
| NuttX + NSH | **已进入 `nsh>`**：`uname/free/ps/echo/sleep` 全部可用，60 s tick 误差 0.1% | **实板运行** |

**一句话**：引导链、镜像协议、备份与恢复路径都已闭合；NuttX 已在实板上运行到
`nsh>` 提示符，命令、`ps`、`free`、SysTick 精度都实测通过。当前主要边界是
**1 Mbaud 连续背靠背接收会溢出**（USART 无 RX FIFO，见第 8.1 节）和 pinmux 仍继承引导器。

### 1.1 备份（2026-10-26，只读）

| 区域 | 文件 | 大小 | SHA-256 |
| --- | --- | --- | --- |
| FTAB `0x12000000` | `ftab-0x12000000.bin` | 64 KiB | `4008c881c96ce7303f24829b425261eb4b2f277db12d2af767341301b7efb29e` |
| 引导器 `0x12010000` | `bootloader-0x12010000.bin` | 64 KiB | `cca3e4155c6ee513d44e7994cf66962aca1ea06b37045c09af620ff4b6255d30` |
| 现有 main `0x12200000` | `main-0x12200000.bin` | 2 MiB | `0c84487e646061cb9cb1dd0a9a6948934f1a60e449f77d10552458d36cba4311` |

读出方式：`sftool 0.2.5 read_flash`，COM33，ROM DFU，`--after soft_reset`。全程只读，
未擦写任何区域；板子读完后正常回到原固件。

现有 main 的向量：[0] = `0x20002000`（MSP），[1] = `0x1220830d`（Thumb，落在窗口内）。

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

1. 板上引导器（`0x12010000`）的版本串；行为已与 `d0a932f8` 的 bootloader 源码一致
   （FTAB 布局、`run_img` 语义、镜像原地 XIP 都吻合），但没有读到版本信息。
2. ROM 到 SFBL 之间是否还有一次性校验（FTAB magic 已确认存在；CRC 未发现）。
3. efuse `SECEN`/`SSEN` 的实际位值（未读 efuse）。**实践上**：FTAB 里没有任何公钥或签名，
   镜像 `flags` 也不带 `ENC`，所以按“无加密、无签名校验”处理。
4. `ftab[4].length` 是否被引导器用于除 alias 长度以外的用途（源码里只看到 alias）。
5. 引导器在 `0x20020000` 的 RAM 副本在应用运行期间是否仍然需要。

**已通过 2026-10-26 读回关闭的项**：应用地址、镜像形态、FTAB 表项字段、
加密/签名状态、引导器运行位置、ROM patch 位置。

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

### 3.2 FTAB 内容（实板读回，2026-10-26）

读出 `0x12000000..0x12010000` 后用 `boards/sf32lb57gy_lcd/scripts/decode-ftab.py` 解码：

| 索引 | 槽位 | base | size | xip_base | flags |
| --- | --- | --- | --- | --- | --- |
| 0 | （flash 配置） | `0x12000000` | `0x00008000` | `0` | 0 |
| 1 | （flash 配置） | `0x12008000` | `0x00002000` | `0` | 0 |
| 3 | BL（引导器） | `0x12010000` | `0x00010000` | **`0x20020000`** | 0 |
| 4 | **HCPU main** | **`0x12200000`** | **`0x00200000`** | **`0x12200000`** | 0 |
| 5 | BOOT（ROM patch） | `0x10010000` | `0x00010000` | `0x20050000` | 0 |
| 7 | BOOT2 | `0x12010000` | `0x00010000` | `0x20020000` | 0 |
| 8 | HCPU2 | `0x12200000` | `0x00200000` | `0x12200000` | 0 |
| 9 | （patch 的 RAM 别名） | `0x20050000` | `0x00010000` | `0x20050000` | 0 |

镜像表 `imgs[]`（`image_header_enc`，512 B/项，`+0x1000`）：

| 索引 | 槽位 | length | blksize | flags | key/sig |
| --- | --- | --- | --- | --- | --- |
| 1 | BL | `0x00009728` | `0x0200` | `0x0002` AUTO | 全 0 |
| 2 | **HCPU main** | **`0x000e6eb4`**（945 032 B） | `0x0200` | **`0x0002` AUTO** | 全 0 |
| 6 | HCPU2 | `0x000e6eb4` | `0x0200` | `0x0002` AUTO | 全 0 |

其它：`magic = 0x53454346`（`SEC_CONFIG_MAGIC`）；`sig_pub_key[294]` 全 0；
`padding[32]` 全 0；`running_imgs` = `[0xffffffff, 0x12001200, 0x12001400, 0xffffffff]`。

**结论**：

1. `base == xip_base` → HCPU 镜像**原地 XIP**，引导器不做拷贝、不做解密。
2. `flags = 0x0002`（`DFU_FLAG_AUTO`）→ **不是 `DFU_FLAG_ENC`**，镜像体是明文。
3. 公钥、密钥、签名全为 0 → 该板当前**没有配置签名校验**。
4. 因此替换 `main` 时**不需要**改 FTAB；`imgs[2].length` 只影响
   `rt_flash_set_alias()` 覆盖的长度（源码路径），当镜像比原 945 KB 短时覆盖更多是安全的。

### 3.3 对 NuttX 的含义

- 只写 `0x12200000` 起的 main 分区即可被引导器按原表项启动，无需重生成 FTAB。
- 写入区域必须严格限制在 `0x12200000..0x12400000` 内；本轮镜像约 190 KB。
- 恢复 = 把 `main-0x12200000.bin`（2 MiB 备份）写回同一地址，FTAB 不动。
- ROM DFU（sftool 使用的通道）独立于应用镜像，**即使新镜像不启动也能重新进入 DFU 恢复**。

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

2026-10-26 实板调试补充了一个**致命细节**：引导器移交时还留下了
**`MSPLIM = 0x20040000`**（它自己 RAM 栈区的限值），而应用的初始 MSP 是
`0x20003c60`。ARMv8-M 在**每次 SP 更新**时都检查 MSPLIM，所以 NuttX 通用向量
跳板的第一条 `push {r3, lr}` 立即触发 `STKOF` → HardFault，应用一行代码都执行不到。

实测证据（J-Link，`ipsp` 见 `evidence/hw-m1b-boot-20261026/registers.txt`）：

```
断点落在应用 reset 向量：SP = 0x20003c60  MSPLIM = 0x20040000  IPSR = 0
单步一条 push {r3,lr}：  SP = 0x20040000  IPSR = 3(HardFault)
                        CFSR = 0x00100000 (STKOF)  HFSR = 0x40000000 (FORCED)
```

SiFli 自己的 `startup_bf0_hcpu.S` 正是这么处理的：

```asm
Reset_Handler:
    ldr  sp, = __StackTop
    ldr  r0, = __StackLimit
    msr  msplim, r0
```

因此本移植必须：**在第一条压栈指令之前把 MSPLIM/PSPLIM 清零**。
这需要在 `nuttx/arch/arm/src/arm_m/arm_vectors.c` 里把 `start()` 改成 naked 函数
（见 `docs/dependency-ledger.md` 的“通用 NuttX 修改”一节），BSP 层无法覆盖
`_vectors[1]`。

### 4.2 NuttX 自己设置的部分（本轮实现）

| 项目 | NuttX 行为 | 文件 |
| --- | --- | --- |
| 栈限寄存器 | 向量跳板第一条指令清零 `MSPLIM/PSPLIM`（引导器留下的 `0x20040000` 会让首条 push 立即 STKOF）；此后由 `arm_initialize_stack()` 设置 NuttX 自己的 IRQ 栈下界，**BSP 不再二次清零** | `nuttx/arch/arm/src/arm_m/arm_vectors.c` |
| 向量表位置 | `_vectors` 位于 `.text` 起始 = `0x12200000`，`KEEP(*(.vectors))`，512 B 对齐 | `boards/sf32lb57gy_lcd/scripts/ld.script` |
| VTOR | `__start()` 与 `up_irqinitialize()` 各写一次 `SCB->VTOR = _vectors`；**不能依赖引导器**（实测引导器移交时 VTOR 仍指向它自己的 RAM 表 `0x20020000`） | `chips/sf32/sf32_start.c`, `sf32_irq.c` |
| 入口 | `ENTRY(__start)`；向量[1] 指向 ARMv8-M 通用 `start()`，它调用 `arm_initialize_stack()` 后跳 `__start` | 静态核对通过 |
| 初始 MSP | `_vectors[0] = _ebss + CONFIG_IDLETHREAD_STACKSIZE` = `0x20003c60`，8 B 对齐 | 静态核对通过 |
| 中断屏蔽 | 入口 `cpsid i`；随后 `msr basepri, #0`（防止前级遗留 BASEPRI 永久屏蔽） | `sf32_start.c` |
| SysTick | 入口显式 `SYST_CSR=0`、`SYST_RVR=0`、`SYST_CVR=0`、置 `PENDSTCLR` | `sf32_start.c` |
| NVIC | `up_irqinitialize()` 关闭全部 106 条线并清 pending | `sf32_irq.c` |
| 向量项数 | 16 + 106 = 122（NR_IRQS），`ARMV8M_PERIPHERAL_INTERRUPTS` = 106 | `chips/sf32/include/irq.h` |
| 优先级 | 3 bit（step 0x20）：MAX 0x00 / DEFAULT 0x80 / MIN 0xe0；SVCall 0x60；PendSV 0xe0 | `chips/sf32/include/irq.h` |
| IRQ 栈下界 | `MSPLIM = g_intstackalloc = 0x200006a8`（2048 B），运行中读回确认 | **实测** |

### 4.3 尚未确认

1. **安全态**：J-Link 报告 `Security extension: not implemented`，且 FTAB 无公钥/签名，
   实践上按“无 TrustZone、无签名校验”使用。efuse 的 `SECEN`/`SSEN` 位仍未读。
2. **FAULTMASK**：入口未显式清除（只清 PRIMASK/BASEPRI/MSPLIM）。若前级留下 FAULTMASK，
   HardFault 会升级为 lockup。M1B 实测未出现，但未专门验证。
3. **向量表内容**：向量[2..13] 由 ARMv8-M 通用实现填充（`exception_common` / `exception_direct`），
   本轮没有为保留向量（7..10、13）安装处理函数；被误触发时走通用分发并报错。
4. **引导器移交时的 FPU 状态**：CPACR 是否已使能未读；NuttX 自己调用 `arm_fpuconfig()`。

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

### 5.2 NuttX 只用 RAM0（128 KiB）

`ld.script` 的 `sram` = `0x20000000` + `0x20000`；`up_allocate_heap()` 的上界同样是
`0x20020000`。这不是保守猜测，而是被实板读回的数据强制出来的：

- `ftab[3].xip_base = 0x20020000`，`imgs[1].length = 0x9728` → **引导器镜像在
  RAM `0x20020000..0x20029728` 运行**。应用把堆长到这里就会覆盖引导器。
- `ftab[5]`：ROM patch 从 `0x10010000` 载入到 `0x20050000`（64 KiB），以及
  `ftab[9]` 的 `0x20050000` 别名，说明 patch 常驻 RAM2 前部。
- `0x2006fc00` 起是 ACPU 预留，`0x2007f800` 是 IPC mailbox。

RAM0 属于应用：现有固件自己的向量[0] MSP 就是 `0x20002000`，说明 `0x20000000` 向上
已经是应用在用。

代价：堆从 240 KiB 降到 112 KiB（实测 `0x20003c60..0x20020000`）。对一个无 tick、
无 console 设备的最小 NSH 足够；扩展需要先证明引导器 RAM 副本在移交后是死的。
这是**证据约束，不是硬件限制**。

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
RAM 窗口不越过 `0x20020000`（引导器镜像起点）。板级 `_Static_assert` 覆盖 Kconfig
与芯片内存表的一致性。

### 5.4 尚未确认

1. ROM 引导器 / SFBL 是否把 HPSYS RAM0 的 retention 部分用于其它目的。
2. RAM0 是 DTCM：本轮无 DMA，暂不构成限制；**一旦启用 DMA，缓冲区不能默认放在 RAM0**。
3. 引导器在 `0x20020000` 的 RAM 副本在移交后是否已失效（决定 RAM1 能否加入堆）。
4. ACPU 是否会被引导器启动（决定 `0x2006fc00` 之后是否可用）。

---

## 6. 时钟与电源

| 项目 | 现状 | 级别 |
| --- | --- | --- |
| HCLK（现有固件运行时） | 应用横幅打印 240000000 Hz；由**应用自己**配置 | 实测（日志） |
| **HCLK（NuttX 运行时）** | **144 MHz**：`CSR.SEL_SYS=3`（DLL1）、`DLL1CR.STG=5` → `5×24+24`、`CFGR.HDIV=1` | **实测（寄存器 + tick）** |
| **USART1 内核时钟** | **48 MHz**（实板读数：`BRR = 0x30`，1 Mbaud，过采样 16 → fck = 1e6 × 48） | **实测（寄存器）** |
| HXT / RC / PLL | 由 ROM/引导器配置；本板无读数 | 未确认 |
| PMU / LDO 电压 | 同上；J-Link 读到 VTref = 3.309 V（板级供电正常） | 部分实测 |
| MPI2 XIP 时钟与 Flash wait states | 由引导器配置；NuttX 未触碰 | 未确认 |
| SysTick 参考时钟 | HCLK = 144 MHz，`CLK_TCK = 1000`，60 s 实测误差 0.1% | **实测** |

**重要**：不要假设 NuttX 启动时 HCLK = 240 MHz。引导器正常启动路径在
`HAL_RCC_HCPU_ClockSelect(RCC_CLK_MOD_SYS, RCC_SYSCLK_HXT48)` 之后才跳转，
240 MHz 是原应用自己配置的。

`DLL1` 的名字容易误解：SDK 头文件里的 192 MHz 是 DLL 上限/常量，而本板
`DLL1CR.STG = 5` 实际配置为 **144 MHz**。用注释里的 192 MHz 会让 tick 慢 33%
（`sleep 1` 实测 1.40 s）；用 144 MHz 后 `sleep 60` 实测 60.07 s。
**寄存器值优先于注释。**

USART1 的 48 MHz 是从**运行中的分频器**反推的（`CR1=0x1000000d`、`BRR=0x30`），
比“HCLK 是多少”更可靠；M1C 可以直接用它算 BRR，并在板上用回环验证。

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
| SysTick | **已由 NuttX 独占**：HCLK 144 MHz，`CLK_TCK=1000`，入口先关闭遗留 tick 再交给通用驱动 | `sf32_timer.c` + `arm_systick.c` |
| PRIMASK/BASEPRI | 入口 `cpsid i` + `msr basepri,#0` | `sf32_start.c` |
| NVIC pending | 初始化时全部清除 | `sf32_irq.c` |

`CONFIG_SUPPRESS_TIMER_INTS=y` 是刻意的：它让 `clock_initialize()` 不去调用
`up_timer_initialize()`，从而**不需要**在 M1A 里放一个空的 SysTick 桩。
配套的 `sf32_timer_unimplemented.c` 保证任何人一旦打开 `CONFIG_TIMER_ARCH`
就会得到编译错误，而不是一个不跳的 tick。

> **M1C 更新**：tick 已经实现（`sf32_timer.c`），`CONFIG_SUPPRESS_TIMER_INTS`
> 已移除，上面那段“显式失败”的桩文件也一并删除。SysTick 由
> `systick_initialize(true, 144 MHz, -1)` 独占，`CLK_TCK = 1000`，
> 60 s 实测误差 0.1%（见 `docs/validation/M1C.md`）。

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
| 内核时钟 / BRR | 48 MHz；驱动按 `BRR = fck/baud` 计算（1 Mbaud → `0x30`） | **实测** |
| PA18/PA19 pad | `0x4F01`：FSEL=1（DED_USART1_RXD/TXD）、上拉、输入使能 | **实测（寄存器）** |

**M1C 起**：`chips/sf32/sf32_serial.c` 是真正的原生下半部——自己配置
`CR1.M/PCE/PS`、`CR2.STOP`、`BRR`，RX 中断 + 错误中断（`CR3.EIE`），
注册 `/dev/console` 与 `/dev/ttyS0`。

仍**未**自己拥有的两项：

- **pinmux**：**M1D 已接管**——`chips/sf32/sf32_pinmux.c` 配置 PA18/PA19
  （FSEL=1、上拉、输入使能、schmitt、DS=0b10），读-改-写保留保留位并回读校验。
- **USART 时钟**：48 MHz 是读回来的，不由本驱动编程；USART1 在 HPSYS RCC 里
  没有时钟门控位（只有 USART2/3 有），属专用调试口。

`up_putc()` 保留为 PANIC / 早期路径的轮询出口（有限等待、失败即丢弃）。

### 8.1 1 Mbaud 连续接收的限制（实测）

SF32LB57 的 USART **只有单字节 RDR，没有硬件 FIFO**。NuttX tty 层在处理一个
字符时会关闭 RX 中断做回显/行编辑，这段时间长于 1 Mbaud 下的 10 µs 字符间隔，
所以**背靠背连续输入会溢出丢字节**：

| 输入 | 结果 |
| --- | --- |
| 一次写 9 字节（1 Mbaud） | `rxbytes=1, ore=1` |
| 一次写 3 字节（1 Mbaud） | 回显 `ac`，丢 `b` |
| 一次写 3 字节（115200） | 回显 `ac`，同样丢字 |
| 字符间隔 ≥1 ms | 全部收到，`ore=0` |

**115200 不是缓解手段**：`BRR = 0x1A1`（48 MHz/417 = 115.1 kbaud）证明 setup 生效，
但丢字依旧。丢失与"每次按键 tty 层发出多少字节"（回显 + `ESC[K` 重绘）成正比，
与字符时间无关，所以降低速率反而让每个字符占用的时间更长、窗口内能塞进更多入站字节。

1 Mbaud 保持为配置默认（板级基线）；该问题作为**未解决项**进入 M1D，
需要固定序号/CRC 数据 + raw/no-echo 对照 + ISR 延迟与最长关中断时间测量。
驱动内置计数器 `g_sf32_usart1_rxbytes/ore/fe/ne/pe` 常驻 `.bss`，
可用调试器读取（H-06 的“溢出可观察”基础）。
按验收文档要求，M1C **不用 DMA 掩盖**。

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

| 步骤 | 状态 |
| --- | --- |
| 读出 `0x12000000..0x12010000`（FTAB）并保存 SHA-256 | **已完成** `4008c881…` |
| 读出 `0x12010000..0x12020000`（引导器）并保存 SHA-256 | **已完成** `cca3e415…` |
| 读出 `0x12200000..0x12400000`（现有 main）并保存 SHA-256 | **已完成** `0c84487e…` |
| 记录 `sftool` 版本（`~/.sifli/tools/sftool/0.2.5`） | 已完成 |
| 确认写区白名单与失败恢复步骤 | 已完成（见下） |

**限定写区**：只允许 `0x12200000..0x12400000`（main 分区）。
FTAB、引导器、DFU、资源区一律不写。

**写入与恢复流程**（工具：`boards/sf32lb57gy_lcd/scripts/flash-main.py`）：

1. 写入：`flash-main.py --image nuttx.bin --yes`
   - 只写 `0x12200000` 起、长度等于镜像的实际字节数；
   - 写入前校验向量（MSP 在 RAM、8 字节对齐、reset 带 Thumb 位、落在 Flash 窗口）；
   - `sftool write_flash --verify` 之后再独立 `read_flash` 回读并逐字节比较，
     打印写入/回读两个 SHA-256。
2. 恢复：`flash-main.py --image main-0x12200000.bin --profile sdk --yes`
   - 把 2 MiB 备份写回同一地址，FTAB 不变，板子即回到 yunet-single-v10。
3. 任何情况下都可以重新进入 ROM DFU：sftool 通过 RTS/DTR 让 ROM 停在下载模式，
   **不依赖应用镜像是否可启动**（本轮三次读回已经验证了这条通道）。

**已验证的部分**：备份存在且哈希固定、协议（明文原地 XIP）已确认、DFU 通道可用。
**未验证的部分**：写后回读一致性（首次写入时由 `flash-main.py` 现场验证）、
以及 NuttX 镜像在板上真的运行。

---

## 11. M1B 需要的输入（清单）

已完成（2026-10-26）：

- ✅ FTAB 读回转储与解码：`imgs[2]` = length `0x000e6eb4`、flags `0x0002`、无 key/sig。
- ✅ 加密/签名状态：未启用 → 明文原地 XIP，FTAB 不需要更新。
- ✅ 写区与恢复：`0x12200000..0x12400000`，恢复镜像已备份并记哈希。
- ✅ 引导器 RAM 位置：`0x20020000` → NuttX 堆上界降到 `0x20020000`。

仍需要（在板上运行后才能取得）：

1. NuttX 启动到 `board_app_initialize` 的串口标记（M1B 的 BOOT57 证据）。
2. 进入 main 后 `SCB->VTOR` 的实际值、安全态（`AIRCR.TGE`/`SAU_CTRL`）——需要调试器读寄存器。
3. 引导器是否开启 watchdog（观察是否有周期性复位）。
4. 进入 main 时 HCLK 与 USART1 kernel clock 的实际值（调试器读 RCC 寄存器，或示波器）。
5. 若 NuttX 不启动：串口是否只在引导器阶段有输出，用于区分“没跳过来”与“跳过来但早期挂掉”。

J-Link 通道（2026-10-26 已打通）：

- `JLink.exe` V7.94b，`J-Link CE S/N 69610346`，`VTref = 3.309 V`。
- **可用的连接参数**：`si SWD` + `speed 100` + `device Cortex-M4`。
  J-Link 随后自动识别为 `Cortex-M33 r0p4`（并报告 `Security extension: not
  implemented`、I-Cache 32 KB / D-Cache 16 KB）。
- `device Cortex-M33` 或 `device SF32LB57X_NOR` 会退化成通用 CORTEX-M33 并在
  1000–4000 kHz 下 attach 失败；`Cortex-M4 @ 100 kHz` 反而稳定。
- 注意：SWD 与 USART1 共用 PA18/PA19（`bf0_pin_const.h`：PA18=SWCLK func2、
  PA19=SWDIO func2），运行期由 UART 占用；本次能连上说明实际排针走的是可用的调试
  通路，但**不要在 UART 高频收发时依赖 J-Link 稳定性**。

仍未确认：

1. 引导器是否开启 watchdog（观察是否有周期性复位；本轮 3 次复位均正常，未见重启）。
2. `MSPLIM` 的其它副作用（除首条 push 外，是否还有别处依赖该值）。
3. efuse `SECEN`/`SSEN` 位（J-Link 报告无安全扩展，实践上可视为未启用）。

---

## 12. 相关文件

- 内存/中断常量：`chips/sf32/sf32lb57x/sf32lb57_memorymap.h`、`sf32lb57_irq.h`、`sf32lb57_usart.h`
- 启动与 IRQ：`chips/sf32/sf32_start.c`、`sf32_irq.c`、`sf32_allocateheap.c`、`sf32_lowputc.c`
- 链接脚本与板级检查：`boards/sf32lb57gy_lcd/scripts/ld.script`、`src/sf32lb57gy_boardcheck.c`
- 依赖清单：`docs/dependency-ledger.md`
- 静态证据：`docs/validation/M1A.md` 与工作区 `evidence/build-sf32lb57gy-lcd-nsh-*`
