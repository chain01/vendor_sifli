# SiFli Vendor Support for openvela

This repository provides self-contained SiFli SoC, shared peripheral/module drivers, LVGL GPU draw unit, and board support packages for openvela using NuttX `CONFIG_ARCH_CHIP_CUSTOM` and `CONFIG_ARCH_BOARD_CUSTOM` — keeping `nuttx/` free of chip-specific code.

## SF32LB57x board profiles

| Profile | Board | Main features |
| --- | --- | --- |
| [`quickapp`](docs/SF57_QUICKAPP.md) | SF32LB57 LCD N16R16 QSPI | QuickApp, touch, EPIC, brightness, storage, files, Wi-Fi and WAV audio |
| [`epd-quickapp`](docs/SF57_QUICKAPP_MEDIA.md) | SF32LB57 DevKit-EPD V1.1 | QuickApp, manual refresh, touch, HTTP, microphone and speaker |
| `phase2` | SF32LB57 LCD N16R16 QSPI | CO5300, LVGL/EPIC, touch and keys, SDMMC1 TF, SDMMC2 Wi-Fi, SPI2 and ADB |
| `epd` | SF32LB57 DevKit-EPD V1.1 | 684 × 1216 E0470A03, front light, touch and keys, four-bit SDMMC2 TF, SDMMC1 Wi-Fi, dual microphones and speaker |

The `phase2` and `epd` profiles include UART DMA, ADC, RTC alarms, watchdogs, PWM, capture,
quadrature decoding, ACPU mailbox RPMsg, HASH, CRC, JPEGD and eZip. See the
[board guide and test results](docs/SF57_BOARDS.md), [host tools](tools/sf57/README.md)
and [source notices](docs/SF57_NOTICES.md). Verify the panel label before
refreshing an EPD. The sample configuration uses −1.50 V. Use separate build
directories and flash only the matching board layout.

## SF32LB57 low-power configurations

The same branch includes the independent [EPD low-power board](boards/sf32lb57_epd/configs)
with `base`, `pm`, `pmram`, `pmrtc` and `pmbt` configurations and the
[LCD bring-up board](boards/sf32lb57gy_lcd/configs). They select `chips/sf32`.
The existing `epd`, `phase2` and QuickApp profiles above select `chips/sf32lb57x`.
Select one board configuration per build directory. The low-power code runs
only in the profiles that enable it.

Use the matching `feat/sf32lb57-vendor-arch` branches of `nuttx` and `nuttx-apps`.
The `pmbt` profile additionally needs the pinned SiFli SDK files described in
the [dependency ledger](docs/dependency-ledger.md). The EPD low-power images
use application address `0x12020000`. The [LCD bring-up layout](docs/boot-contract.md)
uses `0x12200000` for the main application and reserves `0x12020000` for DFU.

## Directory Layout (SF32LB57x)

