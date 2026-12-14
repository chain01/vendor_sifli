# SF32LB57GY LCD 过渡依赖清单（dependency ledger）

本文件登记 SF32 NuttX 移植中**所有**来自厂商 SDK 的依赖：源码、头文件、寄存器定义、
预编译库、宏/内联、以及被明确排除的模块。目标是让“是否还在依赖 HAL”这个问题
可以只靠源码列表 + 编译单元 + 符号表回答，而不靠印象。

更新规则：任何新增的 SDK 依赖必须先在这里登记（来源文件、用途、阶段、进入镜像的对象、
隐藏全局状态、替换条件），再出现在 CMake 源列表里。

---

## 1. 当前结论（M1A）

**镜像内 SDK 依赖：0 个目标文件、0 个预编译库、0 个 HAL 符号。**

| 检查项 | 结果 | 证据 |
| --- | --- | --- |
| `vendor/sifli` 下参与编译的源文件 | 8 个，全部是本仓库新增/板级的显式文件 | `compile_commands.json` |
| HAL 目录 glob（`drivers/hal/*.c`） | 无 | `chips/sf32/CMakeLists.txt` |
| `USE_HAL_DRIVER` 全局宏 | 未定义 | 编译命令行只有 `-DSF32LB57_HCPU=1` |
| SDK include 路径注入 | 无（仅有 chip 目录与 NuttX 头） | 编译命令行 |
| RT-Thread 符号（`rt_*`） | 无 | `nm nuttx` + `static-check.sh` |
| `HAL_Init` / `HAL_RCC_ClockConfig` / `HAL_GPIO_Init` / `SystemPowerOnModeInit` | 无 | `static-check.sh` 第 5 节 |
| 预编译静态库 | 无 | `boards/sf32lb57gy_lcd/CMakeLists.txt` 不再收集 `libs/` |
| 未定义符号 | 0 | `nm -u` |

编译进镜像的 8 个源文件（6 个 chip + 2 个 board）：

```
chips/sf32/sf32_start.c
chips/sf32/sf32_irq.c
chips/sf32/sf32_allocateheap.c
chips/sf32/sf32_lowputc.c
chips/sf32/sf32_serial.c          (M1C: 原生 USART1 下半部)
chips/sf32/sf32_timer.c           (M1C: SysTick, 144 MHz)
boards/sf32lb57gy_lcd/src/sf32lb57gy_boardcheck.c
boards/sf32lb57gy_lcd/src/sf32lb57gy_bringup.c
```

> 旧 `chips/sf32lb52` 与 `boards/sf32lb52/*` 未参与本次构建，也未修改。
> 它们用到 HAL glob、`HAL_Init()` 和 RT-Thread 风格的 Kconfig，
> 是**反面参考**，不是本移植的依赖。

---

## 2. 被复用的“源码事实”（不是目标文件）

下表的内容是**抄写进本仓库头文件的常量**，不引入 SDK 编译单元、不引入 SDK 头文件。
它们来自 Apache-2.0 许可的固定快照
`references/SiFli-SDK`（commit `d0a932f8b6c26b69b669b8a4a2be1e13eace69b7`）。

| 内容 | 来源文件 | 落到本仓库 | 阶段 | 许可 |
| --- | --- | --- | --- | --- |
| HCPU 内存布局、RAM0/1/2 尺寸、mailbox 地址、PSRAM base | `drivers/cmsis/sf32lb57x/mem_map.h` | `chips/sf32/sf32lb57x/sf32lb57_memorymap.h` | M0/M1A | Apache-2.0 |
| 106 条 HCPU IRQ 编号、`__NVIC_PRIO_BITS = 3` | `drivers/cmsis/sf32lb57x/register.h` | `chips/sf32/sf32lb57x/sf32lb57_irq.h`、`chips/sf32/include/irq.h` | M1A | Apache-2.0 |
| USART 寄存器偏移、`USART1_BASE = 0x50084000`、`CR1/ISR` 位定义 | `drivers/cmsis/Include/usart.h`、`drivers/cmsis/sf32lb57x/register.h` | `chips/sf32/sf32lb57x/sf32lb57_usart.h` | M1A | Apache-2.0 |
| FTAB / `image_header_enc` / `run_img` 行为 | `middleware/dfu/dfu.h`、`middleware/dfu/dfu.c` | `docs/boot-contract.md`（仅文档） | M0 | Apache-2.0 |

