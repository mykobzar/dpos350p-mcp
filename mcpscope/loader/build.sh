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
mkdir -p "$OUT"
cd "$HERE/src"
${TC}gcc $CFLAGS -c loader.c -o "$OUT/loader.o"
${TC}ld -T loader.ld --gc-sections --no-warn-rwx-segments -o "$OUT/loader.elf" "$OUT/loader.o" $(${TC}gcc $CFLAGS -print-libgcc-file-name)
${TC}objcopy -O binary --only-section=.text --only-section=.data "$OUT/loader.elf" "$OUT/loader.bin"
${TC}nm -n "$OUT/loader.elf" > "$OUT/loader.syms"
# pack_files of tools/mkplugin.py looks for plugin_init, __load_end, __bss_end — present
${TC}objdump -d "$OUT/loader.elf" > "$OUT/loader.lst"
${TC}size -A "$OUT/loader.elf"
grep -E " (plugin_init|ldr_self_desc|__load_start|__load_end|__bss_start|__bss_end)$" "$OUT/loader.syms"
