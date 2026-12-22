#!/bin/sh
# R4-zh: cross-build of the link module for the A7 with the flags of common/app/mk.sh (-Werror), sizes. Build only: sends nothing
# to the device or the network.
#   sh link/mk_link.sh                 → link.c (default switches, LINK_TOUCH_GUARD 1 and 2, LINK_ENABLE 0), core/spi_esp.c,
#                                        core/proto.c → $OUT/*.o, section sizes
#   sh link/mk_link.sh --trial OBJDIR  → trial link: objects of the last RADIO build (out/build/obj) + module +
#                                        trial main (link/trial/trial_main.c) → image sizes "before/after"
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
cd "$HERE"
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
OUT=${OUT:-${TMPDIR:-/tmp}/radio_link_arm}
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror -Icore -Iradio -Idsp -Iui -Ifm -Ilink"
rm -rf "$OUT"; mkdir -p "$OUT"
${TC}gcc $CFLAGS -c link/link.c -o "$OUT/link.o"
${TC}gcc $CFLAGS -DLINK_TOUCH_GUARD=1 -c link/link.c -o "$OUT/link_g1.o"
${TC}gcc $CFLAGS -DLINK_TOUCH_GUARD=2 -c link/link.c -o "$OUT/link_g2.o"
${TC}gcc $CFLAGS -DLINK_ENABLE=0 -c link/link.c -o "$OUT/link_off.o"
${TC}gcc $CFLAGS -c core/spi_esp.c -o "$OUT/spi_esp.o"
${TC}gcc $CFLAGS -c core/proto.c -o "$OUT/proto.o"
echo "object: text data bss (sum over sections, before --gc-sections)"
${TC}size "$OUT"/link.o "$OUT"/link_g1.o "$OUT"/link_g2.o "$OUT"/link_off.o "$OUT"/spi_esp.o "$OUT"/proto.o
if [ "$1" = "--trial" ]; then
	OBJ=$2
	T="$OUT/trial"; mkdir -p "$T"
	${TC}gcc $CFLAGS -c link/trial/trial_main.c -o "$T/trial_main.o"
	LIBGCC=$(${TC}gcc $CFLAGS -print-libgcc-file-name)
	# RADIO objects in the order of the "for s in …" line of mk.sh (the order affects the layout), without the spi_esp copy
	SRCS=$(sed -n 's/^for s in \(.*\); do$/\1/p' mk.sh)
	BASE0=$(for s in $SRCS; do o="$OBJ/$(echo "$s" | tr / _).o"; [ -f "$o" ] && [ "$s" != core/spi_esp.c ] && echo "$o"; done)
	NOMAIN=$(echo "$BASE0" | grep -v '/radio_main.c.o$')
	link() { ${TC}ld -T core/app.ld --gc-sections --no-warn-rwx-segments --fatal-warnings -o "$T/$1.elf" $2 "$LIBGCC"
	         ${TC}objcopy -O binary --only-section=.text --only-section=.data "$T/$1.elf" "$T/$1.bin"
	         printf '%-10s ' "$1"; ${TC}size -A "$T/$1.elf" | awk '/^\.(text|data|bss) /{printf "%s %s  ", $1, $2} END{print ""}'; }
	link base "$BASE0"
	link base_spi "$BASE0 $OUT/spi_esp.o"
	cmp "$T/base.bin" "$T/base_spi.bin" && echo "spi_esp.c in core/ without calls: image byte-for-byte the same ✅"
	[ -f "$OBJ/../app.bin" ] && cmp "$OBJ/../app.bin" "$T/base.bin" && echo "trial link = app.bin of these objects ✅"
	link with_link "$NOMAIN $T/trial_main.o $OUT/link.o $OUT/spi_esp.o"
	link link_off "$NOMAIN $T/trial_main.o $OUT/link_off.o $OUT/spi_esp.o"
	${TC}nm "$T/link_off.elf" | grep -q spi_esp_ && echo "LINK_ENABLE=0: spi_esp in the image ❌" || echo "LINK_ENABLE=0: spi_esp did not get into the image ✅"
	${TC}objdump -d "$T/with_link.elf" > "$T/with_link.lst"
	${TC}nm -n "$T/with_link.elf" > "$T/with_link.syms"
	echo "listing: $T/with_link.lst"
fi
