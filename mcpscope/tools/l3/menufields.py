#!/usr/bin/env python3
"""Adds the menu fields of loader 3.0.0 to a ready app folder: a new folder is written,
the source is left as it is. Added are lines at the end of APP.INF and the files ICON.A4 and ABOUT.TXT; nothing else changes,
except the lines name= and text= of APP.INF when a new tile name or description is given.
The package builders do not know these fields: after a rebuild of an app, run this tool on the new folder.

    python3 menufields.py SRC OUT [--icon ICON.npy] [--color 1..7] [--data TEXT] [--about FILE.txt]
                                  [--name NAME] [--text TEXT]

ICON.npy: 96 x 96, coverage 0..15 (appfolders/icons/NAME.npy)."""
import argparse
import os
import shutil
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, '..', '..', '..')))
from mcpscope.tools.l3 import appinf as A  # noqa: E402

ICON_NAME, ABOUT_NAME = 'ICON.A4', 'ABOUT.TXT'
ICON_SIDE = 96
COLOR_MAX, DATA_MAX = 7, 30


class Refused(Exception):
    pass


def icon_a4(mask):
    """96 x 96 array of 0..15 -> 4 608 bytes: rows from the top, two pixels a byte, the left one in the high nibble."""
    m = np.asarray(mask)
    if m.shape != (ICON_SIDE, ICON_SIDE) or m.dtype.kind not in 'ui' or m.min() < 0 or m.max() > 15:
        raise Refused('icon: a 96 x 96 integer array of 0..15 is required, got %s %s' % (m.dtype, m.shape))
    m = m.astype(np.uint8)
    return ((m[:, 0::2] << 4) | m[:, 1::2]).tobytes()


def add(src, out, icon=None, color=None, data=None, about=None, name=None, text=None):
    """icon: array 96 x 96; color: int; data: str; about: bytes. None: the field is not added.
    name, text: str, put in place of the present lines; None: the line stays."""
    if os.path.lexists(out):
        raise Refused('%s already exists' % out)
    s, o = os.path.realpath(src), os.path.realpath(out)
    if o == s or o.startswith(s + os.sep):
        raise Refused('the output folder lies inside the source folder')
    if icon is None and color is None and data is None and about is None and name is None and text is None:
        raise Refused('nothing to add')
    with open(os.path.join(src, 'APP.INF'), 'rb') as f:
        inf = f.read()
    try:
        A.parse(inf)
    except A.InfError as e:
        raise Refused('source APP.INF does not parse: %s' % e) from None
    keys = {ln.split(b'=', 1)[0] for ln in inf.split(b'\n') if not ln.startswith(b'#')}
    lines, files = [], {}
    for k, value in ((b'name', name), (b'text', text)):
        if value is None:
            continue
        rows = inf.split(b'\n')
        at = [i for i, ln in enumerate(rows) if ln.split(b'=', 1)[0] == k]
        if len(at) != 1 or not value or not all(' ' <= c <= '~' for c in value) or value != value.strip():
            raise Refused('%s: one present line and printable ASCII text are required' % k.decode())
        rows[at[0]] = k + b'=' + value.encode('ascii') + (b'\r' if rows[at[0]].endswith(b'\r') else b'')
        inf = b'\n'.join(rows)

    def key(name, value):
        if name.encode() in keys:
            raise Refused('APP.INF already has the key %s' % name)
        lines.append('%s=%s' % (name, value))

    def add_file(name_key, name, content):
        if any(n.upper() == name for n in os.listdir(src)):
            raise Refused('%s already exists in the source folder' % name)
        key(name_key, name)
        key('sum.' + name, '%d,%08X' % (len(content), A.crc32(content)))
        files[name] = content

    if color is not None:
        if not 1 <= color <= COLOR_MAX:
            raise Refused('color: 1..%d' % COLOR_MAX)
        key('color', color)
    if data is not None:
        if not (1 <= len(data) <= DATA_MAX and all(' ' <= c <= '~' for c in data)):
            raise Refused('data: 1..%d characters 0x20..0x7E' % DATA_MAX)
        key('data', data)
    if icon is not None:
        add_file('icon96', ICON_NAME, icon_a4(icon))
    if about is not None:
        why = A.about_errors(about)
        if why:
            raise Refused('about: ' + why)
        add_file('about', ABOUT_NAME, about)
    nl = b'\r\n' if b'\r\n' in inf else b'\n'
    new = inf + (b'' if inf.endswith(b'\n') else nl) + b''.join(ln.encode('ascii') + nl for ln in lines)
    if len(new) > A.INF_MAX:                                  # loader 2.6.0 would call the app damaged
        raise Refused('APP.INF would be %d bytes, the limit is %d' % (len(new), A.INF_MAX))
    try:
        A.parse(new)
    except A.InfError as e:
        raise Refused('new APP.INF does not parse: %s' % e) from None
    shutil.copytree(src, out)
    for name, content in {**files, 'APP.INF': new}.items():
        with open(os.path.join(out, name), 'wb') as f:
            f.write(content)


def main(argv=None):
    ap = argparse.ArgumentParser(description='Add the menu fields of loader 3.0.0 to a copy of an app folder.')
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--icon', help='96 x 96 coverage array (.npy), written as ICON.A4')
    ap.add_argument('--color', type=int, help='tile colour, 1..%d' % COLOR_MAX)
    ap.add_argument('--data', help='DATA text, up to %d characters' % DATA_MAX)
    ap.add_argument('--about', help='text file for the "i" panel, written as ABOUT.TXT')
    ap.add_argument('--name', help='new tile name')
    ap.add_argument('--text', help='new tile description')
    a = ap.parse_args(argv)
    try:
        about = None
        if a.about:
            with open(a.about, 'rb') as f:
                about = f.read()
        add(a.src, a.out, None if a.icon is None else np.load(a.icon, allow_pickle=False), a.color, a.data, about,
            a.name, a.text)
    except (Refused, OSError, ValueError) as e:
        print('refused: %s' % e, file=sys.stderr)
        return 1
    print('written: %s' % a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
