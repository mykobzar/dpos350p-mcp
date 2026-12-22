#!/usr/bin/env python3
"""Generator of stock-patch app folders (the stock-patch design §7): a variant of the factory firmware started
from the loader menu, built as rows "address, old bytes, new bytes" against the program installed in NOR (the base).

  stockpatch.py build  --base BASE.iso --stock STOCK.iso --target TARGET.iso --out DIR
                       --name NAME --text TEXT --version V [--icon ICON.565] [--gap 8] [--blob FILE@ADDR]...
                       [--file DATAFILE]...   (plain data files of the folder, read by the started program; sum. only)
                       [--nor-map auto|NOR:LEN [--blob-base 0x43100000]]   (NOR redirection)
  stockpatch.py verify DIR --base BASE.iso [--target TARGET.iso [--stock STOCK.iso]]
  stockpatch.py info   DIR

build refuses unless BASE is the installed image (sha256 64de5791...), STOCK is the factory 2025619 image (6635ddd6...),
every .iso has a valid 9-word footer, the sizes and the first 0x1000 bytes and the EXE header are equal. Differences outside the
EXE are classified: logo (iso 0x1000..0x199FF, shown by BT0 from NOR only) and footer are ignored; anything else refuses the
build unless it lies inside the NOR map of --nor-map.
--nor-map (mcpscope/tools/stockpatch/redirect.py): only for a target listed there by sha256 (the list is empty
here; add your build's record, docs/03-loader/own-patched-build.md). The NOR region becomes
block 0 (at --blob-base, block zone), our read routine (norread.S) goes into a free zero area of the target EXE and the target's
spi_flash_read call sites are pointed at it; the sites are found automatically and must equal the recorded ones. The rows then
turn the base into "target EXE + these edits"; the edits are listed.
verify is the reference model of the loader checks (mcpscope/tools/stockpatch/apply.py): folder scan, then A8-A12 with BASE as
the NOR contents; with --target the result must equal the target EXE byte for byte (for a NOR-redirected target: the target EXE
with the redirect edits, and block 0 must equal its NOR region; --stock is then needed for the site search).
Nothing here touches a device; no byte of a target is executed.
"""
import argparse
import hashlib
import os
import struct
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'mcpscope', 'tools', 'stockpatch'))
import apply as A  # noqa: E402
import redirect as R  # noqa: E402

BASE_SHA = '64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38'    # patch/build/DPOS350P-MCP-loader-v2-UNTESTED.iso
STOCK_SHA = '6635ddd661fa6aa6a36672c1428e74d0f78913a24fd5a425cebedff0acefd58c'   # dpos350p/fw/DPOS350P-FNIRSI-2025619.iso
ISO_LOGO = (0x1000, 0x1A000)


def footer_ok(d):
    """9-word footer of tools/fnirsi_iso.py, vectorised."""
    p = np.frombuffer(d[0x1000:len(d) - 36], np.uint8)
    idx = np.arange(len(p), dtype=np.int64)
    cd = [int(p.sum())]
    for bit in range(8):
        m = (p & (0x80 >> bit)) != 0
        cd.append(int(idx[m].sum()))
    return [v & 0xFFFFFFFF for v in cd] == list(struct.unpack('>9I', d[-36:]))


def sha(b):
    return hashlib.sha256(b).hexdigest()


def runs(a, b, lo, hi, gap):
    """Runs of differing bytes in a[lo:hi] vs b[lo:hi], merged when at most gap bytes apart, split at 4096. -> [(off, len)]."""
    x = np.frombuffer(a[lo:hi], np.uint8) != np.frombuffer(b[lo:hi], np.uint8)
    pos = np.flatnonzero(x)
    out = []
    for p in pos.tolist():
        if out and p - (out[-1][0] + out[-1][1]) <= gap:
            out[-1][1] = p + 1 - out[-1][0]
        else:
            out.append([p, 1])
    res = []
    for o, n in out:
        while n > A.ROW_LEN_MAX:
            res.append((lo + o, A.ROW_LEN_MAX))
            o, n = o + A.ROW_LEN_MAX, n - A.ROW_LEN_MAX
        res.append((lo + o, n))
    return res


