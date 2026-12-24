#!/usr/bin/env python3
"""Build of the app "Service" and its folder for the loader.

    python3 build.py [--level 1|2|3|4] [--out FOLDER]       (default folder: build/service/L<level> of the repository)

Level 2 has no code that writes or erases the flash and no Recovery; level 4 has everything.

Sources are a fixed list: the app's own files (src/, fnui/) and core files of mcpscope/tools/c1/app.
proto.h gets CORE_PROTO_MINOR: the released build names this protocol version.  The build runs in a new temporary folder, with the
toolchain of tools/armtc.py, all warnings are errors.  Two builds of the same sources give equal files.
In FOLDER: app.bin, app.elf, app.syms, listing.lst, sections.txt, SOURCES.sha256 (what was built), SHA256SUMS, and
SERVICE/ with APP.BIN, APP.INF, ICON.565 (the set for the loader).  Nothing is sent to a device."""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
sys.path.insert(0, os.path.join(REPO, 'tools'))
sys.path.insert(0, REPO)
import armtc  # noqa: E402
import mkplugin  # noqa: E402
from mcpscope.tools.l3 import appinf  # noqa: E402

CORE_PROTO_MINOR = 7
CORE_DIR = 'mcpscope/tools/c1/app'
APP_DIR = 'SERVICE'
VERSION = '1.0'
# what the loader menu says about the app of each level (at most 60 characters)
TEXT = {1: 'Device info, checks, backup of the flash', 2: 'Device info, checks, backup of the flash, screen test',
        3: 'Device info, checks, backup, calibration, screen test',
        4: 'Device info, checks, backup, calibration, recovery'}
INF = dict(name='Service', version=VERSION, firmware='APP.BIN',
           tmp=0, icon='ICON.565')
LOAD = 0x43800000
OUT = os.path.join(REPO, 'build', 'service')

# core files compiled as they are
CORE_C = ['start.S', 'core.c', 'mmu.c', 'cache.c', 'timer.c', 'irq.c', 'wdog.c', 'power.c', 'idle.c', 'lib.c', 'mem.c',
          'memmap.c', 'bootinfo.c', 'fb.c', 'touch.c', 'lradc.c', 'batt_calc.c', 'fpga_bus.c', 'usb_musb.c', 'proto.c',
          'spi_esp.c', 'hooks.c']
# headers and files included by others (sdmmc.c is compiled inside src/sv_sd.c)
CORE_INC = ['app.ld', 'hw.h', 'bootinfo.h', 'bootinfo_abi.h', 'fpga_bus.h', 'fpga_csi.h', 'memmap.h', 'usb_musb.h',
            'proto.h', 'batt_calc.h', 'font.h', 'spi_esp.h', 'sdmmc.h', 'sdmmc.c', 'ffconf.h']
FF_FILES = ['ff.c', 'ff.h', 'diskio.h', 'ffunicode.c']
FF_C = ['ff.c', 'ffunicode.c']

OWN_C = ['main.c', 'sv_app.c', 'sv_cmd.c', 'service_ui.c', 'nor.c', 'bkdisk.c', 'calfile.c', 'checks.c', 'sv_sd.c']
# files of the later versions: in the build only from their level on
LEVELS = (1, 2, 3, 4)
LEVEL_C = {3: ['nor_wr.c', 'calrestore.c'], 4: ['recovery.c']}
LEVEL_H = {3: ['nor_wr.h', 'calrestore.h'], 4: ['recovery.h']}
OWN_H = ['sv_app.h', 'sv_cmd.h', 'service_ui.h', 'nor.h', 'bkdisk.h', 'calfile.h', 'checks.h', 'sv_sd.h']
KIT_C = ['src/fn_calm.c', 'src/fn_core.c', 'src/fn_phos.c', 'src/fn_plot.c', 'src/fn_tables.c', 'src/fn_text.c', 'src/fn_ui.c',
         'fonts/fn_arrows.c', 'fonts/fn_font_num37.c', 'fonts/fn_font_num46.c', 'fonts/fn_font_num55.c',
         'fonts/fn_font_text15.c', 'fonts/fn_font_text17.c', 'fonts/fn_font_text20.c', 'fonts/fn_icons.c']
KIT_H = ['include/fn.h', 'include/fn_calm.h', 'include/fn_core.h', 'include/fn_font.h', 'include/fn_plot.h',
         'include/fn_tokens.h', 'include/fn_ui.h', 'src/fn_priv.h', 'fonts/fn_fonts.h']

# -fno-jump-tables: the pin check cannot follow a computed jump; without it 836 instructions of Restore stay unread
CFLAGS = ('-marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib '
          '-fno-jump-tables -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector '
          '-Wall -Wextra -Werror -Icore -Iff -Isrc -Ifnui/include -Ifnui/fonts -DFN_LEVEL=3')
# lines of SOURCES.sha256 that the pin check reads: what the app does with the pins
MARKS = ['# disk write: yes (/BACKUP/ only, PF0...PF5 = SDC0)', '# flash read: yes (SPI0, PC0...PC3; commands 03 05 5A 9F)']
LEVEL_MARKS = {3: ['# flash write: yes (SPI0, 13 calibration sectors only; commands 02 06 20)'],
               4: ['# flash sleep: yes (SPI0; commands B9 AB)']}


def upto(level, base, more):
    """`base` and what the levels up to this one add"""
    return base + [x for k in sorted(more) if k <= level for x in more[k]]


