# Companion Patches for Upstream openvela Repositories

`vendor/sifli` is self-contained for all SF32LB57x chip drivers, board BSP, display panel driver, Wi-Fi driver, Bluetooth radio driver, and LVGL `lv_draw_epic` GPU draw unit.

## With the seven SF57 forks

The [local manifest](../manifests/sf32lb57-local-manifest.xml) tracks the seven
`chain01` feature branches. Other dependencies need the companion patches
below. Run only the relevant commands from
the openvela workspace root on a fresh checkout.

```sh
# For macOS hosts. Tested with build 32f8682471063742490f1018eadd38aa68f24fb2.
p="$PWD/vendor/sifli/patches/build/0001-darwin-tools.patch"
git -C build apply --check "$p" && git -C build apply "$p"

# For the bluetooth profile. Tested with external d9e64b2e829238914f0d1d249ada2e562af34870.
p="$PWD/vendor/sifli/patches/external/0001-zblue-psa-and-settings.patch"
git -C external apply --check "$p" && git -C external apply "$p"

# For quickapp. Checks all patches first and skips already applied ones.
# On macOS also set up the Python environment in docs/SF57_QUICKAPP.md.
vendor/sifli/tools/sf57/apply-quickapp-patches.sh
```

The second change belongs in the **outer** `external` project. It selects the
available PSA backend and exposes settings headers. If a check fails, inspect
the local diff and use `git apply --reverse --check` to check for an already
applied patch. Do not discard unrelated changes.

## Without the companion forks

These patches are also available for manual integration. Apply the earlier
changes first. The additional patches below were verified against the listed
fork parents. Check for upstream changes before applying them elsewhere.

| Patch | Target Repo | Required For | Summary |
| --- | --- | --- | --- |
| `apps/0002-darwin-jidl-generator.patch` | `apps/` | `quickapp` on macOS | Use the Python JIDL generator for SF57, tested on `5f6b9a4676` |
| `feature/0001` through `0004` | `frameworks/runtimes/feature/` | `quickapp` | Writable storage, brightness backend, package paths and JS field names, tested on `233ddc91d0` |
| `uv/0001-uv-db-commit-status.patch` | `frameworks/system/utils/uv/` | `quickapp` | Propagate database commit errors and keep failed requests out of the pending queue, tested on `e1fcccc814` |
| `nuttx/0001-nuttx-generic-ldscript-timer-spi-fixes.patch` | `nuttx/` | All profiles (recommended) | `LD_SCRIPT_DEPENDS` / `LINK_DEPENDS` rebuild trigger, `spi_transfer` lock error propagation, `arch_timer` second-rollover atomicity |
| `lvgl/0001-lvgl-add-draw-epic-and-nuttx-lcd-async-flush.patch` | `apps/graphics/lvgl/lvgl/` | `display`, `epic` | Standard `LV_USE_DRAW_EPIC` Kconfig + `lv_draw_epic_init()` hook, plus `LV_NUTTX_LCD_ASYNC_FLUSH` & `LV_NUTTX_LCD_STATIC_BUFFER_BYTES` double-buffered partial SRAM draw tiles |
| `bluetooth/0001-zblue-sf57-bt-fixes.patch` | `external/zblue/zblue/` | `bluetooth` | Section/ATT/Classic AVRCP/L2CAP/SDP compatibility fixes |
| `bluetooth/0002-frameworks-bluetooth-sf57-fixes.patch` | `frameworks/connectivity/bluetooth/` | `bluetooth` | IPC socket client, Zephyr SAL GATT server, and SPP tool fixes |
| `apps/0001-drivertest-guard-gpio-test-config.patch` | `apps/` | `xts` / `drivertest` with `CONFIG_DEV_GPIO=y` | Guard `cmocka_driver_gpio` with `CONFIG_TESTING_DRIVER_GPIO` |
| `coremark/0001-coremark-restore-eembc-checksum.patch` | `apps/benchmarks/coremark/coremark/` | `perf-o3`, `amp-o3` | Restore EEMBC list workload checksum |
| `nuttx/0002-audio-mmcsd-timers-net-build.patch` | `nuttx/` | `phase2`, `epd`, timer and networking users | SD High Speed, audio completion, RTC, oneshot, checksum and portable build helper. Parent `27e47b7a12` |
| `lvgl/0002-nuttx-lcd-health-and-alignment.patch` | `apps/graphics/lvgl/lvgl/` | LCD profiles | Panel health check and alignment fallback. Parent `442dd41bf7` |
| `bluetooth/0003-frameworks-zblue-headers.patch` | `frameworks/connectivity/bluetooth/` | `bluetooth` | Propagate zblue headers. Parent `2be99aff4c` |

### Manual patch order

```bash
# 1. Recommended core NuttX fixes
git -C nuttx apply ../vendor/sifli/patches/nuttx/0001-nuttx-generic-ldscript-timer-spi-fixes.patch
git -C nuttx apply ../vendor/sifli/patches/nuttx/0002-audio-mmcsd-timers-net-build.patch

# 2. Required for display & epic profiles (LVGL v9 lv_draw_epic + async partial SRAM flush)
git -C apps/graphics/lvgl/lvgl apply ../../../../vendor/sifli/patches/lvgl/0001-lvgl-add-draw-epic-and-nuttx-lcd-async-flush.patch
git -C apps/graphics/lvgl/lvgl apply ../../../../vendor/sifli/patches/lvgl/0002-nuttx-lcd-health-and-alignment.patch

# 3. Optional: required only for bluetooth profile
git -C external/zblue/zblue apply ../../../vendor/sifli/patches/bluetooth/0001-zblue-sf57-bt-fixes.patch
git -C frameworks/connectivity/bluetooth apply ../../../vendor/sifli/patches/bluetooth/0002-frameworks-bluetooth-sf57-fixes.patch
git -C frameworks/connectivity/bluetooth apply ../../../vendor/sifli/patches/bluetooth/0003-frameworks-zblue-headers.patch

# 4. Optional: required only for xts/drivertest or CoreMark benchmarks
git -C apps apply ../vendor/sifli/patches/apps/0001-drivertest-guard-gpio-test-config.patch
git -C apps/benchmarks/coremark/coremark apply ../../../../vendor/sifli/patches/coremark/0001-coremark-restore-eembc-checksum.patch
```

For macOS or Bluetooth, also apply the applicable upstream patch from the
first section. The `usbtest` profile expects the `apps/examples/usbrx` test
application from the companion apps fork.
