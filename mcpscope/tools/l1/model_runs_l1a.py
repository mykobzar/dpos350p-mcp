"""L1-V, part 2: update via LOADER_UPDATE on the L0-B disk model with the REAL L1-A code (`LdrDisk`, `replace()`).

Initial state: the real disk image -> Zap-6 and the first transition by the installer via r7j (on the L0-B `fsmodel.Disk`, r7j code) ->
the disk image is moved into `LdrDisk` (the new L1-A loader code over the same sectors). The image is read into memory, the image file is not changed.
"""
import os
import tempfile

from mcpscope.tools.l1 import installer as I
from mcpscope.tools.l1 import ldr_link as LK
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l1 import model_runs as R

S0, SC = R.S0, R.SC
OLD, NEW = R.OLD, R.NEW
REAL_IMAGE = os.path.join(LK.L1A, 'mcpscope', 'ref', 'l1', 'a', 'DPOSMCP.BIN')
REAL_SHA256 = os.environ.get('L1A_SHA256') or '27effe5317b8574ec566d33ade0fc1891990e06a0411340e01fa0ac12d9185ef'
LDR_BUILD = os.path.expanduser(os.environ.get('L1A_BUILD') or '~/dpos-data/scratch/mcpscope/L1/c-build-l1a-448ec25')


def real_image():
    d = open(REAL_IMAGE, 'rb').read()
    assert M.sha256(d) == REAL_SHA256, 'L1-A image is not 27effe53...85ef'
    return d


def after_first_transition(rb, new1, scratch_img):
    """r7j model: Zap-6 and the first transition (new1). -> (r7j Model; the disk image after the transition is written to scratch_img)."""
    m = R.Model()
    R.transition(m, rb, new1)
    d = m.disk
    with open(scratch_img, 'wb') as f:
        f.write(d.raw(0, d.sectors()))
    return m


class LdrModel:
    """Disk with the L1-A code: orig — the files of the original image (as in Model)."""

    def __init__(self, img, orig):
        self.disk = LK.LM.LdrDisk(LDR_BUILD)
        self.disk.load_image(img)
        assert self.disk.mount() == 0
        self.orig = orig

    def others_bad(self):
        bad = []
        for p, data in self.orig.items():
            if p in M.ZAP6 or p == M.LOADER:
                continue
            r, got, size = self.disk.get(p)
            if r or got != data:
                bad.append(p)
        return bad


def link_for(lm, new1, new2, **kw):
    return LK.LdrLink(lm.disk, known={OLD: new1, NEW: new2}, **kw)


def ctx_for(link, rb, stamp):
    return I.Ctx(link, rb, log=lambda *_: None, sleep=link.sleep, now=link.now_s, stamp=stamp)


# ---------------------------------------------------------------- A. full path through the real L1-A code: power loss after every write
def update_journal(lm, rb, new1, new2, operator=None, stamp='u'):
    d = lm.disk
    d.mount()
    link = link_for(lm, new1, new2, operator=operator)
    ctx = ctx_for(link, rb, stamp)
    d.journal_start()
    try:
        res = I.update(ctx, new2, reboot=False)
    finally:
        d.journal_stop()
    return res, d.journal_len(), link


def snapshot_row(lm, k, rb, new1, new2, touch=False, rerun=True):
    from mcpscope.tools.l1 import restore as RS
    d = lm.disk
    known = {OLD: new1, NEW: new2, 'r7j': lm.orig[M.LOADER]}
    d.goto(k)
    d.mount()
    boot, _ = S0.boot(d, known)
    t = S0.boot(d, known, touch=True)[0] if touch else '—'
    row = dict(k=k, boot=boot, touch=t, loader=R.file_state(d, M.LOADER, known), tmp=R.file_state(d, M.LOADER_NEW, known),
               others_bad=lm.others_bad())
    if rerun:
        d.scratch_begin()
        try:
            d.mount()
            if boot == S0.STOCK:
                try:
                    RS.run(RS.ModelTarget(d), 8, 'min', apply=True, log=lambda *_: None, confirm=lambda i: RS.CONFIRM)
                except (RS.Refuse, RS.Stop) as e:
                    row['recover'] = 'NOT RECOVERED: return: %s' % e
                    return row
                d.mount()
                res = S0.boot(d, known)[0]
                row['recover'] = 'return script -> %s' % res if res == 'r7j' else 'NOT RECOVERED: return script -> %s' % res
            elif boot == NEW:
                row['recover'] = 'new already installed' if row['loader'] == NEW else 'NOT RECOVERED: new, but the file is %s' % row['loader']
            else:
                link = link_for(lm, new1, new2)
                try:
                    I.update(ctx_for(link, rb, 'x%d' % k), new2, reboot=False)
                except (I.Refused, I.Failed, I.Declined) as e:
                    row['recover'] = 'NOT RECOVERED: repeat: %s' % str(e)[:80]
                    return row
                d.mount()
                res = S0.boot(d, known)[0]
                row['recover'] = 'update repeat -> %s' % res if res == NEW else 'NOT RECOVERED: repeat -> %s' % res
        finally:
            d.scratch_rollback()
            d.mount()
    return row


