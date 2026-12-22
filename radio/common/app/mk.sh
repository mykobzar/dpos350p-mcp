#!/bin/sh
# RADIO (fnirsi-fm, R1-Zh, R4): build the app from a copy of the kernel (core/) + radio/ + dsp/ + ui/ui.c + fm/ (a copy
# of the fm/c receiver) and package the RADIO/ folder.
#   sh mk.sh            → out/build/app.{elf,bin,syms,lst,map}, out/build/listing.lst, sections.txt; out/RADIO/APP.BIN, APP.INF
# Flags — as in the base mcpscope/tools/c1/app/mk.sh (gcc 14.2.rel1, cortex-a7, -mfloat-abi=soft, -Werror); dsp/*.c —
# the base's per-file flags for rice.c/decim.c: -O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp (FPU rule — dsp/dsp.h); fm/*.c — the same
# + -DFM_NEON=1; ui/ui.c — as radio/ (soft, no VFP).
# Build only: sends nothing to the device.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE"
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OUT=out/build
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror -Icore -Iradio -Idsp -Iui -Ifm -Ical -Ilink -Itext -Idabmode"
DSPFLAGS="-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp"
rm -rf "$OUT" out/RADIO; mkdir -p "$OUT/obj"
OBJS=""
for s in core/*.S core/*.c radio/*.c dsp/*.c ui/ui.c fm/*.c cal/skew_cal.c link/*.c text/text.c; do
	[ -f "$s" ] || continue
	o="$OUT/obj/$(echo "$s" | tr / _).o"
	case "$s" in
		dsp/*.c) F="$DSPFLAGS";;
		fm/*.c) F="$DSPFLAGS -DFM_NEON=1";;
		cal/*.c) F="$DSPFLAGS";;   # bus calibration (R4-d); includes dab/c/dab_math.c, dab_fft.c via ../../../dab/c   # FM receiver (copy of fm/c): NEON FIR kernels (R4-g, bit-exact with the scalar code)
		*) F="";;
	esac
	${TC}gcc $CFLAGS $F -c "$s" -o "$o"
	OBJS="$OBJS $o"
done
# R6: DAB+ mode — the dabmode/ module and text/tii.c; the dab/pipe + dab/c + faad2 (dab/aac) path — with the flags of
# dabmode/mk_arm.sh (sources outside common/app are read only). All with VFP/NEON (softfp) — rule in dsp/dsp.h.
ROOT=$(cd "$HERE/../.." && pwd); DC=$ROOT/dab/c; DA=$ROOT/dab/aac; DP=$ROOT/dab/pipe
for s in dabm dabm_aud dabm_ui dabm_jpg; do
	o="$OUT/obj/dabmode_$s.o"
	${TC}gcc $CFLAGS $DSPFLAGS -fno-jump-tables -Idabmode -I"$DC" -I"$DP" -I"$DA" -c "dabmode/$s.c" -o "$o"
	OBJS="$OBJS $o"
done
# text/tii.c (TII, called by dabm.c) — with the dsp/ flags (VFP, softfp): software floating point would pull in the soft-float libgcc (Thumb),
# whose l2f/ul2f conflict with dsp/rtabi_vfp.c; FPU rule — as for the DAB module
${TC}gcc $CFLAGS $DSPFLAGS -fno-jump-tables -c text/tii.c -o "$OUT/obj/text_tii.c.o"; OBJS="$OBJS $OUT/obj/text_tii.c.o"
# -fno-jump-tables: switch jump tables ("add pc, pc, rN, lsl #2") do not pass the "pins" gate — the code behind them is
# unreachable for pincheck (not analysed); without switch tables — chains of comparisons, all code is visible to the analysis
A7="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fno-jump-tables"
CA="$A7 -O2 -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns"
AINC="-DHAVE_CONFIG_H -I$DA/port/include -I$DA/faad2/include -I$DA/faad2/libfaad -I$DA"
ACOM="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
GI=$(${TC}gcc -print-file-name=include)
for s in "$DA"/faad2/libfaad/*.c; do
	b=$(basename "$s" .c)
	case "$b" in huffman) W=-Wno-unused-parameter;; ps_dec) W=-Wno-old-style-declaration;; sbr_hfadj) W=-Wno-missing-field-initializers;;
		sbr_syntax) W=-Wno-type-limits;; syntax) W=-Wno-implicit-fallthrough;; *) W=;; esac
	${TC}gcc $A7 -O2 $ACOM -isystem "$GI" $AINC -Werror $W -c "$s" -o "$OUT/obj/faad_$b.o"
	OBJS="$OBJS $OUT/obj/faad_$b.o"
done
for s in aac_dab port/aac_arena port/aac_libc; do
	o="$OUT/obj/aac_$(basename $s).o"; ${TC}gcc $A7 -O2 $ACOM -isystem "$GI" $AINC -Werror -c "$DA/$s.c" -o "$o"; OBJS="$OBJS $o"
done
for s in dab_math dab_fft dab_tab dab_vit dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx dab_vit_neon; do
	o="$OUT/obj/dabc_$s.o"; ${TC}gcc $CA -I"$DC" -c "$DC/$s.c" -o "$o"; OBJS="$OBJS $o"
done
for s in dp_iq dp_aud dab_pipe; do
	o="$OUT/obj/dabp_$s.o"; ${TC}gcc $CA -I"$DC" -I"$DA" -I"$DP" -c "$DP/$s.c" -o "$o"; OBJS="$OBJS $o"
done
${TC}ld -T core/app.ld --gc-sections --no-warn-rwx-segments --fatal-warnings -Map "$OUT/app.map" -o "$OUT/app.elf" $OBJS $(${TC}gcc $CFLAGS -print-libgcc-file-name)
${TC}objcopy -O binary --only-section=.text --only-section=.data "$OUT/app.elf" "$OUT/app.bin"
${TC}nm -n "$OUT/app.elf" > "$OUT/app.syms"
${TC}objdump -d "$OUT/app.elf" > "$OUT/app.lst"
# listing and sections for the gate — as the base's build.py (gate_c1.py -> pincheck)
( ${TC}objdump -d -j .text "$OUT/app.elf"; ${TC}objdump -D -j .data "$OUT/app.elf" ) > "$OUT/listing.lst"
${TC}objdump -h "$OUT/app.elf" > "$OUT/sections.txt"
${TC}size -A "$OUT/app.elf" | grep -E "^\.(text|data|bss)|Total"
grep -E " (plugin_init|vectors|__load_end|__bss_end|__heap_start)$" "$OUT/app.syms"
python3 "$HERE/pack.py" --build "$OUT" --out out/RADIO
