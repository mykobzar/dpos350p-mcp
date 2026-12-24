#!/bin/sh
# Build of the mcpscope loader (stage L1) — on ROG: toolchain ~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi.
# BASE: patch/plugin/build.sh (r7j, sha256 prefix b7be350cd0e7fdd0): same compiler flags; linker script — src/loader.ld.
#   ./build.sh [OUTDIR]       → OUTDIR/loader.elf, loader.bin (loadable part), loader.lst, loader.syms
# Packing into /DPOSMCP.BIN (header v1, initial stage checks) — on the PC:
#   python3 tools/mkplugin.py pack OUTDIR/loader.bin OUTDIR/loader.syms OUTDIR/DPOSMCP.BIN
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/build}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror"
mkdir -p "$OUT/fnui"
cd "$HERE/src"
${TC}gcc $CFLAGS -c loader.c -o "$OUT/loader.o"
# The style kit (src/fnui/, unchanged copy): an archive, so only what is referenced gets linked. Its warnings are not errors.
# For the pin gate (check/pincheck): -ffixed-r14 — the compiler does not use lr as a scratch register (pincheck reads any
# "str lr, [sp]" as a change of the saved return address); data sections aligned to 4 — objdump prints a 2-byte rest in a
# form pincheck cannot read.
KIT_FLAGS="${CFLAGS% -Werror} -ffixed-r14 -std=c99 -DFN_LEVEL=3 -Ifnui/include -Ifnui/fonts"
rm -f "$OUT/libfnui.a" "$OUT"/fnui/*.o
for f in fnui/src/*.c fnui/fonts/*.c; do
	o=$OUT/fnui/$(basename "$f" .c).o
	${TC}gcc $KIT_FLAGS -c "$f" -o "$o"
	${TC}objcopy --wildcard --set-section-alignment '.rodata*=4' "$o"
done
${TC}ar rcs "$OUT/libfnui.a" "$OUT"/fnui/*.o
# The loader's screens: own unit (loader.c macros), the loader's -Werror; -ffixed-r14 and the alignment as for the kit.
${TC}gcc $CFLAGS -ffixed-r14 -DFN_LEVEL=3 -Ifnui/include -Ifnui/fonts -Ifnui/src -c ldr_ui.c -o "$OUT/fnui/ldr_ui.o"
${TC}objcopy --wildcard --set-section-alignment '.rodata*=4' "$OUT/fnui/ldr_ui.o"
${TC}ld -T loader.ld --gc-sections --no-warn-rwx-segments -o "$OUT/loader.elf" "$OUT/loader.o" "$OUT/fnui/ldr_ui.o" "$OUT/libfnui.a" $(${TC}gcc $CFLAGS -print-libgcc-file-name)
${TC}objcopy -O binary --only-section=.text --only-section=.data "$OUT/loader.elf" "$OUT/loader.bin"
${TC}nm -n "$OUT/loader.elf" > "$OUT/loader.syms"
# pack_files of tools/mkplugin.py looks for plugin_init, __load_end, __bss_end — present
${TC}objdump -d "$OUT/loader.elf" > "$OUT/loader.lst"
${TC}size -A "$OUT/loader.elf"
grep -E " (plugin_init|ldr_self_desc|__load_start|__load_end|__bss_start|__bss_end)$" "$OUT/loader.syms"