```text
vendor/sifli/
├── CMakeLists.txt                       # Top-level LVGL draw unit & diagnostic app registration
├── Make.defs                            # Make build hook
├── patches/                             # Companion patches for upstream openvela repos (see patches/README.md)
├── chips/
│   └── sf32lb57x/                       # SoC chip layer (CONFIG_ARCH_CHIP_CUSTOM_DIR)
│       ├── CMakeLists.txt / Kconfig / Make.defs
│       ├── include/                     # Symlinked as <arch/chip/*>
│       ├── lv_draw_epic/                # Standard LVGL v9 Draw Unit for EPIC 2.5D GPU
│       ├── radio/                       # On-chip LCPU BT controller firmware & RF headers
│       └── sf57_*.c / sf57_reset.S      # Core, clock, MPU, NOR, PSRAM, multi-instance
│                                        # USART1..3, I2C1..4, SPI1..2, GPDMA, GPIO,
│                                        # RTC, LPTIM oneshot, IWDT, TRNG, AES,
│                                        # MUSB USBDEV, SDMMC1 (SDIO), SDMMC2 transport,
│                                        # Bluetooth HCI, LCDC1 QSPI, EPIC 2.5D GPU
└── boards/
    └── sf32lb57x/
        ├── drivers/                     # Shared on-board drivers (symlinked to drivers/platform)
        │   ├── display/                 # CO5300 QSPI AMOLED driver (4-line QSPI + direct DMA)
        │   ├── ioexpander/              # AW9523B I2C I/O expander (serialized RMW lock)
        │   └── wireless/aic8800/        # Isolated aic8800_wifi kernel library & NuttX port
        └── sf32lb57-lcd_n16r16_qspi/    # Board BSP (CONFIG_ARCH_BOARD_CUSTOM_DIR)
            ├── boot/                    # Native stage2 bootloader
            ├── scripts/                 # Linker script (flash.ld) & Make.defs
            ├── include/                 # board.h & sf57_layout.h
            ├── src/                     # sf57_board.c, sf57_display.c, etc/init.d/rcS
            ├── apps/                    # Board tools (memspeed, cpuclk, busread, periph, wifictl, lcdtest, epictl)
            ├── amp/                     # ACPU worker + mailbox host benchmark
            ├── tools/                   # build-images.sh & pack.py
            └── configs/                 # nsh, peripherals, xts, rtc, perf-o3, amp-*, usbtest, adb, wifi, bluetooth, display, epic, phase2, epd
```

## Peripheral Configuration (`menuconfig`)

Peripherals and FreeIO pin mappings can be toggled individually via openvela's `menuconfig`:

```bash
cd /home/ubuntu/openvela
./build.sh ./vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/configs/peripherals \
           -b /home/ubuntu/openvela/cmake_out/sf57-peripherals --cmake menuconfig
```

Navigate to:
`System Type` -> `SF32LB57x Peripheral Selection`

Available configurable subsystems:
- **UART / USART Interfaces**: `USART1` (fixed PA18/PA19 or FreeIO, optional RTS/CTS), `USART2` (FreeIO), `USART3` (FreeIO), integrated with NuttX `Device Drivers -> Serial Driver Support` (baud rate, buffer sizes, console selection).
- **I2C Master Interfaces**: `I2C1`, `I2C2`, `I2C3`, `I2C4` (independent `/dev/i2c1`..`/dev/i2c4`, configurable FreeIO SCL/SDA pins and default frequency).
- **SPI Master Interfaces**: `SPI1`, `SPI2` (independent `/dev/spi1`..`/dev/spi2`, configurable FreeIO CLK/MOSI/MISO/CS pins and optional per-bus GPDMA acceleration).
- **Display & Graphics**: `LCDC1` (48 MHz 4-line QSPI with safe J3 21-22 jumper probe fallback), `EPIC` (2.5D GPU with zero-copy in-place SRAM compositing, EOF IRQ, and VL rotation/scaling).
- **GPIO and DMA**: `GPIO1` (PA00..PA57), `GPDMA1` (8 channels).
- **Storage and Connectivity**: `SDMMC1` and `SDMMC2` (TF and SDIO Wi-Fi, assigned by board profile), `USBDEV` (Mentor MUSB FS), `BLUETOOTH` (on-chip LCPU HCI).
- **Timers, Watchdog, RTC and Security**: `RTC` (AON), `LPTIM1` oneshot, `IWDT`, `TRNG`, `AES`.

## Wi-Fi (AIC8800 over SDIO)

Built with the `wifi` profile (`4-bit @ 48 MHz` SDIO DMA, 32 KB transfer buffer, pre-allocated zero-malloc TX pool, 1000 Hz tick, TCP SACK/OOO/Window Scale):

```bash
wifictl scan
wifictl connect <ssid>
wifictl status
wifictl loglevel [0..5]
wifictl disconnect
```

Tuning knobs are exposed in `menuconfig` under `SF57_WIFI_AIC` (`SDIO_WIDTH`, `SDIO_FREQ`, `SDIO_RX_BUFS`, `SDIO_TX_AGGR`, `LOG_LEVEL`).

