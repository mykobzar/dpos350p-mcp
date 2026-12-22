#!/bin/sh
# Plugin build (stage 1) — done right here, toolchain $HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi (TC is the prefix).
#   ./build.sh [source.c] [extra CFLAGS...]     default source: mcp9.c (old/ — earlier steps, build them from here); LDS=app.ld ./build.sh … for /apps applications
# Output: plugin.elf, plugin.bin (loaded part), plugin.lst, plugin.syms; then pack:
#   python3 tools/mkplugin.py pack patch/plugin/plugin.bin patch/plugin/plugin.syms patch/build/DPOSMCP.BIN
set -e
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
SRC=${1:-mcp9.c}
[ $# -gt 0 ] && shift
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror"
${TC}gcc $CFLAGS "$@" -c "$SRC" -o plugin.o
${TC}ld -T ${LDS:-plugin.ld} --gc-sections --no-warn-rwx-segments -o plugin.elf plugin.o $(${TC}gcc $CFLAGS -print-libgcc-file-name)   # 64-bit division etc.
${TC}objcopy -O binary --only-section=.text --only-section=.data plugin.elf plugin.bin
${TC}nm -n plugin.elf > plugin.syms
${TC}objdump -d plugin.elf > plugin.lst
${TC}size -A plugin.elf
grep -E " (plugin_init|__load_start|__load_end|__bss_start|__bss_end)$" plugin.syms
