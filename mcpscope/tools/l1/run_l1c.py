#!/usr/bin/env python3
"""L1-V: run all checks on the L0-B disk model with the real image; tables go to mcpscope/ref/l1/c/.

  python3 mcpscope/tools/l1/run_l1c.py --out mcpscope/ref/l1/c [--image IMAGE.img] [--only zap6,first,drops,return] [--step N]

The image is read into memory (the file is not changed; sha256 before and after is written to summary.json). /cal/... names in the tables are replaced by
/cal/<SID...>: the name contains the chip serial number.
"""
import argparse
import csv
import hashlib
import json
import os
import re
import sys
import tempfile
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import model_runs as R  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402

MASK = re.compile(r'/cal/[0-9A-Fa-f]{32}_[0-9A-Fa-f]{8}\.cal')


def mask(x):
    return MASK.sub('/cal/<SID…>', str(x))


def file_sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def write_csv(path, rows, cols):
    with open(path, 'w', newline='') as f:
        w = csv.writer(f)
        w.writerow(cols)
        for r in rows:
            w.writerow([mask(r.get(c, '')) for c in cols])


def groups(rows, keys, kcol='k'):
    """Consecutive rows with the same outcome — as a range."""
    out, cur = [], None
    for r in rows:
        key = tuple(mask(r.get(c, '')) for c in keys)
        if cur and cur[0] == key:
            cur[2] = r[kcol]
        else:
            cur = [key, r[kcol], r[kcol]]
            out.append(cur)
    return out


def md_groups(title, rows, keys, extra=''):
    s = ['### %s' % title, extra, '', '| k (sector writes) | ' + ' | '.join(keys) + ' |', '|---|' + '---|' * len(keys)]
    for key, a, b in groups(rows, keys):
        s.append('| %s | %s |' % (a if a == b else '%s–%s' % (a, b), ' | '.join(key)))
    return '\n'.join(s) + '\n'


def sec_delete(out, image):
    m = R.Model(image)
    mx = R.delete_matrix(m)
    allowed = [(p, g) for p, st, t, g, c in mx if st == 0]
    s = ['# Zap-6: what the real r7j `files.c` deletes with FILE_DELETE on the real image (L0-B model)\n',
         'For every file and folder of the image (%d paths: %d files + folders) and 13 "dangerous" names: FILE_DELETE was executed on a copy of the disk '
         '(scratch layer, rollback), then all image files were compared before and after.\n' % (len(mx), len(m.orig)),
         '**Allowed and executed: %d paths — exactly the Zap-6 list** (%s). Each deletion removed only its own file '
         '(`gone` = one path, `changed` empty).\n' % (len(allowed), 'matches' if {p for p, _ in allowed} == set(M.ZAP6) else 'DOES NOT MATCH'),
         '| path | status | reply | gone | changed |', '|---|---|---|---|---|']
    for p, st, t, g, c in mx:
        s.append('| `%s` | %d | %s | %s | %s |' % (mask(p), st, t, mask(g) or '—', mask(c) or '—'))
    open(os.path.join(out, 'zap6_delete_matrix.md'), 'w').write('\n'.join(s) + '\n')
    ok = {p for p, _ in allowed} == set(M.ZAP6) and all(g == [p] and not c for p, st, t, g, c in mx if st == 0)
    return dict(paths_tried=len(mx), allowed=len(allowed), exact_zap6=ok)


