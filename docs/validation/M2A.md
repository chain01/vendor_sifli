# M2-A 进展（GPIO/pinmux → I²C → AW9523B）

日期：2026-10-27。规范以 `docs/SF32LB57GY-PERIPHERAL-PLAN.md` 与
`docs/SF32LB57GY-ACCEPTANCE.md` 为准；本文只记录**已上板验证**的事实。

## M2-A1：GPIO 与 pad 归属（已完成）

改动：

| 文件 | 内容 |
| --- | --- |
| `chips/sf32/include/sf32_gpio.h` | PA 组最小 GPIO：`DIR` 读电平、`DOR/DOSR/DOCR` 输出、`DOER` 方向；寄存器地址与偏移注明出处 |
| `chips/sf32/sf32_gpio.c` | `sf32_gpio_read/output/input`；引脚越界返回 `-ENODEV`，不读猜测地址 |
| `chips/sf32/sf32_pinmux.c` | 新增 `sf32_pinmux_board_init()`（PA21/PA22/PA23，逐个写入并回读）与 `sf32_pinmux_pad_read()` |
| `boards/.../src/sf32lb57gy_bringup.c` | `CONFIG_SF32_GPIO` 下接管这三个 pad 并打印回读值 |
| `configs/gpio` | M2-A1 专用配置；`CONFIG_DEV_GPIO` 仍然故意编译失败 |

寄存器依据（固定 SDK `references/SiFli-SDK`，提交 `d0a932f8`）：

- `GPIO1_BASE = 0x500a0000`（`register.h:465`），bank 步长 `0x80`（`gpio1.h` 结构体）
- `DIR0 +0x00` 输入电平、`DOR0 +0x04`、`DOSR0 +0x08`、`DOCR0 +0x0c`、`DOER0 +0x10`
- pad 寄存器仍在 `PINMUX1_BASE 0x50003000 + 0x68 + 4*n`（已在 M1C 用 PA18/PA19 验证）
- PA21/PA22/PA23 的 FSEL 表中**没有 I²C 功能项**（`bf0_pin_const.c`），I²C 走
  `HPSYS_CFG.I2C1_PINR`（`bf0_hal_pinmux.c:HAL_PIN_SetI2cFunc`），故本批先按 GPIO 持有

板上结果（镜像 `b537ea08…`，构建 `evidence/build-sf32lb57gy-lcd-gpio-20261027T003545Z-4956`）：

```
SF32:M2A pads PA21=0x00000f00 PA22=0x00000f00 PA23=0x00000f00 intn=1
```

`0x00000f00` = `PE|PS|IE|IS` 且 `FSEL=0`，与写入值逐位一致（`sf32_pinmux_board_init()`
在回读不符时返回 `-EIO`，本次没有触发）。`intn=1` 是 AW9523 尚未初始化时的空闲电平
（INTN 低有效），符合预期。

**边界**：这不是 `/dev/gpio`，也没有 GPIO 中断；`CONFIG_DEV_GPIO` 打开仍然 `#error`。
PA22/PA23 此刻是输入，**尚未**交给 I²C 控制器。

## M2-A2：I²C master（下一步）

已核对、可直接用的常量：

| 项 | 值 | 出处 |
| --- | --- | --- |
| I²C1 基址 | `0x5009c000` | `register.h:460` |
| I²C1 IRQ | `61` | `register.h:96` |
| HPSYS_CFG 基址 | `0x5000b000` | `register.h:427` |
| I²C1 SCL/SDA 路由寄存器 | `HPSYS_CFG.I2C1_PINR`（`SCL_PIN`/`SDA_PIN` 字段 = pad 号 - PA00） | `bf0_hal_pinmux.c:216-290` |
| 引脚到 I²C 后的 FSEL 值 | `PA00_I2C_UART + pad` | 同上 |
| AW9523B 地址 / ID | `0x5B` / 寄存器 `0x10` = `0x23` | 手册 p16/p20 |

未核对项（写代码前必须补齐，不猜）：I²C 控制器寄存器组（CR/SR/DR/SAR/TIMING/ICR）
在该 IP 上的实际名称与偏移、100 kHz 的时序/分频算法、`HPSYS_RCC` 里 I²C1 的时钟使能位、
GPIO1 IRQ 覆盖哪些 pad。

通过条件（P-I2C-01 前半）：100 kHz 下写地址 + 重复 START 读至少 1000 次无错，
NACK/超时返回有限且可诊断；`0x10` 读到 `0x23`。

### 已从 HAL 源码提取的初始化事实（`bf0_hal_i2c.c: HAL_I2C_Init`）

- 控制器不是 STM32 风格：寄存器组为 `CR, TCR, IER, SR, DBR, SAR, LCR, WCR, RCCR,
  BMR, DNR, ATR, FIFO, DBG`（`i2c.h` 结构体，偏移按顺序各 +4）。
