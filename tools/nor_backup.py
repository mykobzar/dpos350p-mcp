#!/usr/bin/env python3
"""Backup of the whole 2 MB SPI NOR over USB (plugin mcp5 or newer, command NOR_READ — read only).

Usage: nor_backup.py [out_dir]          (default dpos350p/device_backup/<date>/)
Reads the flash twice, saves it only if both copies are identical, and checks it against what we know:
  - NOR 0x58000..0x13E855 = our firmware .iso (v2) from offset 0x1000 (what the updater wrote);
  - BT0 / updater (EXE1) compared with the onefabis dump (same firmware version, another instrument).
The calibration and settings area 0x1EB000..0x1FFFFF is this instrument's own — keep the file safe.
The MCP server must not hold the device meanwhile (/mcp → disable dpos350p, or stop Claude Code).
"""
import datetime
import hashlib
import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
sys.path.insert(0, os.path.join(ROOT, 'host'))
from dposlib import proto as P  # noqa: E402
from dposlib.client import Dpos  # noqa: E402

ISO = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2-UNTESTED.iso')
ONEFABIS = os.path.join(ROOT, 'dpos350p', 'dl', 'onefabis_nor', 'x', 'Memory_backup.bin')


def read_all(d, label):
    def progress(done, total):
        print('\r  %s: %4d / %d KiB' % (label, done // 1024, total // 1024), end='', flush=True)
    data = d.nor_read(0, P.NOR_SIZE, progress)
    print()
    return data


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'dpos350p', 'device_backup',
                                                                  datetime.date.today().isoformat())
    with Dpos('usb', timeout=3.0) as d:
        if not d.has(P.CAP_NOR_READ):
            sys.exit('plugin on the device has no NOR_READ (needs mcp5 or newer)')
        a = read_all(d, 'copy 1')
        b = read_all(d, 'copy 2')
    if a != b:
        diff = sum(x != y for x, y in zip(a, b))
        sys.exit('the two copies differ in %d bytes — not saved' % diff)
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, 'nor_full_2MB.bin')
    open(path, 'wb').write(a)
    print('saved %s  sha256 %s' % (path, hashlib.sha256(a).hexdigest()))

    iso = open(ISO, 'rb').read()
    print('firmware area 0x58000.. matches our v2 .iso:', a[0x58000:0x58000 + len(iso) - 0x1000] == iso[0x1000:])
    print('EXE2 header magic at 0xA8000:', a[0xA8000 + 4:0xA8000 + 12])
    if os.path.exists(ONEFABIS):
        o = open(ONEFABIS, 'rb').read()
        print('BT0 (0x0..0x6800) same as onefabis dump:', a[:0x6800] == o[:0x6800])
        print('updater EXE1 (0x18000..0x3C800) same as onefabis dump:', a[0x18000:0x3c800] == o[0x18000:0x3c800])
        print('calibration/settings 0x1EB000..: differs from onefabis (expected, own instrument):', a[0x1eb000:] != o[0x1eb000:])
    return 0


if __name__ == '__main__':
    sys.exit(main())
