#!/bin/sh
# R4-g: build of the faad2 2.11.4 port (FIXED_POINT) for DAB+.
#   sh mk.sh [host|arm|all]   (default all)
#   host → build/host/aac_host (the port, same configuration) and build/host/aac_ref (reference: the model's faad2 via dlopen + comparison)
#   fault → build/fault/aac_fault (own stack, canary) and aac_fault_asan (ASan+UBSan, no own stack) — failures without crashes
#   arm  → build/arm/aac_test.elf/.bin (trial image for the emulator, does not go to the device), sizes, external symbols
# faad2 files (faad2/libfaad) — unmodified; their warnings are disabled per file (FAAD_NOWARN_*), our files — -Werror.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE"
WHAT=${1:-all}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OPT=${OPT:--O2}
INC="-DHAVE_CONFIG_H -Iport/include -Ifaad2/include -Ifaad2/libfaad -I."
COMMON="-std=gnu11 -ffreestanding -nostdinc -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra"
OURS="-Werror"
# faad2 warnings (gcc 14.2, -Wall -Wextra), disabled only for these files:
nowarn() {
	case "$1" in
		huffman) echo "-Wno-unused-parameter";;
		ps_dec) echo "-Wno-old-style-declaration";;
		sbr_hfadj) echo "-Wno-missing-field-initializers";;
		sbr_syntax) echo "-Wno-type-limits";;
		syntax) echo "-Wno-implicit-fallthrough";;
		*) echo "";;
	esac
}
FAAD_SRC=$(ls faad2/libfaad/*.c)
PORT_SRC="aac_dab.c port/aac_arena.c port/aac_libc.c"

build() {   # $1 = cc, $2 = out dir, $3 = target flags
	CC=$1; O=$2; T=$3
	GI=$($CC -print-file-name=include)
	mkdir -p "$O/obj"
	for s in $FAAD_SRC; do
		b=$(basename "$s" .c)
		$CC $T $OPT $COMMON -isystem "$GI" $INC ${FAAD_WERROR--Werror} $(nowarn "$b") -c "$s" -o "$O/obj/f_$b.o"
	done
	for s in $PORT_SRC; do
		b=$(basename "$s" .c)
		$CC $T $OPT $COMMON -isystem "$GI" $INC $OURS -c "$s" -o "$O/obj/p_$b.o"
	done
}

if [ "$WHAT" = host ] || [ "$WHAT" = all ]; then
	O=build/host
	rm -rf "$O"
	build gcc "$O" "-g"
	gcc -O2 -g -std=gnu11 -Wall -Wextra -Werror -I. -o "$O/aac_host" test/aac_host.c "$O"/obj/*.o
	gcc -O2 -g -std=gnu11 -Wall -Wextra -Werror -o "$O/aac_ref" test/aac_ref.c -ldl -lm
	echo "host: $O/aac_host, $O/aac_ref"
fi

if [ "$WHAT" = fault ] || [ "$WHAT" = all ]; then
	F=build/fault
	rm -rf "$F"
	build gcc "$F/plain" "-g"
	gcc -O2 -g -std=gnu11 -Wall -Wextra -Werror -I. -o "$F/aac_fault" test/aac_fault.c "$F"/plain/obj/*.o
	SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
	# with sanitizers gcc reports maybe-uninitialized in faad2 (ps_dec.c:1819-1822 deltaH*; not investigated) — only here without -Werror for faad2
	SAVE=${FAAD_WERROR--Werror}; FAAD_WERROR=""
	build gcc "$F/asan" "-g $SAN -DAAC_NO_OWN_STACK"
	FAAD_WERROR=$SAVE
	gcc -O1 -g $SAN -std=gnu11 -Wall -Wextra -Werror -DAAC_NO_OWN_STACK -I. -o "$F/aac_fault_asan" test/aac_fault.c "$F"/asan/obj/*.o
	echo "fault: $F/aac_fault, $F/aac_fault_asan"
fi

if [ "$WHAT" = arm ] || [ "$WHAT" = all ]; then
	O=build/arm
	rm -rf "$O"
	A7="-marm -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=softfp -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -fcallgraph-info=su -dumpdir $O/obj/"
	build ${TC}gcc "$O" "$A7"
	GI=$(${TC}gcc -print-file-name=include)
	for s in test/aac_arm_main.c port/aac_mem.c; do
		${TC}gcc $A7 $OPT $COMMON -isystem "$GI" $INC $OURS -c "$s" -o "$O/obj/t_$(basename "$s" .c).o"
	done
	# port library for the app (without aac_mem.o and the test main): everything faad2 needs except memcpy/memset/memcmp
	${TC}ld -r -o "$O/aac_port.o" "$O"/obj/f_*.o "$O"/obj/p_*.o
	echo "external symbols of aac_port.o (provided by the app / libgcc):"; ${TC}nm -u "$O/aac_port.o" | tr -s ' \n' ' '; echo
	LIBGCC=$(${TC}gcc $A7 -print-libgcc-file-name)
	${TC}ld -T test/aac_test.ld --gc-sections --no-warn-rwx-segments --fatal-warnings -u aac_t_decode -u aac_t_stats -u aac_t_close -u aac_t_limit \
		-Map "$O/aac_test.map" -o "$O/aac_test.elf" "$O"/obj/t_*.o "$O/aac_port.o" "$LIBGCC"
	${TC}objcopy -O binary --only-section=.text --only-section=.rodata --only-section=.data "$O/aac_test.elf" "$O/aac_test.bin"
	${TC}nm -n "$O/aac_test.elf" > "$O/aac_test.syms"
	${TC}objdump -d "$O/aac_test.elf" > "$O/aac_test.lst"
	${TC}size -A "$O/aac_test.elf" | grep -E "^\.(text|rodata|data|bss)"
	echo "stack: largest function frames (bytes):"
	grep -h 'bytes (static)' "$O"/obj/*.ci | sed 's/.*label: "\([^\\]*\)\\n[^\\]*\\n\([0-9]*\) bytes.*/\2 \1/' | sort -n -r | head -5
	python3 -I test/stack_graph.py "$O/obj" decode_job
	echo "NEON/VFP instructions in the image: $(grep -cE '	v[a-z0-9]+(\.[a-z0-9]+)*	' "$O/aac_test.lst" || true)"
fi
