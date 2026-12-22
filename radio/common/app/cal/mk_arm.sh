#!/bin/sh
# R4-d: cross-build of the calibration for Cortex-A7 (object files only, no linking) — flags as in common/app/mk.sh:
#   skew_cal.c — like dsp/*.c (CFLAGS + -O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp);
#   check_soft.c — the header in radio/ code (CFLAGS, -mfloat-abi=soft without -mfpu): interface without float.
#   sh common/app/cal/mk_arm.sh → cal/build/*.o, sizes, stack, external symbols. Sends nothing to the device.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
APP="$HERE/.."
OUT="$HERE/build"
rm -rf "$OUT"; mkdir -p "$OUT"
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror -I$APP/core -I$APP/radio -I$APP/dsp -I$APP/ui -I$APP/fm -I$HERE"
DSPFLAGS="-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp"
${TC}gcc $CFLAGS $DSPFLAGS -fstack-usage -c "$HERE/skew_cal.c" -o "$OUT/skew_cal.o"
${TC}gcc $CFLAGS -fstack-usage -c "$HERE/check_soft.c" -o "$OUT/check_soft.o"
${TC}size -A "$OUT/skew_cal.o" | grep -E "^\.(text|data|bss|rodata)" | awk '{s[$1 ~ /^\.text/ ? "text" : $1 ~ /^\.bss/ ? "bss" : $1 ~ /^\.rodata/ ? "rodata" : "data"] += $2} END {for (k in s) print k, s[k]}'
echo "external symbols (provided by libgcc/the app):"; ${TC}nm -u "$OUT/skew_cal.o" | tr '\n' ' '; echo
echo "stack: largest frames (bytes):"; sort -t'	' -k2 -n -r "$OUT"/skew_cal.su | head -4
echo "VFP/NEON instructions in check_soft.o (must be 0):"; ${TC}objdump -d "$OUT/check_soft.o" | grep -cE "\bv(ld|st|add|mul|mla|mov|cvt|sub|div)" || true
# size after --gc-sections (as in the app: only what is reachable from the API remains) + libgcc
U=""; for s in skew_cal_start skew_cal_poll skew_cal_feed skew_cal_bytes skew_cal_revert_bytes skew_cal_applied skew_cal_abort skew_cal_word skew_cal_why; do U="$U -u $s"; done
${TC}ld --gc-sections -e skew_cal_start $U -o "$OUT/gc.elf" "$OUT/skew_cal.o" $(${TC}gcc -marm -mcpu=cortex-a7 -mfloat-abi=soft -print-libgcc-file-name)
echo "after gc (text data bss):"; ${TC}size "$OUT/gc.elf" | tail -1
