#!/usr/bin/env python3
"""C1-V: pin-check tool for an FPGA design build (pin-check tool requirements 1–6).

  python3 -m mcpscope.tools.c1.pins.pincheck build BUILD_FOLDER [--design FILE.bin | --design-sha256 HEX] [--json OUTPUT]
      both report tables, the pin file (checksum and added lines), build parameters — against our own list of 148 pins;
  python3 -m mcpscope.tools.c1.pins.pincheck snap FILE.npz [--list new|stock] [--key KEY]
  python3 -m mcpscope.tools.c1.pins.pincheck snap --hex HEX [--list new|stock]
      JTAG SAMPLE snapshot against the direction list (port E lines — conditioned on the levels of the same snapshot);
  python3 -m mcpscope.tools.c1.pins.pincheck list
      print our own list (148 pins).

Exit code: 0 — 0 discrepancies; 1 — there are discrepancies (each one and their count are printed); 2 — input files not read or not
parsed (check not performed). The sha256 of the checked design file is printed.

BUILD_FOLDER — the `build_std.sh` folder (`gs/`): files are looked up as `impl/pnr/<name>.rpt.txt`, `impl/pnr/device.cfg`, `impl/pnr/cmd.do`,
`r.tcl`, the pin file — by the name from `cmd.do`; the design file — `impl/pnr/<name>.bin`, if not given explicitly. The same names directly in the folder are
accepted too (a copy of the reports, `mcpscope/ref/c1/c/scope9_c300/`)."""
import argparse
import glob
import hashlib
import json
import os
import sys

if __package__ in (None, ''):
    sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..')))
    __package__ = 'mcpscope.tools.c1.pins'

from . import build as B          # noqa: E402
from . import pinlist as PL       # noqa: E402
from . import report as R         # noqa: E402
from . import snapshot as S       # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))


def tool_sha256():
    """Checksum of the tool itself (all .py files of the folder, in name order) — for the check record."""
    h = hashlib.sha256()
    for f in sorted(glob.glob(os.path.join(HERE, '*.py'))):
        h.update(os.path.basename(f).encode() + b'\0')
        with open(f, 'rb') as fh:
            h.update(fh.read())
    return h.hexdigest()


def _find(d, name):
    for p in (os.path.join(d, 'impl', 'pnr', name), os.path.join(d, name)):
        if os.path.isfile(p):
            return p
    return None


def _find_glob(d, pat):
    for base in (os.path.join(d, 'impl', 'pnr'), d):
        g = sorted(glob.glob(os.path.join(base, pat)))
        if g:
            return g
    return []


class InputError(Exception):
    pass


def load_build_dir(d, design=None):
    rpts = _find_glob(d, '*.rpt.txt')
    if len(rpts) != 1:
        raise InputError('%s must contain exactly one report *.rpt.txt (impl/pnr/), found %d' % (d, len(rpts)))
    rpt = rpts[0]
    cfg, cmd = _find(d, 'device.cfg'), _find(d, 'cmd.do')
    tcl = os.path.join(d, 'r.tcl')
    for n, p in (('device.cfg', cfg), ('cmd.do', cmd), ('r.tcl', tcl if os.path.isfile(tcl) else None)):
        if not p:
            raise InputError('%s has no %s' % (d, n))
    cmdd = R.parse_cmd(open(cmd, encoding='utf-8', errors='replace').read())
    if '-cst' not in cmdd:
        raise InputError('cmd.do does not name the pin file (-cst)')
    cst = os.path.join(d, os.path.basename(cmdd['-cst']))
    if not os.path.isfile(cst):
        raise InputError('the build pin file %s is not in %s' % (os.path.basename(cmdd['-cst']), d))
    if design is None:
        base = os.path.basename(rpt)[:-len('.rpt.txt')]
        cand = _find(d, base + '.bin')
        design = cand
    loc = os.path.join(d, 'loc.cst')                     # K1-V: placement of the PE0 clock cells (if the build has LOC=1)
    lo4 = os.path.join(d, 'loc_o4.cst')                  # F2-N: FAST — also placements of the bus 6 select cells (build_f2.sh appends after loc.cst)
    return dict(rpt=rpt, cfg=cfg, cmd=cmd, tcl=tcl, cst=cst, design=design, loc=loc if os.path.isfile(loc) else None,
                loc_o4=lo4 if os.path.isfile(lo4) else None)