- **I²C 内核时钟按固定 48 MHz 计算**（源码注释 "always 48MHz"，不按 PCLK 推导）。
- 主机模式：`CR = (dnf << DNF_Pos) | (I2C_MODE_FS << MODE_Pos) | I2C_CR_SCLE`。
- 速率：`flv = ((clk + baud/2)/baud - dnf - 7 + 1) / 2`，写入 `LCR.FLV`；
  100 kHz、dnf=0 时 `flv = ((48e6 + 50e3)/100e3 - 7 + 1)/2 = 237`。
  `LCR.SLV` 写满（源码注释：标准模式只用于总线复位）。
- 初始化尾部：`IER = 0`、`SAR = 本机地址`，然后按需使能。
- 模块复位/使能走 `HAL_RCC_ResetModule(RCC_MOD_I2C1)`；本移植要把该宏展开成
  具体寄存器位（**尚未核对**，属下一批第一件事）。
- 100 kHz 下 1 字节事务约 90 µs，必须在任务上下文轮询并有超时；不能在 ISR 内传输。

以上把 M2-A2 的初始化部分定死到“照抄公式 + 展开 RCC 位”。剩下的主机事务状态机
（START / 地址 / DNR / FIFO / SR 标志）仍需逐条对照 `HAL_I2C_Master_Transmit` 与
`HAL_I2C_Master_Receive` 实现后再上板；在读到 AW9523 的 ID 之前，不声称 I²C 可用。

## M2-A2 步骤 1：I²C1 控制器与引脚路由（已完成）

改动：`chips/sf32/include/sf32_i2c.h` + `sf32_i2c.c`（`sf32_i2c1_init()`），
`configs/i2c`，板级 `board_app_initialize()` 在 `CONFIG_SF32_I2C` 下调用并打印回读值。

顺序照搬 SDK HAL（`bf0_hal_i2c.c: HAL_I2C_Init`）：
**时钟门控 → 控制器复位 → 引脚路由 → CR → LCR → SAR**，每一步都回读核对，
不符返回 `-EIO`（不是只打一行警告）。

过程中确认的两条关键事实：

1. **57x 没有 PINR 路由寄存器**（`hpsys_cfg.h: HPSYS_CFG_PINR_SIZE = 0`）。
   引脚功能由 pad 的 FSEL 字段直接选择，值就是 `PIN_MATRIX_FUNC_LIST` 里的功能号：
   **I2C1_SCL = 16、I2C1_SDA = 17**（`bf0_pin_const.h` 的
   `PIN_MATRIX_PINMUX_ENUM_DEF(pad, func)` 把 pad 与功能号写进 FSEL）。
   这解释了为什么 PA22/PA23 的专用功能表里没有 I²C —— 它们是矩阵功能，不是专用功能。
2. RCC：`HPSYS_RCC` 基址 `0x50000000`，`RSTR1 +0x00`、`ENR1 +0x08`，
   I2C1 为 **ENR1 bit 27**（`hpsys_rcc.h:257`）。

板上结果（镜像 `5aa54fa1…`，构建 `evidence/build-sf32lb57gy-lcd-i2c-20261027T004240Z-373`）：

```
SF32:M2A pads PA21=0x00000f00 PA22=0x00000f00 PA23=0x00000f00 intn=1
SF32:M2A i2c1 cr=0x00000009 lcr=0x081ddbff flv=237 sr=0x00000000 enr1=0x1887fc17 pa22=0x00004f10 pa23=0x00004f11
```

逐项核对：

| 项 | 观测 | 说明 |
| --- | --- | --- |
| `cr = 0x9` | MODE=01（FS）+ SCLE(bit3) | 与 HAL 主机模式写入一致 |
| `flv = 237` | `((48e6+50e3)/100e3 - 7 + 1)/2` | 100 kHz，公式与 SDK 相同 |
| `sr = 0` | 无 NACK/BUSY 标志 | 块已使能且空闲 |
| `enr1 = 0x1887fc17` | bit27 = 1 | I2C1 时钟门控已开且保持 |
| `pa22 = 0x4f10` | FSEL=16 + PE/PS/IE/IS/DS | I2C1_SCL 路由生效 |
| `pa23 = 0x4f11` | FSEL=17 | I2C1_SDA 路由生效 |

**边界**：这一步只证明“控制器被正确上电、引脚被正确路由、时序寄存器写对”。
没有 START、没有地址、没有数据；在 AW9523 的 ID 读出来之前，I²C 仍算未通过。

### M2-A2 步骤 2（下一步）

需要逐条对照 `bf0_hal_i2c.c` 的主机事务实现：`TCR`/`DBR`/`DNR`/`ATR` 的用法与
`SR` 的 START/STOP/NACK/DONE 标志、超时与总线恢复（`LCR.SLV` 的软复位路径）。
验收仍是 P-I2C-01：100 kHz 下写地址 + 重复 START 读 ≥1000 次无错，`0x10` 读到 `0x23`。
