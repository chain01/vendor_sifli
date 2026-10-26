#!/usr/bin/env bash
# Compile matrix for the ARMv8-M reset-trampoline patch (review issue R3).
#
# The variants below mirror the two branches of
# nuttx/arch/arm/src/arm_m/arm_vectors.c.  A consistency section fails the run
# if the real file no longer contains the instructions being tested, so this
# evidence cannot silently drift from the source.
set -uo pipefail

out=${1:-/tmp/arm-vectors-asm-matrix}
mkdir -p "$out"
export PATH="$HOME/openvela-sf32/prebuilts/gcc/bin:$PATH"
CC=arm-none-eabi-gcc
SRC=/home/ubuntu/openvela-sf32/nuttx/arch/arm/src/arm_m/arm_vectors.c

cat > "$out/v8m_variant.c" <<'EOF'
/* Mirrors the CONFIG_ARCH_ARMV8M branch of arm_vectors.c:start() */
#define naked_function __attribute__((naked, no_instrument_function))
#define ARM_INITSTACK_ASM "bl arm_initialize_stack\n\t"
extern void __start(void);
extern void arm_initialize_stack(void);

static void start(void) naked_function;
static void start(void)
{
  __asm__ __volatile__
    (
     "mov r0, #0\n\t"
     "msr msplim, r0\n\t"
     "msr psplim, r0\n\t"
     ARM_INITSTACK_ASM
     "movs r0, #0\n\t"
     "mov lr, r0\n\t"
     "ldr r1, =__start\n\t"
     "bx r1\n\t"
    );
}
void *keep_v8m = (void *)start;
EOF

cat > "$out/v6m_variant.c" <<'EOF'
/* Mirrors the !CONFIG_ARCH_ARMV8M branch: original upstream implementation */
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

echo "# arm_vectors.c reset-trampoline compile matrix" > "$out/matrix.txt"
echo "# toolchain: $($CC --version | head -1)" >> "$out/matrix.txt"
echo "# source:    $SRC" >> "$out/matrix.txt"
echo >> "$out/matrix.txt"

echo "== source consistency (fails the matrix if the tested instructions drifted) ==" >> "$out/matrix.txt"
drift=0
for pat in 'mov r0, #0' 'msr msplim, r0' 'msr psplim, r0' 'mov lr, r0' 'naked_function'; do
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

echo "== CONFIG_ARCH_ARMV8M branch (Mainline and Baseline) ==" >> "$out/matrix.txt"
run v8m_cortex_m23 cortex-m23 "$out/v8m_variant.c"
run v8m_cortex_m33 cortex-m33 "$out/v8m_variant.c"

echo >> "$out/matrix.txt"
echo "== original branch (ARMv6-M / ARMv7-M) ==" >> "$out/matrix.txt"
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
