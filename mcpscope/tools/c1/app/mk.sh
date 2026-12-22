#!/bin/sh
# Compile + link on the ARM build host (no make there). Picks up every core/*.c, core/*.S, ff/ff.c, ff/ffunicode.c (FatFs R0.16,
# third-party, unmodified: ff/SOURCE.md; F1.4-Z) and apps/$APP/*.{c,S}.
#   sh mk.sh APP [EXTRA_CFLAGS]   → build/APP/app.bin, app.syms, app.lst, app.elf
#   SKIP="core/usb_musb.c ..." leaves files out (e.g. a driver that does not build yet).
set -e
APP=${1:-bare}
EXTRA=${2:-}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OUT=build/$APP
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror -Icore -Iff $EXTRA"
rm -rf "$OUT"; mkdir -p "$OUT/obj"
OBJS=""
for s in core/*.S core/*.c ff/ff.c ff/ffunicode.c apps/$APP/*.c apps/$APP/*.S; do
	[ -f "$s" ] || continue
	case " $SKIP " in *" $s "*) echo "skip $s"; continue;; esac
	o="$OUT/obj/$(echo "$s" | tr / _).o"
	case "$s" in                        # per-file extras: rice.c uses NEON (generic vectors), softfp keeps the soft ABI;
		core/rice.c|core/p1meas.c|core/fmeas.c) F="-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp";;   # the FPU is enabled by rice_simd_init()
		core/decim.c) F="-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp";;  # the same (R3 decimation, generic vectors → NEON)
		*) F="";;
	esac
	${TC}gcc $CFLAGS $F -c "$s" -o "$o"
	OBJS="$OBJS $o"
done
${TC}ld -T core/app.ld --gc-sections --no-warn-rwx-segments --fatal-warnings -o "$OUT/app.elf" $OBJS $(${TC}gcc $CFLAGS -print-libgcc-file-name)
${TC}objcopy -O binary --only-section=.text --only-section=.data "$OUT/app.elf" "$OUT/app.bin"
${TC}nm -n "$OUT/app.elf" > "$OUT/app.syms"
${TC}objdump -d "$OUT/app.elf" > "$OUT/app.lst"
${TC}size -A "$OUT/app.elf" | grep -E "^\.(text|data|bss)|Total"
grep -E " (plugin_init|vectors|__load_end|__bss_end|__heap_start)$" "$OUT/app.syms"
