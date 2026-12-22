#!/usr/bin/env python3
"""L0-B: enumeration of power-cut snapshots during loader replacement — summaries in mcpscope/ref/l0/ and the check "in no snapshot does control
go into invalid code; from every snapshot there is a way back" (per the loader spec, stage L0).

    python3 mcpscope/tools/l0/run_l0.py [--image IMAGE.img] [--only O1,T1] [--out mcpscope/ref/l0] [--torn O1,T1]

--image: a real image of the device disk (read into memory, the file is not changed) — then the scenarios also run on it (names with "R").
No device needed; writes nothing except the summary files in --out.
"""
import argparse
import csv
import re
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fsmodel as F  # noqa: E402
import scenarios as SC  # noqa: E402
import stage0 as S0  # noqa: E402

OLD, NEW, SMALL = 'old', 'new', 'small'


# ------------------------------------------------------------------ scenario descriptions
def scenarios(image=None):
    """{name: dict(kind, layout, ...)}. kind 'one' — the real r7j code; 'two' — a model from the text of the loader spec."""
    sc = {
        'O1': dict(kind='one', layout=SC.CLEAN, new_size=24000,
                   what='one copy; new ≈ size of r7j (24 KB)'),
        'O2': dict(kind='one', layout='with holes', new_size=24000,
                   what='one copy; disk with holes, /DPOSMCP.BIN and .new in different FAT sectors'),
        'O3': dict(kind='one', layout=SC.CLEAN, new_size=160000,
                   what='one copy; new is ~7 times larger (the spec: "several times larger" 🟡)'),
        'O4': dict(kind='one', layout='with holes', new_size=160000, what='one copy; larger and with holes'),
        'O5': dict(kind='one', layout=SC.CLEAN, new_size=4096, small=True,
                   what='first transition to "two copies": r7j -> small stage (4 KB, synthetic); /LOADER/A.BIN already present'),
        'T1': dict(kind='two', layout=SC.CLEAN, new_size=160000, a=1, b=None, running='A', target='B', new_no=2,
                   what='two copies (model): A#1 running, no B -> B#2 is written'),
        'T2': dict(kind='two', layout='with holes', new_size=160000, a=1, b=0, running='A', target='B', new_no=2,
                   what='two copies (model): A#1 running, B#0 valid (older) -> B#2 is written'),
        'T3': dict(kind='two', layout=SC.CLEAN, new_size=160000, a=2, b=1, running='B', target='A', new_no=3,
                   what='two copies (model): A#2 "intact but not working", finger entry into B#1 -> A#3 is written'),
    }
    if image:                            # real image: the same scenarios, the layout — whatever is on the device disk
        base = dict(layout='image', image=image)
        sc['R1'] = dict(base, kind='one', new_size=24000, what='real image: as O1 (one copy, 24 KB)')
        sc['R3'] = dict(base, kind='one', new_size=160000, what='real image: as O3 (one copy, 160 KB)')
        sc['R5'] = dict(base, kind='one', new_size=4096, small=True,
                        what='real image: as O5 (first transition to "two copies", /LOADER/A.BIN already present)')
        sc['RT1'] = dict(base, kind='two', new_size=160000, a=1, b=None, running='A', target='B', new_no=2,
                         what='real image: as T1 (two copies, model; A#1, no B -> B#2)')
        sc['RT2'] = dict(base, kind='two', new_size=160000, a=1, b=0, running='A', target='B', new_no=2,
                         what='real image: as T2 (two copies, model; A#1, B#0 -> B#2)')
        sc['RT3'] = dict(base, kind='two', new_size=160000, a=2, b=1, running='B', target='A', new_no=3,
                         what='real image: as T3 (two copies, model; A#2, finger entry into B#1 -> A#3)')
    return sc