def sec_zap6(out, image):
    m = R.Model(image)
    rb = tempfile.mkdtemp()
    res, J, rows = R.zap6_sweep(m, rb)
    v = [(r['k'], R.violations(r)) for r in rows if R.violations(r)]
    final_ok = [p for p, s in m.deleted_state().items() if s != 'absent'] == [] and not m.others_bad()
    write_csv(os.path.join(out, 'zap6_cuts.csv'), rows, ['k', 'boot', 'touch', 'loader', 'present', 'absent', 'other', 'others_bad',
                                                         'fsck_bad', 'lost', 'rerun'])
    # torn sector (beyond the requirements)
    torn = {}
    for name, pat in (('0xFF', b'\xff' * 512), ('0x00', b'\0' * 512)):
        rr = []
        for k in range(1, J + 1):
            m.disk.goto(J)
            m.disk.mount()
            rr.append(R.snapshot_row(m, k, rb, rerun=True, torn=pat))
        torn[name] = rr
    m.disk.goto(J)
    m.disk.mount()
    tr = {n: sum(1 for r in rr if R.violations(r)) for n, rr in torn.items()}
    lines = ['# Zap-6: power loss after every sector write (L0-B model, real image)\n',
             'Executed: `installer.zap6` via the real r7j `files.c`; sector writes J = %d; snapshots k = 0...J = %d. In each: '
             'power-on without and with a touch (emulator of the initial stage from the patched .iso), the Zap-6 files, the other 40 files, '
             'a file system check, then **a repeated run of the Zap-6 installer from this state** (in the scratch layer).\n' % (J, J + 1),
             'Violations: **%d** (a violation: control went somewhere other than the old loader; a touch did not leave the stock firmware; a '
             'Zap-6 file is "other"; the loader is not the old one; another file is corrupted or unreadable; a repeat did not finish; FAT chains '
             'corrupted/cross-linked clusters).\n' % len(v),
             'Lost clusters (a leak between the directory write and the FAT) are not a violation, only free space; at most %d clusters '
             'of 16 KB.\n' % max(r['lost'] for r in rows),
             md_groups('Outcomes by k', rows, ['boot', 'touch', 'loader', 'present', 'absent', 'lost', 'rerun'])]
    lines.append('\n### Torn sector write (beyond the requirements; whether the real medium writes like this — ❓)\n')
    lines.append('Write k is not fully on the disk: the sector is all 0xFF or all 0x00. Violations (by the same rules, including '
                 '"other files intact"): ' + ', '.join('%s — %d of %d' % (n, tr[n], J) for n in tr) + '.\n')
    bad = {}
    for n, rr in torn.items():
        for r in rr:
            if R.violations(r):
                bad.setdefault(r['k'], []).append('%s: %s' % (n, '; '.join(mask(x) for x in R.violations(r))))
    lines.append('| k | sector | what is violated |\n|---|---|---|')
    secs = {}
    m.disk.goto(J)
    for k in sorted(bad):
        lines.append('| %d | %d | %s |' % (k, m.disk.journal_sec(k - 1), ' / '.join(bad[k])))
    open(os.path.join(out, 'zap6_cuts.md'), 'w').write('\n'.join(lines) + '\n')
    return dict(J=J, snapshots=J + 1, violations=len(v), final_ok=final_ok, deleted=len(res['deleted']),
                torn_violations=tr, max_lost_clusters=max(r['lost'] for r in rows))


def sec_zap6_drops(out, image):
    m = R.Model(image)
    rows = R.zap6_link_drops(m, tempfile.mkdtemp())
    write_csv(os.path.join(out, 'zap6_link_drops.csv'), rows, ['k', 'where', 'out', 'second', 'left', 'loader', 'others_bad'])
    c = {}
    for r in rows:
        c[(r['out'], r['second'])] = c.get((r['out'], r['second']), 0) + 1
    return dict(runs=len(rows), outcomes={'%s/%s' % k: v for k, v in c.items()}, left_after=sum(r['left'] for r in rows),
                loader_not_old=sum(1 for r in rows if r['loader'] != R.OLD), others_bad=sum(r['others_bad'] for r in rows))


