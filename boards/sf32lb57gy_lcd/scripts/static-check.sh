#!/usr/bin/env bash
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/static-check.sh
#
# Static verification of a built SF32LB57GY LCD ELF image (M1A scope):
# vector/entry contract, LMA/VMA, RAM boundaries, toolchain attributes and
# absence of vendor-HAL / RT-Thread objects.
#
# Usage: static-check.sh <path-to-nuttx-elf>
# Exit status: 0 when every check passes, 1 otherwise.
#
# This script only reads the build output.  It never writes to the board.
# ##############################################################################

set -uo pipefail

: "${1:?usage: static-check.sh <nuttx-elf>}"

elf="$1"
if [ ! -f "$elf" ]; then
  echo "FAIL: no such file: $elf" >&2
  exit 1
fi

if ! command -v arm-none-eabi-readelf >/dev/null 2>&1; then
  echo "FAIL: arm-none-eabi-* not in PATH (source scripts/env.sh)" >&2
  exit 1
fi

READELF=arm-none-eabi-readelf
NM=arm-none-eabi-nm
OBJDUMP=arm-none-eabi-objdump
SIZE=arm-none-eabi-size

IMAGE_BASE=$((0x12200000))
IMAGE_LIMIT=$((0x12400000))
RAM_BASE=$((0x20000000))
# End of the NuttX RAM window: HPSYS RAM0 only.  The SFBL bootloader image is
# loaded at 0x20020000 (ftab[3].xip_base read back from the board), so the
# heap must never reach it.
RAM_LIMIT=$((0x20020000))
IDLE_STACK_MIN=1024

fail=0
ok()   { printf 'PASS  %s\n' "$*"; }
bad()  { printf 'FAIL  %s\n' "$*"; fail=1; }
info() { printf '      %s\n' "$*"; }
hx()   { printf '0x%08x' "$1"; }

# Symbol address (decimal) from nm; empty when absent.
sym() { "$NM" "$elf" 2>/dev/null | awk -v s="$1" '$3 == s { print "0x" $1; exit }'; }

# objdump -h gives clean columns: $2 name, $3 size, $4 VMA, $5 LMA.
sec_field() {
  "$OBJDUMP" -h "$elf" | awk -v s="$1" -v f="$2" '$2 == s { print $f; exit }'
}

# Read one 32-bit little-endian word at a decimal address.
read_word() {
  local addr=$1 hexline word
  hexline=$(printf '%08x' "$addr")
  word=$("$OBJDUMP" -s --start-address="$addr" --stop-address="$((addr + 4))" "$elf" |
         awk -v a="$hexline" '$1 == a { print $2; exit }')
  [ -n "$word" ] || return 1
  printf '%d' "0x${word:6:2}${word:4:2}${word:2:2}${word:0:2}"
}

echo "=== image: $elf ==="
"$SIZE" "$elf"
sha256sum "$elf" 2>/dev/null | sed 's/^/      sha256 /'

echo
echo "=== 1. entry and vector table ==="

vectors=$(sym _vectors)
start=$(sym __start)

[ -n "$vectors" ] || bad "_vectors symbol not found"
[ -n "$start" ]   || bad "__start symbol not found"

if [ -n "$vectors" ]; then
  info "_vectors = $vectors"
  if [ "$((vectors))" -eq "$IMAGE_BASE" ]; then
    ok "vector table is at the image base $(hx $IMAGE_BASE)"
  else
    bad "vector table at $vectors, expected $(hx $IMAGE_BASE)"
  fi

  info "first 16 bytes at the image base (KEEP(*(.vectors)) is at .text start):"
  "$OBJDUMP" -s -j .text --start-address="$IMAGE_BASE" \
             --stop-address="$((IMAGE_BASE + 16))" "$elf" | sed 's/^/      /' | tail -2
fi

msp=$(read_word "$IMAGE_BASE") || bad "cannot read vector[0] (initial MSP)"
rst=$(read_word "$((IMAGE_BASE + 4))") || bad "cannot read vector[1] (reset)"

info "initial MSP        = $(hx "${msp:-0}")"
info "reset vector       = $(hx "${rst:-0}")"

