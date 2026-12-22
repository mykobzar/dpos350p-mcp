#!/bin/sh
# R4-g: fm/c on A7 in the emulator (unicorn): NEON kernels (-DFM_NEON=1) against scalar, and the whole chain, scalar against NEON and against PC.
#   sh emu/run.sh     (needs a .venv with unicorn; t_rx reference data: scratchpad/fmc; Pluto recording fm_101300.cs16)
# Flags — as in mk_arm.sh. Images — build/emu/{kt,fm_s,fm_n}.{elf,bin,syms}; data and outputs — scratchpad/fmemu/.
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
PY=${PY:-python3}
SCR=/tmp/radio-scratch
D=$SCR/fmemu; REF=$SCR/fmc; REC=${REC:-recordings/fm_101300.cs16}
O="$HERE/build/emu"
rm -rf "$O"; mkdir -p "$O" "$D"
F="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp ${OPT:--O2} -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fno-tree-loop-distribute-patterns"
SRC="fm_math fm_dsp fm_rds fm_front fm_meas fm_pll fm_rdsdem fm_audio fm_rx"
LIBGCC=$(${TC}gcc $F -print-libgcc-file-name)
link() {  # $1 name, then .o files
	nm=$1; shift
	${TC}ld -T "$HERE/emu/emu.ld" --gc-sections --no-warn-rwx-segments -u fe_init -u fe_run -u fe_result -u kt_run -u kt_one -u kt_blk -o "$O/$nm.elf" "$@" "$LIBGCC"
	${TC}objcopy -O binary --only-section=.text --only-section=.rodata --only-section=.data "$O/$nm.elf" "$O/$nm.bin"
	${TC}nm -n "$O/$nm.elf" > "$O/$nm.syms"
}
for v in s n; do
	mkdir -p "$O/$v"
	X=""; [ $v = n ] && X="-DFM_NEON=1"
	for s in $SRC; do ${TC}gcc $F $X -I"$HERE" -c "$HERE/$s.c" -o "$O/$v/$s.o"; done
	${TC}gcc $F $X -I"$HERE" -c "$HERE/emu/fe_main.c" -o "$O/$v/fe_main.o"
	${TC}gcc $F -c "$HERE/emu/emu_mem.c" -o "$O/$v/emu_mem.o"
	link fm_$v "$O/$v"/*.o
done
# kernels: NEON copy of fm_dsp + scalar copy with prefix s_
R="-Dfm_fir16_blk=s_fm_fir16_blk -Dfm_dot16=s_fm_dot16 -Dfm_dot16x2=s_fm_dot16x2 -Dfm_fir_init=s_fm_fir_init -Dfm_fir_run=s_fm_fir_run -Dfm_sin_tab=s_fm_sin_tab -Dfm_dsp_init=s_fm_dsp_init -Dfm_rad2ph=s_fm_rad2ph"
mkdir -p "$O/k"
${TC}gcc $F -DFM_NEON=1 -I"$HERE" -c "$HERE/fm_dsp.c" -o "$O/k/dsp_n.o"
${TC}gcc $F -DFM_NEON=0 $R -I"$HERE" -c "$HERE/fm_dsp.c" -o "$O/k/dsp_s.o"
${TC}gcc $F -DFM_NEON=1 -I"$HERE" -c "$HERE/emu/kt_main.c" -o "$O/k/kt_main.o"
cp "$O/n/fm_math.o" "$O/n/emu_mem.o" "$O/k/"
link kt "$O/k"/*.o
echo "NEON instructions in fm_dot16/fm_dot16x2 (image fm_n): $(${TC}objdump -d "$O/fm_n.elf" | awk '/<fm_dot16(x2)?>:/,/^$/' | grep -cE '	v[a-z]')"
[ "${SKIP_KT:-0}" = 1 ] || $PY -I "$HERE/emu/fm_emu.py" kt "$O"
# inputs: model synthetic data (first 2 s) and a Pluto recording (2 s from second 5, as fm_host --R 1)
gcc -O2 -Wall -Wextra -Werror -o "$O/prep" "$HERE/emu/prep.c"
gcc -O2 -g -std=gnu11 -Wall -Wextra -Werror -I"$HERE" -o "$O/fe_host" "$HERE/emu/fe_host.c" "$HERE/emu/fe_main.c" $(for s in $SRC; do echo "$HERE/$s.c"; done) -lm
"$O/prep" "$REF/s20.cs16" "$D/s20.bin" 0 600000 0
"$O/prep" "$REF/in600adj.cs16" "$D/in600adj.bin" 0 1200000 0
"$O/prep" "$REC" "$D/bob.bin" 5000000 2000000 1
for c in "s20 300000 0 1" "in600adj 600000 1 0" "bob 1000000 2 0"; do
	set -- $c
	"$O/fe_host" "$D/$1.bin" $2 $3 $4 "$D/$1_host" > /dev/null
	$PY -I "$HERE/emu/fm_emu.py" run "$O/fm_s" "$D/$1.bin" $2 $3 $4 "$D/$1_s" --count 100000
	$PY -I "$HERE/emu/fm_emu.py" run "$O/fm_n" "$D/$1.bin" $2 $3 $4 "$D/$1_n" --count 100000
	python3 -I "$HERE/emu/cmp.py" "$D/$1" $4
done
