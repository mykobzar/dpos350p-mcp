#!/bin/sh
# R4-e: build of the DAB chain (dab/pipe) — PC and A7. The dab/c and dab/aac sources are only read; objects go to dab/pipe/build/.
#   sh mk.sh host   → build/host/{t_units,t_pipe,mkradio}
#   sh mk.sh arm    → build/arm/dab_pipe_all.o (chain + dab/c + faad2, for the app: dsp/ flags), sizes, external symbols, stack
#   sh mk.sh emu    → build/emu/pipe_emu.{elf,bin,syms} (trial image for unicorn, test/pipe_emu.py)
#   sh mk.sh        → everything
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
DC=$(cd "$HERE/../c" && pwd)
DA=$(cd "$HERE/../aac" && pwd)
WHAT=${1:-all}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OPT=${OPT:--O2}
DSRC="dab_math dab_fft dab_tab dab_vit dab_rs dab_ofdm dab_fic dab_msc dab_pad dab_rx"
PSRC="dp_iq dp_aud dab_pipe"
# faad2 — as in dab/aac/mk.sh (unmodified, warnings disabled per file)
AINC="-DHAVE_CONFIG_H -I$DA/port/include -I$DA/faad2/include -I$DA/faad2/libfaad -I$DA"
ACOM="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
nowarn() {
	case "$1" in
		huffman) echo "-Wno-unused-parameter";; ps_dec) echo "-Wno-old-style-declaration";;
		sbr_hfadj) echo "-Wno-missing-field-initializers";; sbr_syntax) echo "-Wno-type-limits";;
		syntax) echo "-Wno-implicit-fallthrough";; *) echo "";;
	esac
}
faad() {   # $1 cc, $2 out, $3 target flags
	GI=$($1 -print-file-name=include)
	for s in "$DA"/faad2/libfaad/*.c; do
		b=$(basename "$s" .c)
		$1 $3 $OPT $ACOM -isystem "$GI" $AINC -Werror $(nowarn "$b") -c "$s" -o "$2/f_$b.o"
	done
	for s in aac_dab port/aac_arena port/aac_libc; do
		$1 $3 $OPT $ACOM -isystem "$GI" $AINC -Werror -c "$DA/$s.c" -o "$2/p_$(basename $s).o"
	done
}

if [ "$WHAT" = host ] || [ "$WHAT" = all ]; then
	O="$HERE/build/host"; rm -rf "$O"; mkdir -p "$O/obj"
	faad gcc "$O/obj" "-g"
	CF="-O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I$DC -I$DA -I$HERE"
	for s in $DSRC; do gcc $CF -c "$DC/$s.c" -o "$O/obj/c_$s.o"; done
	for s in $PSRC; do gcc $CF -c "$HERE/$s.c" -o "$O/obj/d_$s.o"; done
	gcc $CF -o "$O/t_units" "$HERE/test/t_units.c" "$O/obj/d_dp_iq.o" "$O/obj/d_dp_aud.o" "$O/obj/c_dab_math.o" -lm
	gcc $CF -o "$O/t_pipe" "$HERE/test/t_pipe.c" "$O"/obj/*.o -lm
	gcc -O2 -Wall -Wextra -Werror -o "$O/mkradio" "$HERE/test/mkradio.c" -lm
	echo "host: $O/{t_units,t_pipe,mkradio}"
fi

A7="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector"
CA="$A7 $OPT -Werror -ffreestanding -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns -fstack-usage"
armobj() {   # $1 out dir
	mkdir -p "$1"
	faad ${TC}gcc "$1" "$A7"
	for s in $DSRC dab_vit_neon; do ${TC}gcc $CA -I"$DC" -c "$DC/$s.c" -o "$1/c_$s.o"; done
	for s in $PSRC; do ${TC}gcc $CA -I"$DC" -I"$DA" -I"$HERE" -c "$HERE/$s.c" -o "$1/d_$s.o"; done
}

if [ "$WHAT" = arm ] || [ "$WHAT" = all ]; then
	O="$HERE/build/arm"; rm -rf "$O"; mkdir -p "$O"
	armobj "$O/obj"
	${TC}ld -r -o "$O/dab_pipe_all.o" "$O"/obj/*.o
	echo "== A7: sizes (.text/.data/.bss, bytes) =="
	${TC}size -t "$O"/obj/d_*.o | sed 's|'"$O"'/obj/||'
	echo "dab/c:"; ${TC}size -t "$O"/obj/c_*.o | tail -1
	echo "faad2 + port:"; ${TC}size -t "$O"/obj/f_*.o "$O"/obj/p_*.o | tail -1
	echo "everything (dab_pipe_all.o):"; ${TC}size "$O/dab_pipe_all.o"
	echo "external symbols of dab_pipe_all.o (provided by the app / libgcc): $(${TC}nm -u "$O/dab_pipe_all.o" | awk '{print $2}' | tr '\n' ' ')"
	echo "NEON in dp_rs_dot: $(${TC}objdump -d "$O/obj/d_dp_iq.o" | awk '/<dp_rs_dot>:/,/^$/' | grep -cE '	v[a-z]') instructions"
	echo "stack: largest frames (our files):"; cat "$O"/obj/d_*.su | sort -t'	' -k2 -n -r | head -4
fi

if [ "$WHAT" = emu ] || [ "$WHAT" = all ]; then
	O="$HERE/build/emu"; rm -rf "$O"; mkdir -p "$O"
	armobj "$O/obj"
	# scalar resampling kernel next to the NEON one (bit-exact check in the emulator)
	${TC}gcc $CA -I"$DC" -I"$DA" -I"$HERE" -c "$HERE/test/emu_main.c" -o "$O/obj/t_emu_main.o"
	${TC}gcc $CA -c "$DA/port/aac_mem.c" -o "$O/obj/t_aac_mem.o" -I"$DA"
	LIBGCC=$(${TC}gcc $A7 -print-libgcc-file-name)
	${TC}ld -T "$HERE/test/emu.ld" --gc-sections --no-warn-rwx-segments -u t_init -o "$O/pipe_emu.elf" "$O"/obj/*.o "$LIBGCC"
	${TC}objcopy -O binary --only-section=.text --only-section=.rodata --only-section=.data "$O/pipe_emu.elf" "$O/pipe_emu.bin"
	${TC}nm -n "$O/pipe_emu.elf" > "$O/pipe_emu.syms"
	${TC}size -A "$O/pipe_emu.elf" | grep -E "^\.(text|rodata|data|bss)"
fi
