#!/usr/bin/env bash
set -euo pipefail
board=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$board/../../../../.." && pwd)
profile=${2:-nsh}
case "$profile" in
  nsh|peripherals|xts|rtc|perf-o3|amp-os|amp-o3|nsh-sram|usbtest|adb|wifi|bluetooth|display|epic) ;;
  *) echo "Expected nsh, peripherals, xts, rtc, perf-o3, amp-os, amp-o3, nsh-sram, usbtest, adb, wifi, bluetooth, display or epic" >&2; exit 2 ;;
esac
out=${1:-"$root/cmake_out/sf32lb57-lcd_n16r16_qspi_${profile}"}
out=$(realpath -m "$out")
cc="$root/prebuilts/gcc/linux-x86_64/arm-none-eabi/bin/arm-none-eabi-gcc"
objcopy="${cc%gcc}objcopy"
cd "$root"
./build.sh "./${board#"$root/"}"/configs/"$profile" --cmake -b "$out" -j8
mkdir -p "$out/images"
flags=(-mcpu=cortex-m33 -mthumb -Os -ffreestanding -fno-builtin -nostdlib -I"$board/include" -I"$root/vendor/sifli/chips/sf32lb57x")
"$cc" -E -P -x c -I"$board/include" "$board/boot/stage2.ld" -o "$out/stage2.ld"
"$cc" "${flags[@]}" "$board/boot/stage2.S" "$board/boot/stage2.c" -T"$out/stage2.ld" -Wl,--build-id=none,-Map="$out/stage2.map" -o "$out/stage2.elf"
"$objcopy" -O binary "$out/stage2.elf" "$out/stage2.bin"
python3 "$board/tools/pack.py" "$out/stage2.bin" "$out/nuttx.bin" "$out/images"