def marks(level):
    return upto(level, MARKS, LEVEL_MARKS)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def core_file(rel):
    data = open(os.path.join(REPO, CORE_DIR, rel), 'rb').read()
    if rel == 'core/proto.h':
        data, n = re.subn(rb'(?m)^(#define PROTO_MINOR) \d+.*$', rb'\1 %d' % CORE_PROTO_MINOR, data)
        if n != 1:
            raise SystemExit('proto.h: PROTO_MINOR not found')
    return data


def sources(level):
    """{path in the build folder: bytes}"""
    out = {}
    for f in CORE_C + CORE_INC:
        out['core/' + f] = core_file('core/' + f)
    for f in FF_FILES:
        out['ff/' + f] = core_file('ff/' + f)
    for f in upto(level, OWN_C, LEVEL_C) + upto(level, OWN_H, LEVEL_H):
        out['src/' + f] = open(os.path.join(HERE, 'src', f), 'rb').read()
    for f in KIT_C + KIT_H:
        out['fnui/' + f] = open(os.path.join(HERE, 'fnui', f), 'rb').read()
    return out


def script(level):
    units = ['core/' + f for f in CORE_C] + ['ff/' + f for f in FF_C] + ['src/' + f for f in upto(level, OWN_C, LEVEL_C)] + ['fnui/' + f for f in KIT_C]
    lines, objs = ['mkdir -p obj'], []
    for u in units:
        o = 'obj/%s.o' % u.replace('/', '_')
        std = '-std=c99' if u.startswith('fnui/') else '-std=gnu11'
        lines.append('"$TC"gcc %s %s -DSV_LEVEL=%d -c %s -o %s' % (CFLAGS, std, level, u, o))
        objs.append(o)
    lines += ['"$TC"ld -T core/app.ld --gc-sections --no-warn-rwx-segments --fatal-warnings -o app.elf %s '
              '$("$TC"gcc %s -print-libgcc-file-name)' % (' '.join(objs), CFLAGS),
              '"$TC"objcopy -O binary --only-section=.text --only-section=.data app.elf app.bin',
              '"$TC"nm -n app.elf > app.syms',
              '("$TC"objdump -d -j .text app.elf; "$TC"objdump -D -j .data app.elf) > listing.lst',
              '"$TC"objdump -h app.elf > sections.txt']
    return '\n'.join(lines) + '\n'


def build(out, level=4):
    files = sources(level)
    with armtc.build_dir('service') as d:
        for n, data in files.items():
            os.makedirs(os.path.dirname(os.path.join(d, n)), exist_ok=True)
            open(os.path.join(d, n), 'wb').write(data)
        r = subprocess.run(['sh', '-ec', script(level)], cwd=d, env=armtc.env(), capture_output=True, timeout=900)
        if r.returncode or r.stderr.strip():
            raise SystemExit('build failed (code %d):\n%s' % (r.returncode, r.stderr.decode(errors='replace')[-6000:]))
        os.makedirs(out, exist_ok=True)
        for f in ('app.bin', 'app.syms', 'app.elf', 'listing.lst', 'sections.txt'):
            shutil.copyfile(os.path.join(d, f), os.path.join(out, f))
    with open(os.path.join(out, 'SOURCES.sha256'), 'w') as f:
        for n in sorted(files):
            f.write('%s  %s\n' % (sha(files[n]), n))
        f.write('# core: PROTO_MINOR %d\n# flags: -DSV_LEVEL=%d\n%s\n' % (CORE_PROTO_MINOR, level, '\n'.join(marks(level))))
    syms = mkplugin.read_syms(os.path.join(out, 'app.syms'))
    payload = open(os.path.join(out, 'app.bin'), 'rb').read()
    if syms['__load_end'] - LOAD != len(payload) or syms['__bss_end'] > mkplugin.APP_HI:
        raise SystemExit('app.bin does not match its symbols or does not fit the app region')
    image = mkplugin.pack_app(payload, syms['plugin_init'] - LOAD, LOAD, INF['name'], flags=1)
    if mkplugin.check(image):
        raise SystemExit('APP.BIN invalid: %s' % mkplugin.check(image))
    icon = open(os.path.join(HERE, 'ICON.565'), 'rb').read()
    folder = os.path.join(out, APP_DIR)
    os.makedirs(folder, exist_ok=True)
    parts = {'APP.BIN': image, 'ICON.565': icon}
    parts['APP.INF'] = appinf.build(files=parts, text=TEXT[level], **INF)
    for n, data in parts.items():
        open(os.path.join(folder, n), 'wb').write(data)
    rels = ['%s/%s' % (APP_DIR, n) for n in ('APP.INF', 'APP.BIN', 'ICON.565')] + ['listing.lst', 'sections.txt', 'app.bin', 'app.syms']
    sums = {rel: sha(open(os.path.join(out, rel), 'rb').read()) for rel in rels}
    open(os.path.join(out, 'SHA256SUMS'), 'w').write(''.join('%s  %s\n' % (sums[r], r) for r in rels))
    return sums


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', help='default: %s/L<level>' % OUT)
    ap.add_argument('--level', type=int, default=4, choices=LEVELS)
    a = ap.parse_args()
    for rel, h in build(os.path.abspath(a.out or os.path.join(OUT, 'L%d' % a.level)), a.level).items():
        print(h, rel)
    return 0


if __name__ == '__main__':
    sys.exit(main())
