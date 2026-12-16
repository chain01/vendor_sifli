#!/usr/bin/env bash
# Assemble the actual SF32 reset entry and the historical generic control.
set -uo pipefail

out=${1:-/tmp/arm-vectors-asm-matrix}
mkdir -p "$out"
export PATH="$HOME/openvela-sf32/prebuilts/gcc/bin:$PATH"
CC=arm-none-eabi-gcc
SRC="$(cd "$(dirname "$0")/../../.." && pwd)/chips/sf32/sf32_vectors.c"
{
  echo '#define CONFIG_ARCH_INTERRUPTSTACK 2048'
  echo '#define naked_function __attribute__((naked, no_instrument_function))'
  sed -n '/^#if CONFIG_ARCH_INTERRUPTSTACK/,/^}/p' "$SRC"
  echo 'void *keep_v8m = (void *)sf32_reset;'
} > "$out/v8m_variant.c"

cat > "$out/v6m_variant.c" <<'EOF'
/* Mirrors the !SF32 reset entry: original upstream implementation */
extern void __start(void);
extern void arm_initialize_stack(void);

static void start(void)
{
  arm_initialize_stack();
  __asm__ __volatile__ ("mov lr, %0\n\t"
                        "bx      %1\n\t"
                        :
                        : "r"(0), "r"(__start));
}
void *keep_v6m = (void *)start;
EOF

echo "# SF32 reset-trampoline compile matrix" > "$out/matrix.txt"
echo "# toolchain: $($CC --version | head -1)" >> "$out/matrix.txt"
echo "# source:    $SRC" >> "$out/matrix.txt"
echo >> "$out/matrix.txt"

echo "== source consistency (fails the matrix if the tested instructions drifted) ==" >> "$out/matrix.txt"
drift=0
for pat in 'movs r0, #0' 'msr msplim, r0' 'msr psplim, r0' 'mov lr, r0' 'naked_function'; do
  if grep -q "$pat" "$SRC"; then
    echo "PASS  source contains: $pat" >> "$out/matrix.txt"
  else
    echo "FAIL  source is missing: $pat" >> "$out/matrix.txt"
    drift=1
  fi
done
echo >> "$out/matrix.txt"

run() {
  local name=$1 cpu=$2 file=$3
  if $CC -mcpu="$cpu" -mthumb -Os -c "$file" -o "$out/$name.o" \
        >>"$out/matrix.txt" 2>&1; then
    echo "PASS  $name ($cpu)" >> "$out/matrix.txt"
  else
    echo "FAIL  $name ($cpu)" >> "$out/matrix.txt"
    drift=1
  fi
}

echo "== SF32 reset entry (Mainline and Baseline) ==" >> "$out/matrix.txt"
run v8m_cortex_m23 cortex-m23 "$out/v8m_variant.c"
run v8m_cortex_m33 cortex-m33 "$out/v8m_variant.c"

echo >> "$out/matrix.txt"
echo "== historical control (ARMv6-M / ARMv7-M) ==" >> "$out/matrix.txt"
run v6m_cortex_m0p cortex-m0plus "$out/v6m_variant.c"
run v6m_cortex_m3  cortex-m3     "$out/v6m_variant.c"
run v6m_cortex_m4  cortex-m4     "$out/v6m_variant.c"
run v6m_cortex_m7  cortex-m7     "$out/v6m_variant.c"

echo >> "$out/matrix.txt"
if [ "$drift" -eq 0 ]; then
  echo "RESULT: PASS" >> "$out/matrix.txt"
else
  echo "RESULT: FAIL" >> "$out/matrix.txt"
fi

cat "$out/matrix.txt"
exit "$drift"
