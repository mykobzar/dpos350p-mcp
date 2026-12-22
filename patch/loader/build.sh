#!/bin/sh
# Stage 0 build — done right here, toolchain $HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi (TC is the prefix).
set -e
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
CFLAGS="-marm -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -fno-builtin -nostdlib -ffunction-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra"
${TC}gcc $CFLAGS -c loader.c -o loader.o
${TC}ld -T loader.ld --gc-sections -o loader.elf loader.o
${TC}objcopy -O binary loader.elf loader.bin
${TC}nm -n loader.elf
${TC}size loader.elf
${TC}objdump -d loader.elf > loader.lst
