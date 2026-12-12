# Companion Patches for Upstream openvela Repositories

`vendor/sifli` is self-contained for all SF32LB57x chip drivers, board BSP, display panel driver, Wi-Fi driver, Bluetooth radio driver, and LVGL `lv_draw_epic` GPU draw unit.

When setting up a fresh openvela tree on another machine, apply only the patches required for the profiles you plan to build:

| Patch | Target Repo | Required For | Summary |
| --- | --- | --- | --- |
| `nuttx/0001-nuttx-generic-ldscript-timer-spi-fixes.patch` | `nuttx/` | All profiles (recommended) | `LD_SCRIPT_DEPENDS` / `LINK_DEPENDS` rebuild trigger, `spi_transfer` lock error propagation, `arch_timer` second-rollover atomicity |
| `lvgl/0001-lvgl-add-draw-epic-and-nuttx-lcd-async-flush.patch` | `apps/graphics/lvgl/lvgl/` | `display`, `epic` | Standard `LV_USE_DRAW_EPIC` Kconfig + `lv_draw_epic_init()` hook, plus `LV_NUTTX_LCD_ASYNC_FLUSH` & `LV_NUTTX_LCD_STATIC_BUFFER_BYTES` double-buffered partial SRAM draw tiles |
| `bluetooth/0001-zblue-sf57-bt-fixes.patch` | `external/zblue/zblue/` | `bluetooth` | Section/ATT/Classic AVRCP/L2CAP/SDP compatibility fixes |
| `bluetooth/0002-frameworks-bluetooth-sf57-fixes.patch` | `frameworks/connectivity/bluetooth/` | `bluetooth` | IPC socket client, Zephyr SAL GATT server, and SPP tool fixes |
| `apps/0001-drivertest-guard-gpio-test-config.patch` | `apps/` | `xts` / `drivertest` with `CONFIG_DEV_GPIO=y` | Guard `cmocka_driver_gpio` with `CONFIG_TESTING_DRIVER_GPIO` |
| `coremark/0001-coremark-restore-eembc-checksum.patch` | `apps/benchmarks/coremark/coremark/` | `perf-o3`, `amp-o3` | Restore EEMBC list workload checksum |

## Apply Commands (from openvela workspace root)

```bash
# 1. Recommended core NuttX fixes
git -C nuttx apply ../vendor/sifli/patches/nuttx/0001-nuttx-generic-ldscript-timer-spi-fixes.patch

# 2. Required for display & epic profiles (LVGL v9 lv_draw_epic + async partial SRAM flush)
git -C apps/graphics/lvgl/lvgl apply ../../../../vendor/sifli/patches/lvgl/0001-lvgl-add-draw-epic-and-nuttx-lcd-async-flush.patch

# 3. Optional: required only for bluetooth profile
git -C external/zblue/zblue apply ../../../vendor/sifli/patches/bluetooth/0001-zblue-sf57-bt-fixes.patch
git -C frameworks/connectivity/bluetooth apply ../../../vendor/sifli/patches/bluetooth/0002-frameworks-bluetooth-sf57-fixes.patch

# 4. Optional: required only for xts/drivertest or CoreMark benchmarks
git -C apps apply ../vendor/sifli/patches/apps/0001-drivertest-guard-gpio-test-config.patch
git -C apps/benchmarks/coremark/coremark apply ../../../../vendor/sifli/patches/coremark/0001-coremark-restore-eembc-checksum.patch
```

> Note: The `usbtest` profile enables `CONFIG_EXAMPLES_USBRX=y`, which expects an optional `apps/examples/usbrx` test app if used; all other profiles (`nsh`, `peripherals`, `wifi`, `bluetooth`, `display`, `epic`, `adb`, `rtc`, `perf-o3`, `amp-*`) require only `vendor/sifli` plus the relevant patches above.
