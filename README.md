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
│       └── sf57_*.c / sf57_reset.S      # Core, clock, MPU, NOR, PSRAM, UART, DMA, GPIO,
│                                        # I2C, SPI, RTC, LPTIM oneshot, IWDT, TRNG, AES,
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

## Build & Pack

```bash
cd /home/ubuntu/openvela
bash vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/tools/build-images.sh \
     /home/ubuntu/openvela/cmake_out/sf57-nsh nsh
```

Supported profiles: `nsh`, `nsh-sram`, `peripherals`, `xts`, `rtc`, `perf-o3`, `amp-os`, `amp-o3`, `usbtest`, `adb`, `wifi`.

Outputs in `<out>/images/`: `ftab.bin`, `stage2.bin`, `hcpu.bin`, `images.json`.