def violations(row):
    v = []
    if row['boot'] not in (OLD, NEW, S0.STOCK):
        v.append('boot=%s' % row['boot'])
    if row['touch'] not in ('—', S0.STOCK):
        v.append('touch=%s' % row['touch'])
    if row['others_bad']:
        v.append('others=%d' % len(row['others_bad']))
    if 'NOT RECOVERED' in row.get('recover', ''):
        v.append(row['recover'])
    return v


def power_sweep(lm, rb, new1, new2, step=1, touch_every=25):
    res, J, link = update_journal(lm, rb, new1, new2)
    ks = sorted(set(range(0, J + 1, step)) | {0, J})
    rows = [snapshot_row(lm, k, rb, new1, new2, touch=(k % touch_every == 0 or k in (0, J))) for k in ks]
    lm.disk.goto(J)
    lm.disk.mount()
    return res, J, rows, link


# ---------------------------------------------------------------- B. link drop at every request
def link_drop_sweep(lm, rb, new1, new2):
    d = lm.disk
    d.mount()
    rows = []
    probe_n = None
    k = 1
    while True:
        for where in ('before', 'after'):
            d.scratch_begin()
            d.mount()
            try:
                link = link_for(lm, new1, new2, drops=[(k, where)])
                out = 'ok'
                try:
                    I.update(ctx_for(link, rb, 'd%d%s' % (k, where)), new2, reboot=False)
                except I.Refused:
                    out = 'refused'
                except I.Failed:
                    out = 'failed'
                except I.Declined:
                    out = 'declined'
                d.mount()
                rows.append(dict(k=k, where=where, out=out, loader=R.file_state(d, M.LOADER, {OLD: new1, NEW: new2}),
                                 tmp=R.file_state(d, M.LOADER_NEW, {OLD: new1, NEW: new2}),
                                 reached=link.n >= k, others_bad=len(lm.others_bad())))
            finally:
                d.scratch_rollback()
                d.mount()
        if not rows[-1]['reached'] and not rows[-2]['reached']:
            break
        k += 1
    return [r for r in rows if r['reached']]


# ---------------------------------------------------------------- C. operator and condition scenarios with the real code
def scenario(lm, rb, new1, new2, name, operator=None, battery=8, pre=None, **kw):
    """One scenario in the scratch layer. -> dict(installer outcome, file, temporary file, others, reboots)."""
    d = lm.disk
    d.scratch_begin()
    d.mount()
    try:
        link = link_for(lm, new1, new2, operator=operator, battery=battery, **kw)
        if pre:
            pre(d, link)
        out = 'ok'
        msg = ''
        try:
            I.update(ctx_for(link, rb, 's' + name), new2, reboot=False)
        except (I.Refused, I.Failed, I.Declined) as e:
            out, msg = type(e).__name__, str(e)[:100]
        d.mount()
        known = {OLD: new1, NEW: new2}
        return dict(name=name, out=out, msg=msg, loader=R.file_state(d, M.LOADER, known), tmp=R.file_state(d, M.LOADER_NEW, known),
                    others_bad=len(lm.others_bad()), reboots=sum(1 for c in link.cmds if c[0] == L.REBOOT))
    finally:
        d.scratch_rollback()
        d.mount()


# ---------------------------------------------------------------- D. the L1-V fake loader with the REAL L1-A replace() (instead of the copy_checked stand-in)
def fake_real_replace_journal(lm, rb, new1, new2):
    from mcpscope.tools.l1 import fake_loader as FK
    d = lm.disk
    d.mount()
    clock = FK.Clock()
    fake = FK.FakeLoader(FK.DiskStorage(d, lambda disk, tmp, dst: disk.replace()[0] == 0), clock, FK.Operator('confirm'),
                         version='1.0.0-mid')
    ctx = I.Ctx(fake, rb, log=lambda *_: None, sleep=clock.sleep, now=clock, stamp='fr')
    d.journal_start()
    try:
        res = I.update(ctx, new2, reboot=False)
    finally:
        d.journal_stop()
    return res, d.journal_len(), fake


def fake_real_replace_sweep(lm, rb, new1, new2, step=1, touch_every=25):
    res, J, fake = fake_real_replace_journal(lm, rb, new1, new2)
    ks = sorted(set(range(0, J + 1, step)) | {0, J})
    rows = [snapshot_row(lm, k, rb, new1, new2, touch=(k % touch_every == 0 or k in (0, J))) for k in ks]
    lm.disk.goto(J)
    lm.disk.mount()
    return res, J, rows, fake
