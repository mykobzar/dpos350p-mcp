#!/usr/bin/env python3
"""L1-V, part 2: the real image and code of the new L1-A loader on the disk model; tables — mcpscope/ref/l1/c/l1a_*.

  python3 mcpscope/tools/l1/run_l1c2.py --out mcpscope/ref/l1/c [--step-big N]
"""
import argparse
import json
import os
import sys
import tempfile
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import ldr_link as LK  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1 import model_runs as R  # noqa: E402
from mcpscope.tools.l1 import model_runs_l1a as X  # noqa: E402
from mcpscope.tools.l1.run_l1c import md_groups, write_csv, mask  # noqa: E402

IMG = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/L1/c-img/after_first.img')


def cnt(rows, key='boot'):
    c = {}
    for r in rows:
        c[r[key]] = c.get(r[key], 0) + 1
    return c


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--step-big', type=int, default=1)
    ap.add_argument('--tag', default='', help='file name prefix (another L1-A build)')
    a = ap.parse_args(argv)
    pre = 'l1a' + a.tag
    os.makedirs(a.out, exist_ok=True)
    os.makedirs(os.path.dirname(IMG), exist_ok=True)
    rb = tempfile.mkdtemp()
    real = X.real_image()
    summ = {'image_l1a_sha256': M.sha256(real)}
    T = time.time()

    # 3. the real L1-A image: first transition via r7j
    m = R.Model()
    res, J, rows, link = R.first_sweep(m, rb, real, step=1)
    v = [(r['k'], R.first_violations(r)) for r in rows if R.first_violations(r)]
    ref = [(c, pl) for _, _, c, pl in R.SC.one_copy_commands(real) if c in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    same = ref == [(w[0], w[3]) for w in link.writes if w[0] in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    write_csv(os.path.join(a.out, pre + '_first_cuts.csv'), rows, ['k', 'boot', 'touch', 'loader', 'tmp', 'zap_back', 'others_bad', 'fsck_bad',
                                                              'lost', 'recover'])
    open(os.path.join(a.out, pre + '_first_cuts.md'), 'w').write('\n'.join([
        '# First transition with the real L1-A image (`DPOSMCP.BIN`, %d B, sha256 `%s`) by the installer via r7j; power loss after every write\n' % (
            len(real), M.sha256(real)),
        'After Zap-6; the real r7j `files.c`; writes J = %d, snapshots %d. Outcomes: %s. Violations: **%d**. Write commands match the '
        'L0-B procedure: %s.\n' % (J, len(rows), cnt(rows), len(v), 'yes' if same else 'NO'),
        md_groups('Outcomes by k', rows, ['boot', 'loader', 'tmp', 'recover'])]) + '\n')
    summ['first_real'] = dict(J=J, snapshots=len(rows), outcomes=cnt(rows), violations=len(v), same_commands_as_L0B=same)
    m2 = R.Model()
    drops = R.link_drop_sweep(m2, rb, real)
    summ['first_real_drops'] = dict(runs=len(drops), outcomes=cnt(drops, 'out'), others_bad=sum(r['others_bad'] for r in drops))
    m3 = R.Model()
    R.prepare_after_zap6(m3, rb)
    m3.disk.mount()
    lk = m3.link(real)
    r3 = R.I.install_first(m3.ctx(lk, rb, stamp='full'), real, reboot=True)
    summ['first_real_reboot'] = dict(result=r3['result'], after=r3['after'], stage0=lk.outcome)

    # disk image after the first transition (the real L1-A loader on the disk) -> model with the L1-A code
    m = X.after_first_transition(rb, real, IMG)
    assert m.disk.get(M.LOADER)[1] == real

    for size, step in ((24000, 1), (160000, a.step_big)):
        new2 = LK.LM.make_image(size, version=0x02000001, build='mcpscope-ldr1b', seed=5)
        # A. the whole real L1-A code
        lm = X.LdrModel(IMG, m.orig)
        rb = tempfile.mkdtemp()
        res, J, rows, link = X.power_sweep(lm, rb, real, new2, step=step)
        v = [(r['k'], X.violations(r)) for r in rows if X.violations(r)]
        write_csv(os.path.join(a.out, pre + '_update_%d_cuts.csv' % size), rows,
                  ['k', 'boot', 'touch', 'loader', 'tmp', 'others_bad', 'recover'])
        open(os.path.join(a.out, pre + '_update_%d_cuts.md' % size), 'w').write('\n'.join([
            '# Update via LOADER_UPDATE: the real L1-A code (`LdrDisk`), installer `update`; new image %d B; power loss after every '
            'sector write\n' % size,
            'Start: the real disk image, Zap-6 and the first transition with the real L1-A image (r7j). Writes J = %d, snapshots %d (step %d). '
            'Outcomes: %s. Violations: **%d**. Recovery: stage in the stock firmware -> script `restore.py` (min) -> r7j; otherwise an update '
            'repeat -> new.\n' % (J, len(rows), step, cnt(rows), len(v)),
            md_groups('Outcomes by k', rows, ['boot', 'loader', 'tmp', 'recover'])]) + '\n')
        summ['update_%d' % size] = dict(J=J, snapshots=len(rows), outcomes=cnt(rows), violations=len(v), result=res['result'])
        # D. the L1-V fake loader with the real L1-A replace()
        lm = X.LdrModel(IMG, m.orig)
        rb = tempfile.mkdtemp()
        res, J, rows, fake = X.fake_real_replace_sweep(lm, rb, real, new2, step=step)
        v = [(r['k'], X.violations(r)) for r in rows if X.violations(r)]
        write_csv(os.path.join(a.out, pre + '_fakereplace_%d_cuts.csv' % size), rows,
                  ['k', 'boot', 'touch', 'loader', 'tmp', 'others_bad', 'recover'])
        summ['fakereplace_%d' % size] = dict(J=J, snapshots=len(rows), outcomes=cnt(rows), violations=len(v))
        # B. link drop at every request
        lm = X.LdrModel(IMG, m.orig)
        rb = tempfile.mkdtemp()
        dr = X.link_drop_sweep(lm, rb, real, new2)
        write_csv(os.path.join(a.out, pre + '_link_drops_%d.csv' % size), dr, ['k', 'where', 'out', 'loader', 'tmp', 'others_bad'])
        summ['drops_%d' % size] = dict(runs=len(dr), outcomes={'/'.join((r['out'], r['loader'], r['tmp'])): 0 for r in dr},
                                       others_bad=sum(r['others_bad'] for r in dr))
        for key in list(summ['drops_%d' % size]['outcomes']):
            summ['drops_%d' % size]['outcomes'][key] = sum(1 for r in dr if '/'.join((r['out'], r['loader'], r['tmp'])) == key)

    # C. operator and condition scenarios
    new2 = LK.LM.make_image(24000, version=0x02000001, build='mcpscope-ldr1b', seed=5)
    sc = []
    lm = X.LdrModel(IMG, m.orig)
    rb = tempfile.mkdtemp()
    for name, op, b, kw in (('confirmed', None, 8, {}), ('cancel', LK.Operator('cancel'), 8, {}), ('silence', LK.Operator('none'), 8, {}),
                            ('touch 1.5 s', LK.Operator('confirm', 1.2, 1.5), 8, {}), ('battery 3 before request', None, 3, {}),
                            ('battery dropped to 3 during question', None, 8, dict(batt_at_ask=3)),
                            ('image without descriptor', None, 8, {}), ('r7j image (rollback)', None, 8, {})):
        img = new2
        if name == 'image without descriptor':
            img = LK.LM.make_image(24000, desc=False, seed=6)
        if name == 'r7j image (rollback)':
            img = m.orig[M.LOADER]
        sc.append(X.scenario(lm, rb, real, img, name, op, b, **kw))
    lines = ['# Installer scenarios against the real L1-A code on the model\n', '| scenario | installer outcome | loader file | `.new` | other files | REBOOT |',
             '|---|---|---|---|---|---|']
    for s in sc:
        lines.append('| %s | %s %s | %s | %s | %s | %d |' % (s['name'], s['out'], mask(s['msg'])[:70], s['loader'], s['tmp'],
                                                         'intact' if not s['others_bad'] else 'CORRUPTED', s['reboots']))
    open(os.path.join(a.out, pre + '_scenarios.md'), 'w').write('\n'.join(lines) + '\n')
    summ['scenarios'] = sc
    summ['seconds'] = round(time.time() - T, 1)
    json.dump(summ, open(os.path.join(a.out, 'summary_' + pre + '.json'), 'w'), ensure_ascii=False, indent=1, default=str)
    print(json.dumps(summ, ensure_ascii=False, default=str)[:3000])
    return 0


if __name__ == '__main__':
    sys.exit(main())
