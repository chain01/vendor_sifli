#!/usr/bin/env bash
set -euo pipefail
board=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$board/../../../../.." && pwd)
profile=${2:-nsh}
case "$profile" in
  nsh|peripherals|xts|rtc|perf-o3|amp-os|amp-o3|nsh-sram|usbtest|adb|wifi|bluetooth|display|epic|phase2|quickapp|epd|epd-quickapp) ;;
  *) echo "Expected nsh, peripherals, xts, rtc, perf-o3, amp-os, amp-o3, nsh-sram, usbtest, adb, wifi, bluetooth, display, epic, phase2, quickapp, epd or epd-quickapp" >&2; exit 2 ;;
esac
out=${1:-"$root/cmake_out/sf32lb57-lcd_n16r16_qspi_${profile}"}
out=$(realpath -m "$out")
host=$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m | sed 's/^arm64$/aarch64/')
cc="$root/prebuilts/gcc/$host/arm-none-eabi/bin/arm-none-eabi-gcc"
objcopy="${cc%gcc}objcopy"
if [[ $profile == quickapp || $profile == epd-quickapp ]]; then
    selection="$out/sf57-quickapp-dir.txt"
    if [[ -n ${SF57_QUICKAPP_DIR:-} ]]; then
        SF57_QUICKAPP_DIR=$(cd "$SF57_QUICKAPP_DIR" && pwd -P)
        export SF57_QUICKAPP_DIR
    fi
    if [[ -f $selection && $(cat "$selection") != "${SF57_QUICKAPP_DIR:-}" ]]; then
        printf '%s' "${SF57_QUICKAPP_DIR:-}" > "$selection"
    fi
fi
cd "$root"
./build.sh "./${board#"$root/"}"/configs/"$profile" --cmake -b "$out" -j"${JOBS:-8}"
mkdir -p "$out/images"
flags=(-mcpu=cortex-m33 -mthumb -Os -ffreestanding -fno-builtin -nostdlib -I"$board/include" -I"$root/vendor/sifli/chips/sf32lb57x")
layout=lcd
if [[ $profile == epd || $profile == epd-quickapp ]]; then
    grep -qx 'CONFIG_SF57_BOARD_EPD=y' "$out/.config"
    flags+=(-DCONFIG_SF57_BOARD_EPD=1)
    layout=epd
elif grep -qx 'CONFIG_SF57_BOARD_EPD=y' "$out/.config"; then
    echo "EPD output directory reused for $profile" >&2
    exit 1
fi
"$cc" "${flags[@]}" -E -P -x c "$board/boot/stage2.ld" -o "$out/stage2.ld"
"$cc" "${flags[@]}" "$board/boot/stage2.S" "$board/boot/stage2.c" -T"$out/stage2.ld" -Wl,--build-id=none,-Map="$out/stage2.map" -o "$out/stage2.elf"
"$objcopy" -O binary "$out/stage2.elf" "$out/stage2.bin"
python3 "$board/tools/pack.py" --board "$layout" "$out/stage2.bin" "$out/nuttx.bin" "$out/images"