def prepare(disk, s):
    """Build the scenario disk. -> (known, others, new, extra information)."""
    old = SC.old_loader()
    if s['kind'] == 'one':
        new = SC.synth_loader(s['new_size'], 7) if not s.get('small') else SC.synth_loader(s['new_size'], 99)
        extra = [(SC.A, SC.synth_loader(160000, 11, install_no=1))] if s.get('small') else []
        files = SC.make_disk(disk, s['layout'], image=s.get('image'), extra=extra)
        if s['layout'] == 'image':
            r, old, _ = disk.get(SC.DST)
            assert r == 0 and old, 'no /DPOSMCP.BIN on the image — the "one copy" scenario makes no sense on it'
        known = {OLD: old, NEW: new}
        skip = (SC.DST, SC.TMP)
    else:
        small = SC.synth_loader(4096, 99)
        extra = [(SC.DST, small), (SC.A, SC.synth_loader(160000, 11, install_no=s['a']))]
        if s['b'] is not None:
            extra.append((SC.B, SC.synth_loader(150000, 13, install_no=s['b'])))
        new = SC.synth_loader(s['new_size'], 7, install_no=s['new_no'])
        files = SC.make_disk(disk, s['layout'], image=s.get('image'), extra=extra)
        known = {SMALL: small, OLD: old}
        skip = (SC.A, SC.B, SC.NEW2)
    others = {p: v for p, v in files.items() if p not in skip}
    return known, others, new


# ------------------------------------------------------------------ enumeration
def norm(st):
    """File state without numbers (for the summary)."""
    return st.split(' ')[0] + (' ' + st.split(' ')[1] if st.startswith('truncated') else '') if st else st


def sweep(disk, name, s, torn=True):
    known, others, new = prepare(disk, s)
    info = disk.info()
    if s['kind'] == 'one':
        labels, marks = SC.run_one_copy(disk, new)
        rec_p = SC.recover_one_copy(known[OLD], new)
        rec_l = SC.recover_link(new)
    else:
        target = SC.A if s['target'] == 'A' else SC.B
        labels, marks = SC.run_two_copy(disk, new, target)
        rec_p = rec_l = recover_two(new, target, s['target'])
    J = len(labels)
    rows = []

    def row_for(k, kind, rec, torn_data=None, pattern=''):
        r = SC.eval_snapshot(disk, k, known, others, rec, torn_data, touch=kind == 'link' or (kind == 'power' and (k in (0, J) or k % 25 == 0)))
        step, cmd, phase = labels[k - 1] if k else ('0', 'before start', '')
        r.update(kind=kind, step=step, cmd=cmd, phase=phase, pattern=pattern,
                 sector=F.sector_role(info, disk.journal_sec(k - 1)) if k else '')
        if s['kind'] == 'two':
            r.update(A=SC.copy_state(disk, SC.A), B=SC.copy_state(disk, SC.B), NEW2=SC.copy_state(disk, SC.NEW2),
                     pick=SC.choose_copy(disk, False), pick_finger=SC.choose_copy(disk, True))
        return r
    for k in range(J + 1):
        rows.append(row_for(k, 'power', rec_p))
    for k in sorted({m for m, _ in marks}):
        rows.append(row_for(k, 'link', rec_l))
    if torn:
        for k in range(1, J + 1):
            new_sec, old_sec = disk.journal_data(k - 1)
            for pat, data in dict(SC.TORN, **{'half': new_sec[:256] + old_sec[256:]}).items():
                rows.append(row_for(k, 'torn', rec_p, data, pat))
    disk.goto(J)
    return dict(name=name, s=s, rows=rows, J=J, marks=marks, info=info, new=new, known=known)


def recover_two(new, target, tname):
    """Recovery per the loader spec, "two copies": the small stage starts a valid copy -> the update is repeated (model).
    -> the chosen copy after the repeat."""
    def rec(disk, out):
        disk.scratch_begin()
        try:
            disk.mount()
            if out != SMALL:
                return 'small stage did not start: ' + out
            for _ in SC.two_copy_steps(disk, new, target):
                pass
            disk.mount()
            return 'repeat → ' + str(SC.choose_copy(disk, False))
        finally:
            disk.scratch_rollback()
    return rec