判定标准：以上都是**结构体/宏/常量**的重新表述，没有绑定 SDK 的全局变量、句柄或初始化顺序。
`sf32lb57_usart.h` 只暴露寄存器地址与位，不泄漏 `USART_TypeDef`、`HAL_StatusTypeDef`
或任何 HAL 句柄给 NuttX 上层。

如果未来需要直接 `#include` 上述 SDK 头（例如为了 MPU 或 PMU 寄存器），
必须作为**新增依赖**登记在第 4 节，并说明为什么不能用本仓库的定义。

---

## 3. 明确排除的 SDK 模块

| 模块 | 排除原因 | 若将来需要 |
| --- | --- | --- |
| `drivers/hal/*.c`（bf0_hal_*.c） | 单次 `HAL_Init()` + HAL tick + 全局状态不可控，与 NuttX 的 IRQ/tick 所有权冲突 | 逐文件桥接并在第 4 节登记，禁止 glob |
| `drivers/cmsis/sf32lb57x/Templates/system_bf0_ap.c` | 自带 `SystemInit()`（VTOR、CPACR、cache、MPU、`SystemPowerOnModeInit()`、PLL/LDO） | 只可参考寄存器序列，按 NuttX 所有权重写 |
| RT-Thread（`rt_*`、`rtconfig.h`、`BSP_USING_*`） | 与 NuttX 调度器/tick/设备模型冲突 | 不引入 |
| `chips/sf32lb52/ipc_queue/*`（IPC queue / mailbox） | 本轮单核、不用 mailbox | M1D 或后续，按需登记 |
| `sf32lb52_lcpu_boot.c`、`bf0_lcpu_init.c`、LC 补丁 | 本轮只做 HCPU，未启动 LCPU | 后续阶段 |
| `pmu_ldo_update.c`、`bf0_pin_const.c`、`lcpu_config_type.c` | 依赖 HAL 全局状态与板级配置表 | 需要时重写为原生代码 |
| `drivers/cmsis/*/l*patch*.c`、`bt_rf_fulcal.c` | 无线/LCPU 专用 | 无线阶段 |
| 预编译 `libs/<board>/*.a`（旧 52 板的做法） | 不可审计、无法定位符号来源 | 原则禁止；如确需，必须逐符号登记 |

---

## 4. 过渡桥接登记表（本轮为空）

本轮**没有任何桥接模块**。表格保留为后续批次的登记位。

| # | 模块/文件 | 来源 commit | 用途 | 运行阶段 | 进入镜像的对象 | 隐藏全局状态 | 替换条件 | 状态 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| — | （无） | — | — | — | — | — | — | — |

“零桥接”是可验证的：见第 1 节表格，尤其 `compile_commands.json` 的 6 个
`vendor/sifli` 编译单元，和 `nm` 里不存在的 `HAL_*` / `rt_*` 符号。

### 4.1 允许但不使用的候选（M1B/M1C 决策点）

下面这些如果将来要用，必须先在本表登记，并说明为什么原生实现不可行：

1. **MPI2 XIP 初始化**：本轮完全依赖引导器。若 M1B 发现引导器并不保证 XIP，
   需要最小的 MPI2 读配置桥接（只读、不擦写）。
2. **USART1 kernel clock 查询**：若无法用原生 RCC 读取，可能需要一段只读寄存器序列。
3. **PMU/LDO 电压**：只有在确认现有电压不满足 240 MHz 时才考虑。

注意：以上都**不得**以“调用 `HAL_Init()` 顺带解决”的方式引入。

---

## 4. 通用 NuttX 修改（必须单独评审）

### 4.1 `nuttx/arch/arm/src/arm_m/arm_vectors.c`