if [ "${msp:-0}" -ge "$RAM_BASE" ] && [ "${msp:-0}" -le "$RAM_LIMIT" ]; then
  ok "initial MSP is inside the NuttX RAM window"
else
  bad "initial MSP $(hx "${msp:-0}") is outside $(hx $RAM_BASE)..$(hx $RAM_LIMIT)"
fi

if [ $(( ${msp:-1} % 8 )) -eq 0 ]; then
  ok "initial MSP is 8-byte aligned"
else
  bad "initial MSP is not 8-byte aligned"
fi

if [ $(( ${rst:-0} & 1 )) -eq 1 ]; then
  ok "reset vector has the Thumb bit set"
else
  bad "reset vector does not have the Thumb bit set ($(hx "${rst:-0}"))"
fi

# ARMv8-M boards enter through the generic arm_vectors.c trampoline (start),
# which loads MSP/PSP in arm_initialize_stack() and then branches to __start.
# Verify that chain rather than expecting vector[1] == __start.
intarget=$(( ${rst:-0} & ~1 ))
if [ -n "$start" ] && [ "$intarget" -ge "$IMAGE_BASE" ] && [ "$intarget" -lt "$IMAGE_LIMIT" ]; then
  info "reset target disassembly:"
  "$OBJDUMP" -d --start-address="$intarget" --stop-address="$((intarget + 96))" "$elf" |
    sed -n '/>:/,$p' | sed 's/^/      /' | head -24

  start_thumb=$(printf '%08x' "$((start + 1))")
  if "$OBJDUMP" -d --start-address="$intarget" --stop-address="$((intarget + 96))" "$elf" |
       grep -q "$start_thumb"; then
    ok "reset trampoline branches to __start ($(hx "$start"), Thumb)"
  else
    bad "reset trampoline does not reference __start"
  fi
else
  bad "reset vector does not point into the image"
fi

echo
echo "=== 2. section load/exec addresses ==="

info "section VMA/LMA table (objdump -h):"
"$OBJDUMP" -h "$elf" |
  awk '$2 ~ /^\.(text|data|bss|ramfunc)$/ { printf "      %-9s size=0x%-8s vma=0x%s lma=0x%s\n", $2, $3, $4, $5 }'

section_addr() { printf '%d' "0x$(sec_field "$1" 4)"; }
section_size() { printf '%d' "0x$(sec_field "$1" 3)"; }
section_lma()  { printf '%d' "0x$(sec_field "$1" 5)"; }

check_range() {
  local name="$1" a="$2" s="$3" lo="$4" hi="$5"
  if [ "$a" -ge "$lo" ] && [ $((a + s)) -le "$hi" ]; then
    ok "$name [$(hx "$a"), $(hx $((a + s)))) is inside $(hx "$lo")..$(hx "$hi")"
  else
    bad "$name [$(hx "$a"), $(hx $((a + s)))) escapes $(hx "$lo")..$(hx "$hi")"
  fi
}

text_addr=$(section_addr .text)
data_addr=$(section_addr .data)
data_size=$(section_size .data)
data_lma=$(section_lma .data)
ramf_addr=$(section_addr .ramfunc)
ramf_size=$(section_size .ramfunc)
ramf_lma=$(section_lma .ramfunc)
bss_addr=$(section_addr .bss)
bss_size=$(section_size .bss)

if [ "$text_addr" -eq "$IMAGE_BASE" ]; then
  ok ".text starts at the image base $(hx $IMAGE_BASE)"
else
  bad ".text starts at $(hx "$text_addr"), expected $(hx $IMAGE_BASE)"
fi

check_range ".data (VMA)" "$data_addr" "$data_size" "$RAM_BASE" "$RAM_LIMIT"
check_range ".bss  (VMA)" "$bss_addr" "$bss_size" "$RAM_BASE" "$RAM_LIMIT"
check_range ".data (LMA)" "$data_lma" "$data_size" "$IMAGE_BASE" "$IMAGE_LIMIT"

if [ "$ramf_size" -gt 0 ]; then
  check_range ".ramfunc (VMA)" "$ramf_addr" "$ramf_size" "$RAM_BASE" "$RAM_LIMIT"
  check_range ".ramfunc (LMA)" "$ramf_lma" "$ramf_size" "$IMAGE_BASE" "$IMAGE_LIMIT"