# ------------------------------------------------------------------ checks (what counts as a violation)
def violations(res):
    """Violations of the requirements in the enumeration result. Empty — everything per the loader spec."""
    s, out = res['s'], []
    for r in res['rows']:
        where = '%s k=%d %s %s' % (r['kind'], r['k'], r['step'], r['pattern'])
        if r['boot'] == S0.BAD or r['touch'] == S0.BAD:
            out.append(where + ': control went into invalid code')
        if r['touch'] not in (S0.STOCK, '—'):
            out.append(where + ': a touch at power-on did not leave the stock firmware')
        if r['kind'] == 'torn':
            continue                                  # a torn sector — beyond the requirements, summary only
        if r['others']:
            out.append(where + ': other files damaged %s' % r['others'])
        if s['kind'] == 'one':
            if r['boot'] not in (OLD, NEW, S0.STOCK):
                out.append(where + ': outcome %s' % r['boot'])
            exp = NEW
            if not r['recover'].endswith('→ ' + (OLD if r['boot'] == S0.STOCK else exp)) and r['kind'] == 'power':
                out.append(where + ': recovery failed: %s' % r['recover'])
            if r['kind'] == 'link' and not r['recover'].endswith('→ ' + exp):
                out.append(where + ': repeat after a link cut: %s' % r['recover'])
        else:
            if r['boot'] != SMALL:
                out.append(where + ': the initial stage did not start the small stage (%s)' % r['boot'])
            if r['pick'] not in (s['running'], s['target']):
                out.append(where + ': without a finger chosen %s' % r['pick'])
            if r['pick_finger'] in (None, 'AMBIGUOUS'):
                out.append(where + ': with a finger chosen %s' % r['pick_finger'])
            if not r['recover'].endswith('→ ' + s['target']):
                out.append(where + ': update repeat: %s' % r['recover'])
    return out


# ------------------------------------------------------------------ summary
def summary(res):
    """Summary lines: consecutive snapshots with the same outcome — as one range."""
    s, groups = res['s'], []
    for r in res['rows']:
        if r['kind'] == 'torn':
            continue
        fs = r['fsck']
        fsn = ', '.join(x for x in (('lost cl. %d' % fs['lost']) if fs['lost'] else '',
                                    ('shared cl. %d' % fs['crosslinked']) if fs['crosslinked'] else '',
                                    ('length≠chain %d' % len(fs['size_mismatch'])) if fs['size_mismatch'] else '',
                                    ('FAT1≠FAT2 %d' % fs['fat_mismatch']) if fs['fat_mismatch'] else '') if x) or 'clean'
        if s['kind'] == 'one':
            key = (r['kind'], r['step'], r['phase'], r['boot'], norm(r['dst']), norm(r['tmp']), fsn, r['recover'])
        else:
            key = (r['kind'], r['step'], r['boot'], norm(r['A']), norm(r['B']), norm(r['NEW2']), str(r['pick']),
                   str(r['pick_finger']), fsn, r['recover'])
        if groups and groups[-1]['key'] == key and groups[-1]['last'] + 1 >= r['k'] and r['kind'] == 'power':
            groups[-1]['last'] = r['k']
        else:
            groups.append(dict(key=key, first=r['k'], last=r['k'], cmd=r['cmd']))
    return groups


def torn_summary(res):
    agg = {}
    for r in res['rows']:
        if r['kind'] != 'torn':
            continue
        key = (r['boot'] if res['s']['kind'] == 'one' else '%s/%s' % (r['boot'], r.get('pick')),
               'others intact' if not r['others'] else 'damaged: ' + ', '.join(sorted(r['others'])[:3]) +
               (' …' if len(r['others']) > 3 else ''))
        agg.setdefault(key, []).append('%d%s' % (r['k'], {'0xFF': 'f', '0x00': 'z', 'half': 'h'}[r['pattern']]))
    return agg


