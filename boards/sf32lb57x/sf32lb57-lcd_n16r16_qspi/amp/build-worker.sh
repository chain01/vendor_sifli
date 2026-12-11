#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
dir=$(cd "$(dirname "$0")" && pwd)
core=$1
out=$2
cc=$3
objcopy=$4
opt=$5
case "$opt" in -O3|-Os) ;; *) echo "Unsupported optimization: $opt" >&2; exit 2;; esac
mkdir -p "$out"
(cd "$core" && md5sum -c coremark.md5)
flags=("$opt" "-DAMP_OPT=\"$opt\"" -mcpu=cortex-m33 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard
       -fno-strict-aliasing -fomit-frame-pointer -ffunction-sections -fdata-sections
       -I"$dir" -I"$core" -DPERFORMANCE_RUN=1 -Dmain=amp_coremark_entry)
objects=()
for src in "$dir"/worker.c "$dir"/worker_vectors.S "$core"/{core_main,core_list_join,core_matrix,core_state,core_util}.c; do
  obj="$out/$(basename "$src").o"
  "$cc" "${flags[@]}" -c "$src" -o "$obj"
  objects+=("$obj")
done
"$cc" "${flags[@]}" -nostartfiles -nostdlib -T"$dir/worker.ld" \
  -Wl,--gc-sections,--build-id=none,-Map="$out/worker.map" "${objects[@]}" -lc -lgcc -o "$out/worker.elf"
"$objcopy" -O binary "$out/worker.elf" "$out/worker.bin"