def run_build(d, design=None, design_sha=None, out=print):
    try:
        f = load_build_dir(d, design)
        rd = lambda p: open(p, encoding='utf-8', errors='replace').read()        # noqa: E731
        src = 'checksum given on the command line (taken on the build machine)'
        if design_sha is None:
            src = 'file %s' % f['design'] if f['design'] else ''
            if not f['design']:
                raise InputError('design file (.bin) not found and not given: the check has nothing to be bound to')
            design_sha = PL.file_sha256(f['design'])
        ref = open(os.path.join(PL.ROOT, PL.CST_PATH), 'rb').read()
        bad, info = B.check(rd(f['rpt']), rd(f['cfg']), rd(f['tcl']), rd(f['cmd']), open(f['cst'], 'rb').read(), ref, design_sha,
                            (open(f['loc'], 'rb').read() + (open(f['loc_o4'], 'rb').read() if f['loc_o4'] else b''))
                            if f['loc'] else None)
    except (OSError, InputError, R.ReportError) as e:
        out('ERROR: check not performed: %s' % e)
        return 2, None
    for b in bad:
        out('MISMATCH: ' + b)
    for ln in info.get('cst_added') or []:
        out('pin file: an allowed line was appended (group placement): %s' % ln)
    for ln in info.get('loc_lines') or []:
        out('loc: cell placement (PE0 clock; F2-N — bus 6 select): %s' % ln)
    if info.get('loc_sha256'):
        out('loc (tail of the pin file): sha256 %s' % info['loc_sha256'])
    out('report: %s' % f['rpt'])
    out('build pin file: %s, sha256 %s (in the repository %s: %s)' % (f['cst'], info.get('cst_sha256'), PL.CST_PATH,
                                                                  'matches' if info.get('cst_sha256') == PL.CST_SHA256 else 'does NOT match'))
    if info.get('cst_drive'):
        ma = info['cst_drive']
        out('pin file %d mA (P-5 Z1 / P-6 Z2): repository + DRIVE=%d on adc_clk[0…7] (%s, sha256 %s); ADC clock drive checked against %d'
            % (ma, ma, PL.DRIVE_VARIANTS[ma][0], PL.DRIVE_VARIANTS[ma][1], ma))
    uc_raw = info.get('user_code')
    uc = norm_user_code(uc_raw)
    out('build user_code: %s%s' % (uc, '' if uc == uc_raw else ' (in device.cfg "%s" — that is how Gowin writes it)' % uc_raw))
    out('pins in the list: %d (described %d, undescribed %d)' % (len(PL.PINS), sum(p.described for p in PL.PINS.values()),
                                                                sum(not p.described for p in PL.PINS.values())))
    out('discrepancies: %d' % len(bad))
    out('design file sha256: %s (%s)' % (design_sha, src))
    res = dict(kind='fpga-build', discrepancies=len(bad), items=bad, design_sha256=design_sha, cst_sha256=info.get('cst_sha256'),
               cst_added=info.get('cst_added'), cst_drive12=bool(info.get('cst_drive12')), cst_drive24=bool(info.get('cst_drive24')), cst_drive=info.get('cst_drive'), loc_sha256=info.get('loc_sha256'), loc_lines=info.get('loc_lines'), user_code=uc, user_code_cfg=uc_raw, report=f['rpt'], tool_sha256=tool_sha256())
    return (1 if bad else 0), res


def norm_user_code(v):
    """F1-S (F1-A N-10): Gowin writes "0x0x0000F101" into device.cfg (extra prefix; scope9 0xC300 too) → "0x0000F101".
    Other values — as they are."""
    if isinstance(v, str) and v.lower().startswith('0x0x'):
        return '0x' + v[4:]
    return v


def run_snap(path=None, hexs=None, which='new', key=None, out=print):
    snaps = []
    try:
        if hexs is not None:
            snaps.append(('hex', 0, S.from_hex(hexs)))
        else:
            import numpy as np
            z = np.load(path)
            keys = [key] if key else list(z.files)
            for k in keys:
                a = z[k]
                if a.ndim != 2 or a.shape[1] != PL.BSR_LEN:
                    raise InputError('%s: array %s of shape %s, (N, %d) required' % (path, k, a.shape, PL.BSR_LEN))
                for i, row in enumerate(a):
                    snaps.append((k, i, [int(x) for x in row]))
    except (OSError, ValueError, KeyError, InputError) as e:
        out('ERROR: snapshot not read: %s' % e)
        return 2, None
    nbad = 0
    items = []
    for k, i, bits in snaps:
        for b in S.compare(bits, which):
            nbad += 1
            items.append(dict(key=k, index=i, **b))
            out('MISMATCH: snapshot %s[%d], pin %s: %s, expected %s (%s)' % (k, i, b.get('pin'), b.get('got', '?'), b.get('want', '?'), b['why']))
    nc = S.not_compared(which)
    out('list: %s; snapshots: %d; pins in the snapshot: %d (JTAG 16, 17, 19, 20 are not in the chain)%s' % (
        which, len(snaps), len(S.LISTS[which]), '; not compared: %s' % nc if nc else ''))
    out('discrepancies: %d' % nbad)
    return (1 if nbad else 0), dict(kind='fpga-snapshot', list=which, snapshots=len(snaps), discrepancies=nbad, items=items)


def run_list(out=print):
    for n in sorted(PL.PINS):
        p = PL.PINS[n]
        out('%3d  %-12s %-3s  pull %-4s drive %-2s %s  bit %s/%s  %s' % (
            n, p.port or '-', p.dir, p.pull, p.drive, p.type, p.ctl, p.dat, p.src))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    b = sp.add_parser('build')
    b.add_argument('dir')
    g = b.add_mutually_exclusive_group()
    g.add_argument('--design')
    g.add_argument('--design-sha256')
    b.add_argument('--json')
    s = sp.add_parser('snap')
    s.add_argument('file', nargs='?')
    s.add_argument('--hex')
    s.add_argument('--list', choices=('new', 'stock'), default='new')
    s.add_argument('--key')
    s.add_argument('--json')
    sp.add_parser('list')
    a = ap.parse_args(argv)
    if a.cmd == 'list':
        return run_list()
    if a.cmd == 'build':
        code, res = run_build(a.dir, a.design, a.design_sha256.lower() if a.design_sha256 else None)
    else:
        if (a.file is None) == (a.hex is None):
            print('ERROR: FILE.npz or --hex is required')
            return 2
        code, res = run_snap(a.file, a.hex, a.list, a.key)
    if res is not None and a.json:
        with open(a.json, 'w') as f:
            json.dump(res, f, ensure_ascii=False, indent=1)
    return code


if __name__ == '__main__':
    sys.exit(main())