def load_isos(base_p, stock_p, target_p):
    base, stock, target = (open(p, 'rb').read() for p in (base_p, stock_p, target_p))
    if sha(base) != BASE_SHA:
        sys.exit('REFUSED: BASE is not the installed image (sha256 %s...)' % BASE_SHA[:8])
    if sha(stock) != STOCK_SHA:
        sys.exit('REFUSED: STOCK is not the factory 2025619 image (sha256 %s...)' % STOCK_SHA[:8])
    for n, d in (('base', base), ('stock', stock), ('target', target)):
        if not footer_ok(d):
            sys.exit('REFUSED: %s .iso checksum footer invalid' % n)
    if not len(base) == len(stock) == len(target):
        sys.exit('REFUSED: .iso sizes differ')
    for n, d in (('stock', stock), ('target', target)):
        if d[:0x1000] != base[:0x1000] or d[A.ISO_EXE_HDR:A.ISO_EXE] != base[A.ISO_EXE_HDR:A.ISO_EXE]:
            sys.exit('REFUSED: %s: first 0x1000 bytes or EXE header differ from the base' % n)
    if struct.unpack_from('<I', base, A.ISO_EXE_HDR + 16)[0] != 0x95800:
        sys.exit('REFUSED: EXE length is not 0x95800')
    return base, stock, target


def classify_outside(base, target, nor_map=None):
    """Differences outside the EXE: logo and footer are ignored; inside the NOR map (nor, len) -> 'nor-map'; anything else
    refuses."""
    ign, other = [], []
    for o, n in runs(base, target, 0, len(base), 0):
        e = o + n
        if A.ISO_EXE <= o and e <= A.ISO_EXE + A.EXE_LEN:
            continue
        if ISO_LOGO[0] <= o and e <= ISO_LOGO[1]:
            ign.append(('logo', o, n))
        elif o >= len(base) - 36:
            ign.append(('footer', o, n))
        elif nor_map and nor_map[0] - A.NOR_ISO_DELTA <= o and e <= nor_map[0] - A.NOR_ISO_DELTA + nor_map[1]:
            ign.append(('nor-map', o, n))
        else:
            other.append((o, n))
    return ign, other


def parse_nor_map(v):
    if v == 'auto':
        return None
    try:
        nor, ln = (int(x, 0) for x in v.split(':'))
    except ValueError:
        sys.exit('REFUSED: --nor-map is auto or NOR:LEN')
    return nor, ln


def nor_redirect(target, stock, nor_map, blob_base):
    """-> redirect() result; exits with the refusal text."""
    try:
        return R.redirect(target, A.iso_exe(stock), A.iso_exe(target), nor_map, blob_base)
    except R.RedirectError as e:
        sys.exit('REFUSED: ' + str(e))


def print_edits(rd, te):
    print('NOR redirection for %s:' % rd['build']['title'])
    for ln in rd['report']:
        print('  ' + ln)
    print('  block 0 -> 0x%08X, %d bytes (the NOR map)' % (rd['block'][0], len(rd['block'][1])))
    print('  result EXE differs from the target EXE only in these places (our edits):')
    for addr, old, new, what in rd['edits']:
        print('    0x%08X %3d bytes  %s -> %s  %s' % (addr, len(new), old.hex() if any(old) else '(zeros)', new.hex(), what))
    n = sum(c for _, c in R.diff_runs(te, rd['exe']))
    print('  changed bytes against the target EXE: %d' % n)