| 项目 | 内容 |
| --- | --- |
| 改动 | `start()` 由普通 C 函数改为 `naked_function`，第一条指令清 `MSPLIM/PSPLIM`，然后 `bl arm_initialize_stack`、`ldr r1,=__start`、`bx r1` |
| 原因 | SF32LB57 的 SFBL 引导器移交时留下 `MSPLIM = 0x20040000`，而应用初始 MSP 为 `0x20003c60`；ARMv8-M 在每次 SP 更新时检查 MSPLIM，通用跳板第一条 `push {r3,lr}` 即触发 STKOF HardFault（实板实测，见 `docs/validation/M1B.md` 第 3 节） |
| 为什么不能放在 BSP | `_vectors[1]` 由 `arm_vectors.c` 生成，BSP 无法覆盖；C 函数序言会先压栈，再执行任何内联汇编 |
| 影响面 | 所有 ARMv8-M 芯片。清零是幂等的；`arm_initialize_stack()` 在 `CONFIG_ARMV8M_STACKCHECK_HARDWARE` 下会重新设置限值，功能不削弱 |
| 非 ARMv8-M | `#if defined(CONFIG_ARCH_ARMV8M)` 保护，v6-M/v7-M 行为不变 |
| 回退方式 | 还原该文件即可；回退后 SF32LB57 会在启动第一条指令 HardFault |
| 证据 | `evidence/hw-m1b-boot-20261026/registers.txt` |

其余 nuttx/apps 文件未修改。

---

## 5. 半实现模块的显式失败点

本轮的策略是：不实现的功能**必须让构建失败**，而不是返回成功。

| 配置 | 触发文件 | 结果 |
| --- | --- | --- |
| `CONFIG_DEV_GPIO` | `chips/sf32/sf32_gpio_unimplemented.c` | `#error`：原生 GPIO/pinmux 属 M1D |
| `CONFIG_ARMV8M_ICACHE` / `CONFIG_ARMV8M_DCACHE` | `chips/sf32/sf32_start.c` | `#error`：cache 属 M1B/M1D |
| `CONFIG_ARM_MPU` | `chips/sf32/sf32_start.c` | `#error`：MPU 属 M1D |
| `CONFIG_ARCH_RAMVECTORS` | `chips/sf32/sf32_start.c` | `#error`：未实现 |
| `CONFIG_BUILD_PROTECTED` / `CONFIG_BUILD_KERNEL` | `sf32_start.c`、`sf32_allocateheap.c` | `#error`：只支持 flat |
| `CONFIG_MM_REGIONS > 1`、`CONFIG_MM_KERNEL_HEAP` | `sf32_allocateheap.c` | `#error`：只定义一个堆区 |

串口和 SysTick 的 `#error` 桩在 M1C 实现后已删除（`sf32_serial.c`、
`sf32_timer.c` 取代）。`board_app_initialize()` 现在挂载 `/proc`：挂载失败会
打印错误并返回错误码，不静默成功。

### 5.1 继承的运行前提（必须与“零 HAL 符号”分开登记）

“镜像里没有 HAL 符号”只说明没有链接 SDK 代码，**不说明**运行时前提都由 NuttX 建立。
下面这些前提仍由 ROM/引导器提供，必须单独登记（评审明确要求）：

| 运行前提 | 谁提供 | 本轮状态 | 失效表现 | 计划 |
| --- | --- | --- | --- | --- |
| PA18/PA19 pinmux（USART1 RXD/TXD） | **NuttX（M1D 起）** | `sf32_pinmux.c` 接管：FSEL=1、上拉、输入使能、schmitt、DS=0b10，写后回读校验 | 控制台完全无输出 | 已完成 |
| USART1 内核时钟 = 48 MHz | 引导器/ROM 的 RCC 配置 | 只读回、不编程；USART1 在该寄存器组里**没有时钟门控位**（专用调试口） | BRR 错 → 乱码 | 已核对，无需操作 |
| HCLK = 144 MHz（DLL1） | 引导器/ROM | 只读回、不编程 | tick 频率错 | 首版按固定频点使用，不改 PLL |
| MPI2 XIP（`0x12200000` 就地执行） | 引导器 | 完全依赖 | 取指失败 | 不重配 Flash 时序 |
| PSRAM | 引导器 | 未使用 | — | 首版不进入堆 |
| USART1 在启动时可写（UE/TE） | 引导器 | 驱动现在自己写 M/BRR/使能 | — | 已由 `sf32_setup()` 接管 |