else
  info ".ramfunc is empty (CONFIG_ARCH_RAMFUNCS is not set)"
fi

eronly=$(sym _eronly)
info "_eronly            = ${eronly:-missing}"
if [ -n "$eronly" ] && [ "$((eronly))" -eq "$data_lma" ]; then
  ok "_eronly equals the .data load address (__start copy source)"
else
  bad "_eronly does not equal the .data load address"
fi

echo
echo "=== 3. stack / heap boundary ==="

ebss=$(sym _ebss)
info "_ebss              = ${ebss:-missing}"

# g_idle_topstack is a const object in .rodata: its address is in flash and
# its value is the heap start.  Read the stored word, not the symbol address.
idle_sym=$(sym g_idle_topstack)
if [ -n "$idle_sym" ]; then
  idle_top=$(read_word "$((idle_sym))") || bad "cannot read g_idle_topstack value"
fi

if [ -n "${idle_top:-}" ]; then
  info "g_idle_topstack    = $(hx "$idle_top") (stored at $idle_sym)"
  if [ $((idle_top - ebss)) -ge "$IDLE_STACK_MIN" ] && [ "$idle_top" -le "$RAM_LIMIT" ]; then
    ok "IDLE stack sits between _ebss and the RAM limit"
  else
    bad "IDLE stack boundary is inconsistent (_ebss=$(hx "$ebss"), top=$(hx "$idle_top"))"
  fi
  if [ "$idle_top" -eq "${msp:-0}" ]; then
    ok "g_idle_topstack equals the initial MSP (top of the IDLE stack)"
  else
    bad "g_idle_topstack ($(hx "$idle_top")) differs from the initial MSP"
  fi
  info "heap               = $(hx "$idle_top")..$(hx $RAM_LIMIT) ($(( (RAM_LIMIT - idle_top) / 1024 )) KiB)"
else
  bad "g_idle_topstack symbol not found or unreadable"
fi

# The interrupt stack is allocated by arch/arm/src/arm_m/arm_exception.S into
# .bss; report the symbol so the reviewer can see it exists.
istack=$(sym g_intstackalloc)
info "g_intstackalloc    = ${istack:-missing (CONFIG_ARCH_INTERRUPTSTACK <= 7)}"

echo
echo "=== 4. toolchain / ABI ==="

"$READELF" -h "$elf" | awk '/Machine|Flags|Entry point/ { print "      " $0 }'
"$READELF" -A "$elf" | awk '/Tag_/ { print "      " $0 }' | head -20

if "$READELF" -A "$elf" | grep -q 'Tag_CPU_arch: v8-M'; then
  ok "ELF is tagged ARMv8-M"
else
  bad "ELF is not tagged ARMv8-M"
fi

if "$READELF" -A "$elf" | grep -q 'Tag_ABI_VFP_args: VFP registers'; then
  ok "hard-float ABI (VFP registers) is declared"
else
  bad "hard-float ABI tag missing (CONFIG_ARCH_FPU)"
fi

echo
echo "=== 5. no vendor HAL / RT-Thread in the image ==="

for forbidden in HAL_Init rt_thread_create rt_hw_interrupt_install \
                 SystemPowerOnModeInit HAL_RCC_ClockConfig HAL_GPIO_Init; do
  if "$NM" "$elf" 2>/dev/null | grep -qw "$forbidden"; then
    bad "forbidden symbol present: $forbidden"
  else
    ok "absent: $forbidden"
  fi
done

undefined=$("$NM" -u "$elf")
if [ -z "$undefined" ]; then
  ok "no undefined symbols"
else
  bad "undefined symbols:"
  printf '%s\n' "$undefined" | sed 's/^/      /'
fi

echo
echo "=== 6. chip objects that made it into the image ==="
"$NM" "$elf" | awk '$3 ~ /^(__start|up_irqinitialize|up_enable_irq|up_disable_irq|up_prioritize_irq|up_allocate_heap|up_putc|arm_lowputc|board_app_initialize)$/ { printf "      %-22s 0x%s\n", $3, $1 }'

echo
if [ "$fail" -eq 0 ]; then
  echo "RESULT: PASS"
else
  echo "RESULT: FAIL"
fi
exit "$fail"
