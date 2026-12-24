#!/usr/bin/env python3
"""Builds the loader 3.0.0 folder of one app: a copy of a ready app folder with its icon, tile colour, DATA text and
ABOUT.TXT added (tools/l3/menufields.py). Prints the sums of the source and new files and what differs. PC only.

    python3 mcpscope/tools/l3/appfolders/build.py NAME SRC --out DIR [--force]

NAME: C1TEST RADIO SERVICE LCR MCP10. SRC: release/C1TEST, release/RADIO, release/SERVICE (they already hold these files)
or a folder built by tools/stockpatch/mkfolders.sh (LCR, MCP10). The result is DIR/NAME.
The LCR and MCP10 folders hold bytes of the factory firmware: never put them into git and do not share them."""
import argparse
import hashlib
import os
import shutil
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
sys.path.insert(0, ROOT)
from mcpscope.tools.l3 import installer as I  # noqa: E402
from mcpscope.tools.l3 import menufields as MF  # noqa: E402

# NAME: (icon, tile colour or None for the default, DATA text or None)
APPS = {
    'C1TEST': ('c1test', 2, None),
    'MCP10': ('mcp10', 4, 'Chip descriptions'),
    'LCR': ('lcr', 5, None),
    'RADIO': ('radio', 3, None),
    'SERVICE': ('service', None, None),
}

# NAME: (tile name, description) in place of those of the source folder
TILE = {'C1TEST': ('PC oscilloscope', 'Controlled from the PC over USB or Wi-Fi')}


def sums(d):
    out = {}
    for dp, _, fn in os.walk(d):
        for f in fn:
            with open(os.path.join(dp, f), 'rb') as h:
                out[os.path.relpath(os.path.join(dp, f), d)] = hashlib.sha256(h.read()).hexdigest()
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description='Build the loader 3.0.0 folder of one app.')
    ap.add_argument('name', choices=sorted(APPS))
    ap.add_argument('src')
    ap.add_argument('--out', required=True, help='the result is OUT/NAME')
    ap.add_argument('--force', action='store_true', help='replace an existing result')
    a = ap.parse_args(argv)
    icon, color, data = APPS[a.name]
    name, text = TILE.get(a.name, (None, None))
    dst = os.path.join(a.out, a.name)
    try:
        if os.path.lexists(dst):
            s, d = os.path.realpath(a.src), os.path.realpath(dst)
            if not a.force or s == d or s.startswith(d + os.sep):
                raise MF.Refused('%s already exists' % dst)
            shutil.rmtree(dst)
        with open(os.path.join(HERE, 'about', a.name + '.TXT'), 'rb') as f:
            about = f.read()
        mask = np.load(os.path.join(HERE, 'icons', icon + '.npy'), allow_pickle=False)
        os.makedirs(a.out, exist_ok=True)
        MF.add(a.src, dst, icon=mask, color=color, data=data, about=about, name=name, text=text)
        I.load_source(dst, a.name)
    except (MF.Refused, I.Refused, OSError, ValueError) as e:
        print('refused: %s' % e, file=sys.stderr)
        return 1
    old, new = sums(a.src), sums(dst)
    print('%s: %s -> %s' % (a.name, a.src, dst))
    for p in sorted(set(old) | set(new)):
        state = 'added' if p not in old else 'MISSING' if p not in new else 'changed' if old[p] != new[p] else 'same'
        print('  %-8s %s  %s  %s' % (state, old.get(p, '-')[:16].ljust(16), new.get(p, '-')[:16].ljust(16), p))
    diff = {p for p in set(old) | set(new) if old.get(p) != new.get(p)}
    if diff != {'APP.INF', MF.ICON_NAME, MF.ABOUT_NAME}:
        print('unexpected difference: %s' % sorted(diff), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