前四项是**契约性假设**，不是代码占位：一旦引导器版本变化，它们会静默失效，
因此启动契约里必须保持可核对（见 `docs/boot-contract.md` 第 6、8 节）。

---

## 6. 复核方法

评审或后续批次可用下面三步重新验证“零 SDK 依赖”：

```bash
# 1. 参与编译的厂商目录源文件（应为 6 个显式文件）
python3 -c 'import json,sys;d=json.load(open(sys.argv[1]));
print("\n".join(e["file"] for e in d if "/vendor/sifli/" in e["file"]))' \
  "$EVIDENCE/compile_commands.json"

# 2. 镜像内禁止符号（应全部不存在）
arm-none-eabi-nm "$EVIDENCE/nuttx" | grep -E 'HAL_Init|HAL_RCC|HAL_GPIO|rt_thread|SystemPowerOnModeInit'

# 3. 完整静态契约（向量/MSP/LMA-VMA/栈堆/ABI/HAL 符号）
bash vendor/sifli/boards/sf32lb57gy_lcd/scripts/static-check.sh "$EVIDENCE/nuttx"
```

第三步的输出会随每轮构建保存在 `evidence/build-sf32lb57gy-lcd-nsh-*/static-check.txt`。

---

## SF32LB57GYD7N6 EPD V1.1 低功耗配置（2026-12-14）

本节只适用 `boards/sf32lb57_epd/configs/{base,pm}`。上述 LCD 的地址、引脚、时钟假设和对象数不适用 EPD。PM 配置显式加入 `sf32_lptim.c`、`sf32_pm.c`、`sf32_epd.c` 和 NSH 内置命令 `sfpm.c`。基线仍用 `sf32_timer.c`。两者均不链接 SiFli HAL、RT-Thread 或预编译电源库。

| 依赖或核对来源 | 范围与持有状态 | 接入其他模块前的工作 |
| --- | --- | --- |
| EPD 工程的 `sf32lb57-epd-gyd7n6_hcpu/ptab.json`、本机生成的 FTAB、现有 SFBL | 保留 ROM、FTAB 和 SFBL，使用引导器设置的 XIP、启动 HCLK 144 MHz、既有稳压和 Flash 时序。仅使用 main 起始处 512 KiB 与片内 SRAM0 前 128 KiB。 | 更换板卡或引导链时重新核对内存映射、分区及电源初始状态。不得把 EPD 镜像交给 LCD 下载脚本。 |
| SiFli-SDK `drivers/cmsis/sf32lb57x/{hpsys_aon,lpsys_aon,hpsys_rcc,pmuc,gpio1,mpi}.h`、`drivers/cmsis/Include/lptim.h` | 手写必要位域。HCPU 独占 GTIM、LPTIM1、AON 唤醒线、MPI2 手动命令通道。GPIO1 的 PA18 仅在 nap 期间借用。 | 新增 RTC、GPIO、存储或多核驱动时先做资源仲裁、共享 IRQ 和 PM 回调。 |
| SDK `drivers/hal/bf0_hal_{hpaon,lpaon,lptim,mpi,pmu,rcc}.c` 中对应流程、`middleware/system/bf0_pm.c` HCPU 路径、`drivers/Include/bf0_hal_{pinmux,rtc}.h` | 只参考寄存器操作。晶振就绪后切换低速源，保留 RC 校准回退。用片内 SRAM 中的代码降频和执行 NOR 休眠及恢复。第一版沿用启动电压。第二版按下表设置保持电源和 Buck。 | 任何新增 XIP 外访问、DMA、外存使用或高优先级异常都需要重新审查时钟与 Flash 休眠窗口。 |
| EPD 板的 `bsp_pinmux.c`、`bsp_lcd_tp.c`、`bsp_tf_card.c`、`examples/low_power_recorder/main.c` | 仅参考 V1.1 冷启动静态引脚及无 LCPU 业务时的待机请求。无在用面板、触控、文件系统、音频或无线业务。 | 先由各驱动接管资源，再把引脚和时钟控制移入各自 suspend/resume。不能把冷启动初态直接用于活动 TPS 或已挂载 TF。 |
| OpenVela 本地 `apps/nshlib/nsh_command.c` | 修正内置命令索引 0 的查找。此配置的 sfpm 排在第一个。 | 上游含等效修正时可丢弃单行补丁。 |

