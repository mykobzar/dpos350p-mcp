#!/usr/bin/env python3
"""Build of the wake program: felwake.bin, loaded to SRAM by pc/service_recovery.py.

    python3 build_fel.py [--out FOLDER]     default: this folder

Toolchain of tools/armtc.py, all warnings are errors.  Nothing is sent to a device."""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, *['..'] * 5, 'tools')))
import armtc  # noqa: E402

SOURCES = ('start.S', 'felwake.c', 'felwake.ld')
CFLAGS = ('-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib '
          '-ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector '
          '-Wall -Wextra -Werror -std=gnu11 -mno-unaligned-access')
SCRIPT = '\n'.join(['"$TC"gcc %s -c start.S -o start.o' % CFLAGS, '"$TC"gcc %s -c felwake.c -o felwake.o' % CFLAGS,
                    '"$TC"ld -T felwake.ld --fatal-warnings -o felwake.elf start.o felwake.o',
                    '"$TC"objcopy -O binary felwake.elf felwake.bin', '"$TC"objdump -d felwake.elf > felwake.lst'])


def build(out, names=('felwake.bin',)):
    os.makedirs(out, exist_ok=True)
    with armtc.build_dir('felwake') as d:
        for f in SOURCES:
            shutil.copy(os.path.join(HERE, f), d)
        r = subprocess.run(['sh', '-ec', SCRIPT], cwd=d, env=armtc.env(), capture_output=True, text=True, timeout=300)
        if r.returncode or r.stderr.strip():
            raise SystemExit('build failed (code %d):\n%s' % (r.returncode, r.stderr[-6000:]))
        for f in names:
            shutil.copy(os.path.join(d, f), out)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', default=HERE)
    build(os.path.abspath(ap.parse_args().out))