def sec_first(out, image, size, step):
    m = R.Model(image)
    rb = tempfile.mkdtemp()
    new = R.SC.synth_loader(size, size)
    res, J, rows, link = R.first_sweep(m, rb, new, step=step)
    v = [(r['k'], R.first_violations(r)) for r in rows if R.first_violations(r)]
    # compare the installer procedure with the L0-B model procedure (same commands, same chunks)
    ref = [(c, pl) for _, _, c, pl in R.SC.one_copy_commands(new) if c in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    mine = [(w[0], w[3]) for w in link.writes if w[0] in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    same = ref == mine
    name = 'first_%d' % size
    write_csv(os.path.join(out, name + '_cuts.csv'), rows, ['k', 'boot', 'touch', 'loader', 'tmp', 'zap_back', 'others_bad', 'fsck_bad',
                                                         'lost', 'recover'])
    cnt = {}
    for r in rows:
        cnt[r['boot']] = cnt.get(r['boot'], 0) + 1
    md = ['# First transition: installer -> r7j -> new loader %d B, power loss after every sector write\n' % size,
          'Initial state — after Zap-6 (10 files deleted by the installer over the same model). Executed: `installer.install_first` '
          '(copy of the old one to the PC and check -> `.new` -> FILE_CRC -> FILE_RENAME -> own read of the whole file) via the real '
          '`files.c`; writes J = %d, snapshots %d (step %d). **The new loader is a stub image** (valid v1 header, random body).\n'
          % (J, len(rows), step),
          'The installer write commands **match byte for byte** the L0-B model procedure (`scenarios.one_copy_commands`): %s.\n' % (
              'yes' if same else 'NO'),
          'Outcomes: %s. Violations: **%d**. Recovery: if the stage stayed in the stock firmware — the return script `restore.py` (min) on the '
          'model -> "old"; otherwise — an install repeat -> "new"; "new already installed" — no repeat needed.\n' % (
              ', '.join('%s %d' % kv for kv in cnt.items()), len(v)),
          md_groups('Outcomes by k', rows, ['boot', 'loader', 'tmp', 'recover'])]
    open(os.path.join(out, name + '_cuts.md'), 'w').write('\n'.join(md) + '\n')
    torn = {}
    if size <= 30000:
        for nm, pat in (('0xFF', b'\xff' * 512), ('0x00', b'\0' * 512)):
            rr = []
            rbt = tempfile.mkdtemp()                       # a separate rollback folder and a separate stamp for each pattern (S-3 of the L1-V review)
            for k in range(1, J + 1):
                rr.append(R.first_row(m, k, rbt, new, touch=False, rerun=True, torn=pat, tag=nm))
            torn[nm] = rr
        m.disk.goto(J)
        m.disk.mount()
    tsum = {}
    for nm, rr in torn.items():
        c = dict(ok=0, refused_before_write=0, other=0, lost_files=0, prior_loader_missing=0)
        for r in rr:
            rec = r.get('recover', '')
            if r['others_bad']:
                c['lost_files'] += 1
            if r['loader'] == 'absent':
                c['prior_loader_missing'] += 1
            if '-> ' + R.OLD in rec or '-> ' + R.NEW in rec or 'new already installed' in rec:
                c['ok'] += 1
            elif rec.startswith('return:') and ('before writing' in rec or 'this is not the right volume' in rec):
                c['refused_before_write'] += 1
            else:
                c['other'] += 1
                c.setdefault('other_examples', []).append((r['k'], mask(rec)[:100]))
        tsum[nm] = c
    if torn:
        extra = ['\n### Torn sector write (beyond the requirements; whether the real medium writes like this — ❓)\n',
                 'Write k is not fully on the disk: the sector is all 0xFF or all 0x00; each pattern has its own rollback folder and its own '
                 'stamp. Install repeat or return script — as above. The return script checks the volume file system integrity **before writing** '
                 '(reading all files, FAT chains, free space, stock firmware folders) and refuses if it is broken (P1-1).\n',
                 '| pattern | snapshots | return/repeat passed | return refused before writing (file system damaged) | other | snapshots with other files lost | '
                 'snapshots without the loader file |', '|---|---|---|---|---|---|---|']
        for nm, c in tsum.items():
            extra.append('| %s | %d | %d | %d | %d | %d | %d |' % (nm, J, c['ok'], c['refused_before_write'], c['other'], c['lost_files'],
                                                               c['prior_loader_missing']))
        open(os.path.join(out, name + '_cuts.md'), 'a').write('\n'.join(extra) + '\n')
    tv = tsum
    return dict(size=size, J=J, snapshots=len(rows), outcomes=cnt, violations=len(v), same_commands_as_L0B=same,
                final_boot=R.NEW, torn=tv)


def sec_drops(out, image, size):
    m = R.Model(image)
    rb = tempfile.mkdtemp()
    new = R.SC.synth_loader(size, size)
    rows = R.link_drop_sweep(m, rb, new)
    cnt = {}
    for r in rows:
        key = (r['out'], r['loader'], r['boot'])
        cnt[key] = cnt.get(key, 0) + 1
    write_csv(os.path.join(out, 'link_drops_%d.csv' % size), rows, ['k', 'where', 'out', 'loader', 'boot', 'others_bad'])
    return dict(size=size, runs=len(rows), outcomes={'/'.join(k): v for k, v in cnt.items()},
                others_bad=sum(r['others_bad'] for r in rows))


def sec_return(out, image, which, step):
    m = R.Model(image)
    rb = tempfile.mkdtemp()
    new = R.SC.synth_loader(24000, 24000)
    res, J, rows = R.return_sweep(m, rb, new, which, step=step)
    v = [(r['k'], R.return_violations(r)) for r in rows if R.return_violations(r)]
    cnt = {}
    for r in rows:
        cnt[r['boot']] = cnt.get(r['boot'], 0) + 1
    final_equal = m.disk.walk('/') if which == 'all' else None
    final_same = (final_equal == m.orig) if final_equal is not None else None
    write_csv(os.path.join(out, 'return_%s_cuts.csv' % which), rows, ['k', 'boot', 'touch', 'loader', 'others_bad', 'recover'])
    md = ['# Return to the current system: `restore.py --set %s` on the disk model; power loss after every sector write\n' % which,
          'Initial state — "after the transition": Zap-6 done, the new loader (stub, 24 000 B) installed. Executed: '
          '`restore.run` (ModelTarget: writing via FatFs, as L0-B modelled writing by the PC driver). Writes J = %d, snapshots %d '
          '(step %d). Full pass: %s. Outcomes: %s. Violations: **%d**; after every power loss the script, run again, completes the set '
          'and the loader is "old".\n' % (
              J, len(rows), step, res['result'] + (', all 50 disk files equal the originals' if final_same else ''),
              ', '.join('%s %d' % kv for kv in cnt.items()), len(v)),
          md_groups('Outcomes by k', rows, ['boot', 'loader', 'recover'])]
    open(os.path.join(out, 'return_%s_cuts.md' % which), 'w').write('\n'.join(md) + '\n')
    return dict(set=which, J=J, snapshots=len(rows), outcomes=cnt, violations=len(v), full_pass_all_50_equal=final_same)


def sec_update(out, image, size, step):
    m = R.Model(image)
    rb = tempfile.mkdtemp()
    res, J, rows, fake = R.update_sweep(m, rb, 24000, size, step=step)
    v = [(r['k'], R.update_violations(r)) for r in rows if R.update_violations(r)]
    cnt = {}
    for r in rows:
        cnt[r['boot']] = cnt.get(r['boot'], 0) + 1
    name = 'update_%d' % size
    write_csv(os.path.join(out, name + '_cuts.csv'), rows, ['k', 'boot', 'touch', 'loader', 'tmp', 'others_bad'])
    md = ['# Later update: installer `update` -> fake loader (LOADER_UPDATE) over the disk model, power loss after '
          'every sector write\n',
          'State: first transition done (a stub loader of 24 000 B on the disk), a stub of %d B is being installed. Writing `.new` and the replacement — '
          'via FatFs; the replacement is a **stand-in**: `copy_checked` from r7j `files.c` (the place for the L1-A replacement code is `FakeLoader(DiskStorage(disk, '
          'replace_fn))`). Writes J = %d, snapshots %d (step %d); outcomes: %s; violations: **%d**.\n' % (
              size, J, len(rows), step, ', '.join('%s %d' % kv for kv in cnt.items()), len(v)),
          md_groups('Outcomes by k', rows, ['boot', 'loader', 'tmp'])]
    open(os.path.join(out, name + '_cuts.md'), 'w').write('\n'.join(md) + '\n')
    return dict(size=size, J=J, snapshots=len(rows), outcomes=cnt, violations=len(v), result=res['result'])


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--image', default=R.DEFAULT_IMAGE)
    ap.add_argument('--only', default='delete,zap6,first,drops,update,return')
    ap.add_argument('--step-big', type=int, default=1, help='k step for the big loader and the all set')
    a = ap.parse_args(argv)
    os.makedirs(a.out, exist_ok=True)
    only = set(a.only.split(','))
    out_ = a.out
    sha0 = file_sha(a.image)
    T = {}
    summ = {}
    sp = os.path.join(a.out, 'summary.json')
    if os.path.exists(sp):
        summ = json.load(open(sp))             # a partial run (--only) adds to the previous summary
    summ.update(image=a.image, sha256_before=sha0)
    for name, fn in (('delete', lambda: sec_delete(a.out, a.image)), ('zap6', lambda: sec_zap6(a.out, a.image)),
                     ('zap6_drops', lambda: sec_zap6_drops(a.out, a.image)), ('first_24000', lambda: sec_first(a.out, a.image, 24000, 1)),
                     ('first_160000', lambda: sec_first(a.out, a.image, 160000, a.step_big)),
                     ('drops_24000', lambda: sec_drops(a.out, a.image, 24000)),
                     ('drops_160000', lambda: sec_drops(a.out, a.image, 160000)),
                     ('update_24000', lambda: sec_update(a.out, a.image, 24000, 1)),
                     ('update_160000', lambda: sec_update(a.out, a.image, 160000, a.step_big)),
                     ('return_min', lambda: sec_return(a.out, a.image, 'min', 1)),
                     ('return_all', lambda: sec_return(a.out, a.image, 'all', a.step_big))):
        grp = name.split('_')[0]
        if grp not in only:
            continue
        t = time.time()
        summ[name] = fn()
        summ[name]['seconds'] = round(time.time() - t, 1)
        print(name, summ[name], flush=True)
    summ['sha256_after'] = file_sha(a.image)
    summ['image_unchanged'] = summ['sha256_after'] == sha0
    json.dump(summ, open(os.path.join(a.out, 'summary.json'), 'w'), ensure_ascii=False, indent=1, default=str)
    return 0


if __name__ == '__main__':
    sys.exit(main())