测试与复现见控制目录 `docs/SF32LB57-EPD-LOW-POWER.md`。应用地址的依据包含本地分区定义、编译检查与实际 NSH 启动，本轮未读回 Flash。

### EPD Deep 第二轮（COM84，2026-12-14）

仍仅使用原生寄存器实现。所核对的 SiFli-SDK 版本为 `bc827dcf37ec479cf7793d786896a1a8b059ef37`，与板端实际继承的 SFBL 版本分别记录。

| 外部依据 | 使用范围 | 边界 |
| --- | --- | --- |
| `drivers/hal/bf0_hal_pmu_sf32lb57x.c:105-150,208-246`，`drivers/cmsis/sf32lb57x/pmuc.h` | VRET.VBIT、Buck H/M/L 切换、低档设置、恢复和晶振延时。关闭未用 LDO18 时保留校准字段 | 仅采用 SDK 已有的档位，未从其他型号借用电压，未覆盖工厂 trim。保留 10 ms 定时器唤醒裕量 |
| UM5701 V0.1 第 31–32 页，DS5702 V0.2.3 表 5-4、6-1，V1.1 图纸第 3 页 | 57GYD7N6 QFN80，MPI1/SA 使用合封 PSRAM，VDD18_VOUT 供电。MPI2/SB NOR 的 VDDIOSB 接独立 3.3 V | `CONFIG_SF32_EPD_PSRAM_OFF` 仅由本板 pm defconfig 开启。全部 PSRAM 内容丢失且不恢复。使用外存前关闭选项并编写完整时钟与初始化路径 |
| V1.1 第 3、4、6、7、10、11 页 | 空闲 I²C、TF 检测、充电状态与 Wi-Fi 唤醒线去内部偏置。PM 诊断读回外设供电开关及 I²C 偏置 | 不存在活跃的外设客户端。外设驱动启用前要接管引脚。USB RTS# 与 10 kΩ 电阻 R84 的压差负担由硬件决定 |
| `drivers/hal/bf0_hal_mpi_psram.c:524-537,614-622`、`drivers/hal/bf0_hal_mpi.c:205-235,261-280,438-460` | 仅在诊断构建对比 MR6 DPD、SA 挂起和 LDO18 断电 | 最终固件未保留试验命令或直接写 MR6。测量来自板端直流输入，未分流测量芯片或每条支路 |

第二轮实测及复现见控制目录 `docs/SF32LB57-EPD-DEEP-R2.md`。第一轮数据保留。

### EPD RTC 关机唤醒（COM84，2026-12-14）

仅 EPD 的 pm 配置打开 `CONFIG_SF32_EPD_HIBERNATE`，依赖 `SF32_EPD_PSRAM_OFF` 且禁止与原生 RTC 驱动共用。新增原生 `chips/sf32/sf32_rtcwake.c`，本轮仍无 HAL 链接依赖。未更改 ROM、SFBL、FTAB、NuttX 内核或 SDK 工程。

| 核对来源 | 实现和资源归属 | 约束 |
| --- | --- | --- |
| UM5701 V0.1 §4.2.5、表 3-5、9-8，SDK `drivers/cmsis/sf32lb57x/{rtc,pmuc}.h` | 仅显式指令占用 RTC WUT、PMUC RTC 唤醒使能和 HIBER_EN。使用板载 LXT32，首次启动 RTC，保留日历和 SDK 的 BKP0–9。以 boot CR、WSR、WER、WUTF 和 WUTE 判断 RTC 关机唤醒，随后停定时器并清标志。| 相对秒数，掉电丢失全部 SRAM。与定时休眠、PA18 提前唤醒和自动 PM 互斥。绝对日期闹钟、停电保持和设备驱动收尾未接入。 |
| SiFli-SDK `drivers/hal/bf0_hal_pmu.c:162-175,215-279,324-340,350-396`，`bf0_hal_rtc.c:73-134,1068-1120` | 按 Hibernate 保留 RTC，保留开机键、低电压保护使能。LCPU 由现有 PM 初始化停在 CPUWAIT，LDO18 已在开机时放电。启动后清 HIBER_EN，命令发出后再留 110 ms。| SDK Shutdown 会禁用 RTC。本接口只供单核无活跃外设、无挂载介质的 NSH 评估。需在新系统中重新审查关机协调及 RTC 所有权。 |
| EPD 工程 `src/boards/board_service.c:252-283`、`boards/sf32lb57-epd-gyd7n6/bsp_pinmux.c:53-90`，UM5701 §5.13 | 参考合封 NOR 休眠与 GPIO 保持做法。从 SRAM 向 MPI2 发 B9，保持 SB 组和 PA01、05、08–10、42–44、52–54、57，释放 LDO18 放电。唤醒后由引导链恢复 XIP，板级输出设置好再解除保持。| 不把本板 3.3 V 常供 NOR 当可关断电源。引导链、封装或外设改变后必须复核。 |