## Bluetooth (SF32LB57x on-chip controller)

Pass `bluetooth` as the profile to `tools/build-images.sh`. The board routes the shared antenna to the SF32 radio.
The HCPU runs the openvela host and the LCPU runs the ROM controller.
The NuttX H4 character device for the host is `/dev/ttyHCI0`.

At the NSH prompt run `bluetoothd &`, then `bttool`. Enter the following commands at the bttool prompt.

```text
enable
state
get addr
scan start -t 1 -l 1 -m 2
scan stop
gatts register 3
gatts start 3
adv start -t adv_ind -m legacy -n SF32LB57
```

A BLE central can read the FF05 characteristic of service FF00 and write
to FF02. For Classic SPP, `set scanmode 2` and `spp start 5 1101` start
a discoverable RFCOMM server on channel 5. A ready proxy prints its local
port for `spp write <port> <text>`. The Wi-Fi profile selects the other
position of the RF switch. The radio driver and source provenance are
described in [the controller notes](chips/sf32lb57x/radio/README.md).

## CO5300 QSPI Display & EPIC 2.5D GPU (`display` / `epic`)

- **Display (`display`)**: Launches LVGL Widgets in the background on the 390 × 450 AMOLED panel over `/dev/lcd0` (native RGB565). The 40-pin connection routes CS to PA31, CLK to PA33, D0..D3 to PA39/38/37/32, TE to PA30, and reset via AW9523B `P1_7`. On boot, `sf57_display.c` safely probes PA37/PA38 and automatically enables 48 MHz 4-line QSPI (falling back to 1-line SPI if the SPI2 loopback jumper on J3 pins 21–22 is installed).
- **EPIC GPU (`epic`)**: Enables CO5300 zero-copy direct DMA (`CONFIG_SF57_CO5300_SHADOW_FB=n` + 2×2 `getareaalign`) and the standard LVGL v9 **`lv_draw_epic`** Draw Unit (`CONFIG_LV_USE_DRAW_EPIC=y`), supporting zero-copy in-place SRAM compositing, EOF IRQ completion, large-font A8 glyphs, and hardware VL arbitrary-angle rotation/scaling (including cached `RGB565A8 -> ARGB8565` packing).

Diagnostic commands at NSH:
- `lcdtest verify` / `lcdtest pattern` / `lcdtest status`
- `epictl check` (pixel accuracy across all 8 formats + 18 VL transform cases)
- `epictl panel` (on-panel RAMRD consistency vs SW)
- `epictl speed` (zero-copy cycles/pixel microbenchmark)
- `epictl sw|fill|all|status` (runtime A/B mode switch & hardware counters)

## Setting Up on Another Machine

The seven companion forks are under `https://github.com/chain01` on branch `feat/sf32lb57-vendor-arch`:
- Use [manifests/sf32lb57-local-manifest.xml](manifests/sf32lb57-local-manifest.xml) with `repo` (`repo sync`) to check out all 7 forks automatically, or follow the full step-by-step guide in [docs/DEV_SETUP.md](docs/DEV_SETUP.md).
- The outer `external` and `build` projects still track upstream. For the Bluetooth profile and macOS builds, apply the relevant [additional patches](patches/README.md).

## Build & Pack

```bash
cd /home/ubuntu/openvela
bash vendor/sifli/boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi/tools/build-images.sh \
     /home/ubuntu/openvela/cmake_out/sf57-epic epic
```

Supported profiles: `nsh`, `nsh-sram`, `peripherals`, `xts`, `rtc`, `perf-o3`, `amp-os`, `amp-o3`, `usbtest`, `adb`, `wifi`, `bluetooth`, `display`, `epic`, `phase2`, `epd`.

Outputs in `<out>/images/`: `ftab.bin`, `stage2.bin`, `hcpu.bin`, `images.json`.
