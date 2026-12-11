# SiFli Vendor Support for openvela

This repository provides self-contained SiFli SoC, shared peripheral/module drivers, and board support packages for openvela using NuttX `CONFIG_ARCH_CHIP_CUSTOM` and `CONFIG_ARCH_BOARD_CUSTOM` — keeping `nuttx/` free of chip-specific code.

## Directory Layout (SF32LB57x)

```text
vendor/sifli/
├── CMakeLists.txt                       # Top-level board diagnostic app registration
├── Make.defs                            # Make build hook
├── chips/
│   └── sf32lb57x/                       # SoC chip layer (CONFIG_ARCH_CHIP_CUSTOM_DIR)
│       ├── CMakeLists.txt / Kconfig / Make.defs
│       ├── include/                     # Symlinked as <arch/chip/*>
│       └── sf57_*.c / sf57_reset.S      # Core, clock, MPU, NOR, PSRAM, multi-instance
│                                        # USART1..3, I2C1..4, SPI1..2, GPDMA, GPIO,
│                                        # RTC, LPTIM oneshot, IWDT, TRNG, AES,
│                                        # MUSB USBDEV, SDMMC1 (SDIO), SDMMC2 transport
└── boards/
    └── sf32lb57x/
        ├── drivers/                     # Shared on-board drivers (symlinked to drivers/platform)
        │   ├── ioexpander/              # AW9523B I2C I/O expander (serialized RMW lock)
        │   └── wireless/aic8800/        # Isolated aic8800_wifi kernel library & NuttX port
        └── sf32lb57-lcd_n16r16_qspi/    # Board BSP (CONFIG_ARCH_BOARD_CUSTOM_DIR)
            ├── boot/                    # Native stage2 bootloader
            ├── scripts/                 # Linker script (flash.ld) & Make.defs
            ├── include/                 # board.h & sf57_layout.h
            ├── src/                     # sf57_board.c
            ├── apps/                    # Board tools (memspeed, cpuclk, busread, periph, wifictl)
            ├── amp/                     # ACPU worker + mailbox host benchmark
            ├── tools/                   # build-images.sh & pack.py
            └── configs/                 # nsh, peripherals, xts, rtc, perf-o3, amp-*, usbtest, adb, wifi
```

## Peripheral Configuration (`menuconfig`)

Peripherals and FreeIO pin mappings can be toggled individually via openvela's `menuconfig`:

```bash
cd /home/ubuntu/openvela
./build.sh ./vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/peripherals \
           -B /home/ubuntu/openvela/cmake_out/sf57-peripherals --cmake menuconfig
```

Navigate to:
`System Type` -> `SF32LB57x Peripheral Selection`

Available configurable subsystems:
- **UART / USART Interfaces**: `USART1` (fixed PA18/PA19 or FreeIO, optional RTS/CTS), `USART2` (FreeIO), `USART3` (FreeIO), integrated with NuttX `Device Drivers -> Serial Driver Support` (baud rate, buffer sizes, console selection).
- **I2C Master Interfaces**: `I2C1`, `I2C2`, `I2C3`, `I2C4` (independent `/dev/i2c1`..`/dev/i2c4`, configurable FreeIO SCL/SDA pins and default frequency).
- **SPI Master Interfaces**: `SPI1`, `SPI2` (independent `/dev/spi1`..`/dev/spi2`, configurable FreeIO CLK/MOSI/MISO/CS pins and optional per-bus GPDMA acceleration).
- **GPIO and DMA**: `GPIO1` (PA00..PA57), `GPDMA1` (8 channels).
- **Storage and Connectivity**: `SDMMC1` (TF/SD card), `SDMMC2` (SDIO Wi-Fi host transport), `USBDEV` (Mentor MUSB FS).
- **Timers, Watchdog, RTC and Security**: `RTC` (AON), `LPTIM1` oneshot, `IWDT`, `TRNG`, `AES`.

## Wi-Fi (AIC8800 over SDMMC2)

Built with the `wifi` profile (`4-bit @ 48 MHz` SDIO DMA, 32 KB transfer buffer, pre-allocated zero-malloc TX pool, 1000 Hz tick, TCP SACK/OOO/Window Scale):

```bash
wifictl scan
wifictl connect <ssid>
wifictl status
wifictl loglevel [0..5]
wifictl disconnect
```

Tuning knobs are exposed in `menuconfig` under `SF57_WIFI_AIC` (`SDIO_WIDTH`, `SDIO_FREQ`, `SDIO_RX_BUFS`, `SDIO_TX_AGGR`, `LOG_LEVEL`).

## Build & Pack

```bash
cd /home/ubuntu/openvela
bash vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/tools/build-images.sh \
     /home/ubuntu/openvela/cmake_out/sf57-nsh nsh
```

Supported profiles: `nsh`, `nsh-sram`, `peripherals`, `xts`, `rtc`, `perf-o3`, `amp-os`, `amp-o3`, `usbtest`, `adb`, `wifi`.

Outputs in `<out>/images/`: `ftab.bin`, `stage2.bin`, `hcpu.bin`, `images.json`.
