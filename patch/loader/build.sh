#!/bin/sh
# Stage 0 build — done right here, toolchain $HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi (TC is the prefix).
#   ./build.sh                 loader.c     -> loader.bin (stage 0 of the installed base)
#   ./build.sh loader_pre      loader_pre.c -> loader_pre.bin (stage 0 of the stock-patch variants with an app block)
set -e
N=${1:-loader}
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -fno-builtin -nostdlib -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra"
${TC}gcc $CFLAGS -c $N.c -o $N.o
${TC}ld -T loader.ld --gc-sections -o $N.elf $N.o
${TC}objcopy -O binary $N.elf $N.bin
${TC}nm -n $N.elf
${TC}size $N.elf
${TC}objdump -d $N.elf > $N.lst