def cmd_build(a):
    if len(a.nor_map) > 1:
        sys.exit('REFUSED: one --nor-map range is supported')
    base, stock, target = load_isos(a.base, a.stock, a.target)
    rd = None
    if a.nor_map:
        rd = nor_redirect(target, stock, parse_nor_map(a.nor_map[0]), int(a.blob_base, 0))
    ign, other = classify_outside(base, target, rd['build']['nor_map'] if rd else None)
    for k in ('logo', 'footer', 'nor-map'):
        g = [(o, n) for kk, o, n in ign if kk == k]
        if g:
            print('outside the EXE, %s: iso 0x%X..0x%X, %d runs, %d bytes%s' % (
                k, g[0][0], g[-1][0] + g[-1][1], len(g), sum(n for _, n in g), ' (ignored)' if k != 'nor-map' else ''))
    if other:
        sys.exit('REFUSED: the target reads data from NOR that this device does not have: ' +
                 ', '.join('iso 0x%X+%d' % x for x in other[:8]) + ('' if rd else ' (NOR redirection: --nor-map)'))
    be, te = A.iso_exe(base), A.iso_exe(target)
    if rd:
        print_edits(rd, te)
        te = rd['exe']
    rr = runs(be, te, 0, A.EXE_LEN, a.gap)
    rows = []
    for o, n in rr:
        addr = A.EXE_LOAD + o
        if addr + n > A.EXE_ROW_END:
            sys.exit('REFUSED: a difference at 0x%08X lies in the tail the stock start zeroes' % addr)
        rows.append((addr, be[o:o + n], te[o:o + n], False))
    blobs = [rd['block']] if rd else []
    for spec in a.blob:
        f, _, ad = spec.rpartition('@')
        blobs.append((int(ad, 0), open(f, 'rb').read()))
    if not rows:
        sys.exit('REFUSED: target equals base')
    os.makedirs(a.out, exist_ok=True)
    files = {}
    names = []
    for i, (d, p) in enumerate(blobs):
        nm = 'BLOB%d.DAT' % i
        files[nm] = A.pack_blob(d, p)
        names.append(nm)
    files['PATCH.DAT'] = A.pack_patch(rows, A.crc32(be), A.crc32(te), len(blobs))
    icon = None
    if a.icon:
        files['ICON.565'] = open(a.icon, 'rb').read()
        if len(files['ICON.565']) != 4608:
            sys.exit('REFUSED: icon is not 4608 bytes')
        icon = 'ICON.565'
    if len(a.text) > 60 or not 1 <= len(a.name) <= 31 or not 1 <= len(a.version) <= 16:
        sys.exit('REFUSED: name 1..31, text up to 60, version 1..16 characters')
    bad = A.screen_text_errors(name=a.name, text=a.text, version=a.version)
    if bad:                                   # menu design §4: only characters the device fonts can draw
        sys.exit('REFUSED: characters without a glyph in the device font: ' + '; '.join(bad))
    extra = []
    for p in a.file:
        nm = os.path.basename(p)
        if nm.upper().endswith('.BIN') or nm.upper() in files or nm.upper() == 'APP.INF' or nm.upper().startswith('BLOB'):
            sys.exit('REFUSED: data file name %s (no .BIN: the loader takes it for a program; no folder file names)' % nm)
        files[nm] = open(p, 'rb').read()
        extra.append(nm)
    files['APP.INF'] = A.make_inf(a.name, a.text, a.version, len(be), A.crc32(be), files, icon, names, extra).encode()
    for nm, d in files.items():
        open(os.path.join(a.out, nm), 'wb').write(d)
    print('rows %d, changed bytes %d, PATCH.DAT %d bytes CRC-32 %08X sha256 %s' % (
        len(rows), sum(int(np.count_nonzero(np.frombuffer(o, np.uint8) != np.frombuffer(n, np.uint8))) for _, o, n, _ in rows),
        len(files['PATCH.DAT']), A.crc32(files['PATCH.DAT']), sha(files['PATCH.DAT'])))
    print('base EXE CRC-32 %08X, result CRC-32 %08X' % (A.crc32(be), A.crc32(te)))
    for addr, o, n, _ in rows:
        print('  row 0x%08X  %4d bytes' % (addr, len(o)))
    return verify(a.out, base, te, rd['block'] if rd else None)


