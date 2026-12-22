#!/bin/sh
# R4-g: NEON Viterbi on real NEON (in the unicorn emulator, Cortex-A7 model): built with the same flag set as mk_arm.sh,
# inputs — real chain calls (vit_both.c dump from t_fic_vn/t_msc_vn), NEON compared with the scalar, and instruction counts.
#   sh test/vitneon_arm.sh        (requires: make -C test -f vitneon.mk all; .venv with unicorn)
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
PY=${PY:-python3}
SCR=/tmp/radio-scratch
OUT="$HERE/build/arm_vn"
rm -rf "$OUT"; mkdir -p "$OUT"
F="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -O2 -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fno-tree-loop-distribute-patterns"
for s in dab_math dab_fft dab_tab dab_vit dab_vit_neon; do
	${TC}gcc $F -I"$HERE" -c "$HERE/$s.c" -o "$OUT/$s.o"
done
${TC}gcc $F -I"$HERE" -c "$HERE/test/vit_arm.c" -o "$OUT/vit_arm.o"
${TC}size "$OUT/dab_vit.o" "$OUT/dab_vit_neon.o"
${TC}ld -T "$HERE/test/vit_arm.ld" --gc-sections --no-warn-rwx-segments -u vt_init -o "$OUT/vit.elf" "$OUT"/*.o $(${TC}gcc $F -print-libgcc-file-name)
${TC}objcopy -O binary --only-section=.text --only-section=.rodata --only-section=.data "$OUT/vit.elf" "$OUT/vit.bin"
${TC}nm -n "$OUT/vit.elf" > "$OUT/vit.syms"
echo "NEON instructions in dab_viterbi_neon: $(${TC}objdump -d "$OUT/vit.elf" | awk '/<dab_viterbi_neon>:/,/^$/' | grep -cE '	v[a-z]')"
# all Viterbi calls of the chain (t_fic: model vectors + FIC from a recording; t_msc: MSC from model soft bits + the whole recording from IQ)
VIT_DUMP="$SCR/vit_all_fic.bin" VIT_DUMP_N=-1 "$HERE/build/host_vn/t_fic_vn" > /dev/null
VIT_DUMP="$SCR/vit_all_msc.bin" VIT_DUMP_N=-1 "$HERE/build/host_vn/t_msc_vn" > /dev/null
cat "$SCR/vit_all_fic.bin" "$SCR/vit_all_msc.bin" > "$SCR/vit_all.bin"
ls -l "$SCR/vit_all.bin"
$PY -I "$HERE/test/vit_emu.py" "$OUT" "$SCR/vit_all.bin" --count 3
