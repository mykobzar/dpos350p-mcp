#!/bin/sh
# R4-a: cross-build check (object files only, no linking) for Cortex-A7 bare-metal.
# Task flags + -marm -std=gnu11 -Wall -Wextra (as in the app, common/app/mk.sh, dsp/ files).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OUT="$HERE/build/arm"
rm -rf "$OUT"; mkdir -p "$OUT"
F="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -O2 -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fno-tree-loop-distribute-patterns -fstack-usage"
for s in dab_math dab_fft dab_tab dab_vit dab_vit_neon dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx; do
	${TC}gcc $F -I"$HERE" -c "$HERE/$s.c" -o "$OUT/$s.o"
done
${TC}ld -r -o "$OUT/dab_all.o" "$OUT"/dab_*.o
${TC}size -t "$OUT"/dab_[a-z]*.o | grep -v dab_all
echo "external symbols (must be provided by the environment/libgcc):"; ${TC}nm -u "$OUT/dab_all.o"
echo "stack: largest function frames (bytes):"; cat "$OUT"/*.su | sort -t'	' -k2 -n -r | head -5
