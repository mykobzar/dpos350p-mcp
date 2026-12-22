#!/bin/sh
# R4-v: cross-build check (object files only, no linking) for Cortex-A7 bare-metal — flags as in dab/c/mk_arm.sh.
# NEON=1 sh mk_arm.sh — the same with NEON FIR kernels (-DFM_NEON=1; not checked on PC ❓).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OUT="$HERE/build/arm"
rm -rf "$OUT"; mkdir -p "$OUT"
F="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -O2 -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fno-tree-loop-distribute-patterns -fstack-usage"
[ "${NEON:-0}" = 1 ] && F="$F -DFM_NEON=1"
for s in fm_math fm_dsp fm_rds fm_front fm_meas fm_pll fm_rdsdem fm_audio fm_rx; do
	${TC}gcc $F -I"$HERE" -c "$HERE/$s.c" -o "$OUT/$s.o"
done
${TC}ld -r -o "$OUT/fm_all.o" "$OUT"/fm_*.o
${TC}size "$OUT"/fm_[a-z]*.o | grep -v fm_all
echo "total (fm_all.o):"; ${TC}size "$OUT/fm_all.o" | tail -1
echo "external symbols (must be provided by the environment/libgcc):"; ${TC}nm -u "$OUT/fm_all.o"
echo "stack: largest function frames (bytes):"; cat "$OUT"/*.su | sort -t'	' -k2 -n -r | head -6
cat > "$OUT/sz.c" <<'X'
#include "fm_rx.h"
char sz_rx[sizeof(fm_rx_t)], sz_fe[sizeof(fm_front_t)], sz_m[sizeof(fm_meas_t)], sz_pll[sizeof(fm_pll_t)], sz_rds[sizeof(fm_rds_t)],
     sz_rd[sizeof(fm_rdsdem_t)], sz_rs[sizeof(fm_resamp_t)];
X
${TC}gcc $F -I"$HERE" -c "$OUT/sz.c" -o "$OUT/sz.o"
echo "sizeof (bytes):"; ${TC}nm -S --radix=d "$OUT/sz.o" | awk '{printf "  %-8s %d\n", $4, $2}'