def write_md(res, out_dir, elapsed):
    s = res['s']
    p = os.path.join(out_dir, '%s.md' % res['name'])
    i = res['info']
    with open(p, 'w', encoding='utf-8') as f:
        f.write('# %s — %s\n\n' % (res['name'], s['what']))
        f.write('State: %s. Disk layout: %s; FS: type %d (2 = FAT16), cluster %d sect., FAT ×%d of %d sect., '
                'root from %d, data from %d, FAT entries %d. Sector writes during the procedure: %d. Time: %.1f s.\n\n' % (
                    'simulation of the r7j code' if s['kind'] == 'one' else 'model from the text of the loader spec (no code)', s['layout'],
                    i['fs_type'], i['csize'], i['n_fats'], i['fsize'], i['dirbase'], i['database'], i['n_fatent'],
                    res['J'], elapsed))
        if s['kind'] == 'one':
            f.write('| cut | snapshots k | spec step | command / phase | power-on | /DPOSMCP.BIN | .new | FS | recovery |\n'
                    '|---|---|---|---|---|---|---|---|---|\n')
            for g in summary(res):
                kind, step, phase, boot, dst, tmp, fsn, rec = g['key']
                f.write('| %s | %s | %s | %s | %s | %s | %s | %s | %s |\n' % (
                    kind, g['first'] if g['first'] == g['last'] else '%d–%d' % (g['first'], g['last']), step,
                    g['cmd'] + (' / ' + phase if phase else ''), boot, dst, tmp, fsn, rec))
        else:
            f.write('| cut | snapshots k | spec step | command | power-on | A | B | NEW.BIN | choice without finger | with finger | FS | '
                    'recovery |\n|---|---|---|---|---|---|---|---|---|---|---|---|\n')
            for g in summary(res):
                kind, step, boot, a, b, n2, pick, pf, fsn, rec = g['key']
                f.write('| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |\n' % (
                    kind, g['first'] if g['first'] == g['last'] else '%d–%d' % (g['first'], g['last']), step, g['cmd'],
                    boot, a, b, n2, pick, pf, fsn, rec))
        ts = torn_summary(res)
        if ts:
            f.write('\n**Torn sector write** (beyond the requirements; f = sector 0xFF, z = zeros, h = half new): '
                    'snapshots %d.\n\n| power-on | other files | snapshots |\n|---|---|---|\n' % sum(len(v) for v in ts.values()))
            for (boot, oth), ks in sorted(ts.items()):
                f.write('| %s | %s | %s |\n' % (boot, oth, ' '.join(ks) if len(ks) <= 40 else ' '.join(ks[:40]) + ' … (%d)' % len(ks)))
    csvp = os.path.join(out_dir, '%s.csv' % res['name'])
    cols = ['kind', 'k', 'pattern', 'step', 'cmd', 'phase', 'sector', 'boot', 'touch', 'dst', 'tmp', 'A', 'B', 'NEW2', 'pick',
            'pick_finger', 'others', 'lost', 'crosslinked', 'size_mismatch', 'fat_mismatch', 'recover']
    with open(csvp, 'w', newline='', encoding='utf-8') as f:
        w = csv.writer(f)
        w.writerow(cols)
        for r in res['rows']:
            fs = r['fsck']
            w.writerow([r.get(c, '') if c not in ('lost', 'crosslinked', 'size_mismatch', 'fat_mismatch', 'others') else
                        (len(fs[c]) if c == 'size_mismatch' else fs[c]) if c != 'others' else ' '.join(r['others'])
                        for c in cols])
    if s['layout'] == 'image':
        for q in (p, csvp):
            t = open(q, encoding='utf-8').read()
            open(q, 'w', encoding='utf-8').write(mask(t))
    return p


SID_RE = re.compile(r'(/cal/)[^\s,|;]+', re.I)


def mask(text):
    """Calibration file names contain the chip number (SID) — in the tables of the real image they are replaced with <SID>."""
    return SID_RE.sub(lambda m: m.group(1) + '<SID…>', text)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--image')
    ap.add_argument('--only')
    ap.add_argument('--out', default=os.path.join(F.ROOT, 'mcpscope', 'ref', 'l0'))
    ap.add_argument('--torn', default='O1,O2,O5,T1,R1,R5,RT1', help='scenarios with a torn sector write ("-" — none)')
    a = ap.parse_args(argv)
    os.makedirs(a.out, exist_ok=True)
    disk = F.Disk()
    bad = 0
    for name, s in scenarios(a.image).items():
        if a.only and name not in a.only.split(','):
            continue
        t = time.time()
        res = sweep(disk, name, s, torn=name in a.torn.split(','))
        v = violations(res)
        p = write_md(res, a.out, time.time() - t)
        n = {k: sum(1 for r in res['rows'] if r['kind'] == k) for k in ('power', 'link', 'torn')}
        print('%s: writes %d, snapshots %s, violations %d, %.1f s -> %s' % (name, res['J'], n, len(v), time.time() - t,
                                                                       os.path.relpath(p, F.ROOT)))
        for x in v[:10]:
            print('   ', x)
        bad += len(v)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