控制目录复现与证据见 `docs/SF32LB57-EPD-RTC-R3.md`。

### EPD 事件深睡、外设与 PSRAM 保留（COM84，2026-12-14，R4）

沿用既有启动链和 LXT32。新增实现通过 NuttX PM、I²C、work_queue、信号量和原生寄存器完成。未链接 SDK HAL、RT-Thread 或蓝牙库，未修改 NuttX 内核及 SDK 源码。

| 对照依据 | 资源与实现 | 本轮限制 |
| --- | --- | --- |
| NuttX `drivers/power/pm/{pm_idle,pm_changestate,pm_activity}.c`、`drivers/power/pm/Kconfig` | LPTIM1 当前定时记录是否已扣除恢复时间，GTIM 绝对截止时间决定何时派发。复用 greedy governor、命名锁、PM_SLEEP 驱动准备与 PM_RESTORE。打开 PM_PROCFS 和 PM_STAT | 限单核与无挂载设备。Hibernate 为显式请求，仍独占 WUT。应用保存、文件同步和看门狗需单独接入 |
| SDK `drivers/hal/bf0_hal_pmu_sf32lb57x.c:154–187`、`drivers/Include/bf0_hal_aon.h:56,116–123`、`drivers/cmsis/sf32lb57x/pmuc.h`，EPD 工程 `src/boards/{board_pm,board_service}.c` | PA34 对应 PMU 索引 1，Deep 用上升沿，Hibernate 用高电平。PA18 BREAK 作为 Deep 的独立唤醒通道，UART 恢复后由高优先级工作队列收尾 | 仅在显式请求时占用 PA34。未完成实体按键与 ADC 分键验证。BREAK 不能从 Hibernate 开机 |
| SDK `drivers/hal/bf0_hal_i2c.c:1193–1287,1483`、`drivers/cmsis/sf32lb57x/{i2c,dmac}.h`、EPD 工程 `boards/sf32lb57-epd-gyd7n6/bsp_pinmux.c:106–107` | PA20/21 原生 I²C1，100 kHz，串行化访问和 PM_IDLE 命名锁，事务后恢复低功耗状态。UART1 DMA RX 在时钟切换前暂停请求并核对生产与消费位置 | U7 只读寄存器与串口回显验证，不覆盖其他设备、电气时序极限及持续满速收发 |
| UM5701 V0.1、V1.1 第 3 页、R2 所列 MPI1 资料 | `pm` 从启动关闭 MPI1 与 VDD18。`pmram` 依赖本板现有 SFBL 对 PSRAM 的初始化，维持供电和 MPI1，保留测试区 0x60800000 起 1 MiB | 无外存堆栈、外存堆、缓存一致性或显示 DMA 用户。未写 MR6。保留版禁用 Hibernate。不得将测试区用于有效业务数据 |

控制目录复现与证据见 `docs/SF32LB57-EPD-PM-R4.md`。

### EPD 日历扩展配置 `pmrtc`（COM84，R4）

在 `pm` 基础上单独启用 NuttX `RTC_DATETIME`、`RTC_DRIVER` 与 `RTC_ARCH`。`chips/sf32/sf32_calendar.c` 实现原生日历下半部，早期注册供 NuttX 初始化实时时钟，板级初始化时注册 `/dev/rtc0`。参考 NuttX `drivers/timers/{arch_rtc,rtc}.c`、`sched/clock/clock_initialize.c` 和 SDK `drivers/cmsis/sf32lb57x/{rtc,hpsys_cfg}.h`、`drivers/hal/bf0_hal_rtc.c:278–306,352–370,379–400,415–436,479–514,803–820,1000–1016`。复核了写 TR/DR 的位域、INIT 和 HCPU 影子同步。按 `tm_year` 从 1900 起算，2001–2037 年世纪位为零。未写校准备份区。

