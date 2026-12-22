#!/bin/sh
# R4-b: build ui.c for the device into an object file (no linking) with the app/mk.sh flags + sizes per section.
#   sh mk_target.sh [output_folder]   (default /tmp/radio-scratch/ui)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-/tmp/radio-scratch/ui}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror"
mkdir -p "$OUT"
${TC}gcc $CFLAGS -I"$HERE" -c "$HERE/ui.c" -o "$OUT/ui.o"
${TC}size -A "$OUT/ui.o" | awk '$2 > 0 && $1 ~ /^\./ { n = $1; sub(/\..*/, "", n); split($1, p, "."); t[p[2]] += $2 } END { for (k in t) printf "%-8s %7d\n", k, t[k] }' | sort
echo "external symbols (must be empty):"; ${TC}nm -u "$OUT/ui.o" || true
echo "float/VFP instructions:"; ${TC}objdump -d "$OUT/ui.o" | grep -cE '\bv(ld|st|mov|add|mul|cvt|div|sub)' || true
echo "large objects:"; ${TC}nm -S --size-sort "$OUT/ui.o" | tail -8