def read_dir(d):
    return {f: open(os.path.join(d, f), 'rb').read() for f in os.listdir(d) if os.path.isfile(os.path.join(d, f))}


def verify(d, base, target_exe=None, nor_block=None):
    """target_exe: expected result EXE (bytes); nor_block: expected (dst, payload) of block 0."""
    try:
        sc = A.scan(read_dir(d))
        A.nor_exe_header(A.iso_nor(base, A.NOR_EXE_HDR, 32), sc['patch']['base_len'])
        exe, blk = A.apply_rows(sc, A.iso_nor(base, A.NOR_EXE, A.EXE_LEN))
    except A.SpError as e:
        print('REFUSED (loader code %d): %s' % (e.code, e.text))
        return 1
    print('verify: folder whole, base accepted, result CRC-32 %08X sha256 %s' % (A.crc32(exe), sha(exe)))
    if target_exe is not None:
        same = exe == target_exe
        print('verify: result %s the %starget EXE byte for byte' % ('EQUALS' if same else 'DIFFERS FROM',
                                                                   'NOR-redirected ' if nor_block else ''))
        if not same:
            return 1
    if nor_block is not None:
        same = bool(sc['blobs']) and sc['blobs'][0] == nor_block
        print('verify: block 0 %s the NOR map of the target' % ('EQUALS' if same else 'DIFFERS FROM'))
        if not same:
            return 1
    return 0


def cmd_verify(a):
    base = open(a.base, 'rb').read()
    if sha(base) != BASE_SHA:
        print('note: BASE is not the known installed image')
    if not a.target:
        return verify(a.dir, base)
    target = open(a.target, 'rb').read()
    if R.sha(target) in R.NOR_BUILDS:
        if not a.stock:
            sys.exit('REFUSED: --stock is needed to verify a NOR-redirected target')
        rd = nor_redirect(target, open(a.stock, 'rb').read(), None, A.scan(read_dir(a.dir))['blobs'][0][0])
        print_edits(rd, A.iso_exe(target))
        return verify(a.dir, base, rd['exe'], rd['block'])
    return verify(a.dir, base, A.iso_exe(target))


def cmd_info(a):
    files = read_dir(a.dir)
    print(files['APP.INF'].decode())
    try:
        sc = A.scan(files)
    except A.SpError as e:
        print('damaged:', e.text)
        return 1
    p = sc['patch']
    print('PATCH.DAT: %d rows, base %d bytes CRC %08X, result CRC %08X, blocks %d' % (
        len(p['rows']), p['base_len'], p['base_crc'], p['result_crc'], p['n_blobs']))
    for addr, o, n, ib in p['rows']:
        print('  %s 0x%08X %4d bytes' % ('block' if ib else 'exe  ', addr, len(o)))
    for d, b in sc['blobs']:
        print('  block -> 0x%08X %d bytes' % (d, len(b)))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = ap.add_subparsers(dest='cmd', required=True)
    b = s.add_parser('build')
    for k in ('--base', '--stock', '--target', '--out', '--name', '--text', '--version'):
        b.add_argument(k, required=True)
    b.add_argument('--icon')
    b.add_argument('--gap', type=int, default=8)
    b.add_argument('--blob', action='append', default=[])
    b.add_argument('--file', action='append', default=[])
    b.add_argument('--nor-map', action='append', default=[])
    b.add_argument('--blob-base', default='0x43100000')
    v = s.add_parser('verify')
    v.add_argument('dir')
    v.add_argument('--base', required=True)
    v.add_argument('--target')
    v.add_argument('--stock')
    i = s.add_parser('info')
    i.add_argument('dir')
    a = ap.parse_args(argv)
    return {'build': cmd_build, 'verify': cmd_verify, 'info': cmd_info}[a.cmd](a)


if __name__ == '__main__':
    sys.exit(main())