这是 R3 的独占限制的特例。仅自己的日历驱动可与专用 WUT 共存。写日历前阻止与 WUT、日历闹钟或待处理唤醒竞争。相对及 UTC 请求共用一次性 WUT，后者在关机前把目标换成整秒差值。没有启用 `RTC_ALARM` 或 `RTC_PERIODIC`，没有实现通用闹钟回调和取消服务。保留原 `pm` 和 `pmram` 的构建边界。

### EPD 蓝牙低功耗配置 `pmbt`（COM84，R5）

- 板型为 SF32LB57GYD7N6、V1.1 EPD，使用 HCPU 和 LCPU，PSRAM 断电。HCPU 为单核 NuttX，内部 SRAM 仅分配 0x20000000–0x2001ffff，仅 I-cache。HCPU 的发送队列在 0x2007fe00，LCPU 访问时取 0x2a07fe14 的数据别名。接收队列在 0x20413a00，ROM 配置在 0x20413800。每个环形队列 512 B，其中头部 20 B，数据 492 B。共享区使用 DMB 发布读写指针。启用 D-cache 或扩大堆前必须重新划分和维护共享区。
- 固定使用 SiFli-SDK `bc827dcf37ec479cf7793d786896a1a8b059ef37` 的 57x ROM、patch 和校准契约。控制目录 `scripts/epd_bt_sdk.sh` 用 git archive 提取该版本并逐文件校验。仅 `drivers/cmsis/sf32lb57x/{bt_rf_fulcal,lcpu_patch,pmu_ldo_update}.c` 和 `drivers/hal/{bf0_hal_efuse,bf0_hal_patch}.c` 五个 SDK 编译单元进入配置。LCPU 执行片内 ROM，补丁为厂商机器码，片内 ROM 版本由 HCI Read Local Version 查询。没有额外 LCPU 分区、RT-Thread 或全局 HAL_Init。后续替换需对照控制器版本、射频校准值和空口时序。
- 参考 `drivers/cmsis/sf32lb57x/bf0_lcpu_init.c`、`customer/boards/sf32lb57-lcd_base/bsp_init.c`、`drivers/hal/bf0_hal_pmu_sf32lb57x.c` 的 HAL_PMU_LpCLockSelect 与 `middleware/bluetooth/service/common/bf0_bt_nvds.c` 的 LXT 和 3500 µs 启动标签。`chips/sf32/bt/sf32_radio.c` 在 48 MHz HCPU 上运行，校准期间临时打开 GPADC。RC32K 和 PMUC_CR_SEL_WDT 在蓝牙开启时独占，停机恢复。必须保留 RTC/LPTIM/GTIM 的 LXT32 和 LCPU GTIM。当前不支持同时使用独立看门狗或其他 LCPU 客户端。
- `chips/sf32/sf32_bt.c` 持有 HP2LP 才访问低功耗域，MAILBOX2 通道 0 为 IRQn 58。标准 NuttX bt_driver_s 配合 UART_BTH4，/dev/ttyHCI0 提供 H4 字节流，物理接口是共享内存。LCPU 独立调度无线事件，HCPU 深睡开启 LP2HP_REQ/IRQ 唤醒，传输阶段持 PM_IDLE，LPWORK 处理异步 RX。控制器在线时否决 Hibernate。`sfbt` 直接控制模式与 HCI 应用互斥。测试机使用固定随机地址，禁止作为产品唯一地址。
- 支持 HCI 命令/事件和短 ACL。出站每帧含 H4 类型最多 492 B，接收重组缓冲 1029 B。未验证 ACL 持续大流量，不提供 SCO/ISO。板级 `sfbt_link.c` 是显式限时的单连接只读 ATT 测试，MTU 23，无配对及持久数据，不能作为通用 BLE 服务端。量产须接正式主机协议栈，管理独立设备标识、缓存、流控和安全策略。
