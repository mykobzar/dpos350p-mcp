"""L1-V: runs on the L0-B disk model (the real r7j `files.c` code, FatFs R0.13c, the real initial stage from the .iso).

The disk image is read into memory (`fsmodel.Disk.load_image`); the image file is not opened for writing and is not copied.
The model is a simulation in the sense of the project rules, with the L0-B caveats: the FatFs write order is 🟡, the medium's behaviour on
power loss is ❓.
"""
import os
import sys

from mcpscope.tools.l1 import installer as I
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l1.r7j_link import R7jLink, F, S0

DEFAULT_IMAGE = os.path.join(M.L0_COPY, 'disk.img')
BUILD = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/L1/c-build')
sys.path.insert(0, os.path.join(M.ROOT, 'mcpscope', 'tools', 'l0'))
import scenarios as SC  # noqa: E402

OLD, NEW = 'old', 'new'               # names of the known loader images in `known` (what S0.boot and file_state return)


def file_state(disk, path, known):
    """State of a file on the model disk: 'absent', 'FR error N', 'empty', the name of a known image from `known`,
    'truncated NAME n/N' (a prefix of a known image) or 'other N B'. Same logic as `scenarios.file_state` of L0-B."""
    r, data, size = disk.get(path)
    if r == F.FR_NO_FILE:
        return 'absent'
    if r:
        return 'FR error %d' % r
    if size == 0:
        return 'empty'
    for name, f in known.items():
        if data == f:
            return name
    for name, f in known.items():
        if len(data) < len(f) and f.startswith(data):
            return 'truncated %s %d/%d' % (name, len(data), len(f))
    return 'other %d B' % len(data)


class Model:
    """The disk (by default the real image) and an "as it was" copy of all files."""

    def __init__(self, image=DEFAULT_IMAGE, build=BUILD):
        self.disk = F.Disk(build)
        self.disk.load_image(image)
        assert self.disk.mount() == 0
        self.orig = self.disk.walk('/')
        self.old = self.orig[M.LOADER]
        assert M.sha256(self.old) == M.R7J_SHA256

    def link(self, new=None, battery=8, **kw):
        known = {OLD: self.old}
        if new is not None:
            known[NEW] = new
        return R7jLink(self.disk, known, battery, **kw)

    def ctx(self, link, rb, stamp='m', log=lambda *_: None):
        return I.Ctx(link, rb, log=log, sleep=lambda dt: None, stamp=stamp)

    # ---- state
    def deleted_state(self):
        """{Zap-6 path: 'present'|'absent'|'other'}."""
        out = {}
        for p in M.ZAP6:
            r, d, size = self.disk.get(p)
            out[p] = 'absent' if r == F.FR_NO_FILE else ('present' if r == 0 and d == self.orig[p] else 'other')
        return out

    def others_bad(self):
        """Files outside Zap-6 that are not readable or differ from the originals."""
        bad = []
        for p, data in self.orig.items():
            if p in M.ZAP6:
                continue
            r, got, size = self.disk.get(p)
            if r or got != data:
                bad.append(p)
        return bad


# ---------------------------------------------------------------- Zap-6: deleting 10 files and power loss
def zap6_journal(m, rb):
    """Run install.zap6 over the model (the real files.c) with a sector write journal. -> (result, number of writes)."""
    d = m.disk
    d.mount()
    link = m.link()
    d.journal_start()
    res = I.zap6(m.ctx(link, rb))
    d.journal_stop()
    return res, d.journal_len(), link


def snapshot_row(m, k, rb, rerun=True, torn=None):
    """Power-loss snapshot after k writes (or a "torn" write k). -> dict of the outcome and violations."""
    d = m.disk
    if torn is None:
        d.goto(k)
    else:
        d.torn(k, torn)
    d.mount()
    boot, _ = S0.boot(d, {OLD: m.old})
    touch, _ = S0.boot(d, {OLD: m.old}, touch=True)
    st = m.deleted_state()
    row = dict(k=k, boot=boot, touch=touch, loader=file_state(d, M.LOADER, {OLD: m.old}),
               present=sum(v == 'present' for v in st.values()), absent=sum(v == 'absent' for v in st.values()),
               other=sum(v == 'other' for v in st.values()), others_bad=m.others_bad())
    fs = F.fsck(d)
    row.update(fsck_bad=len(fs['bad_chain']) + fs['crosslinked'] + len(fs['size_mismatch']), lost=fs['lost'])
    if rerun:
        row['rerun'] = rerun_result(m, rb)
    return row


def rerun_result(m, rb):
    """From this disk state the Zap-6 installer is started again (as after a drop); the scratch layer is rolled back. -> string."""
    d = m.disk
    d.scratch_begin()
    try:
        d.mount()
        try:
            I.zap6(m.ctx(m.link(), rb, stamp='r'))
        except (I.Refused, I.Failed) as e:
            return 'refused: %s' % str(e)[:80]
        left = [p for p, v in m.deleted_state().items() if v != 'absent']
        return 'ok' if not left and not m.others_bad() else 'did not finish: %s %s' % (left, m.others_bad())
    finally:
        d.scratch_rollback()
        d.mount()


def violations(row, torn=False):
    """What counts as a violation (loader spec, L0-B): an invalid image started, a touch did not leave the stock firmware, other files corrupted,
    a Zap-6 file is "other", the loader is not the old one, the file system is broken (not counting leaked clusters), a repeat did not finish."""
    v = []
    if row['boot'] != OLD:
        v.append('boot=%s' % row['boot'])
    if row['touch'] != S0.STOCK:
        v.append('touch=%s' % row['touch'])
    if row['loader'] != OLD:
        v.append('loader=%s' % row['loader'])
    if row['other']:
        v.append('other=%d' % row['other'])
    if row['others_bad']:
        v.append('others=%d' % len(row['others_bad']))
    if row['fsck_bad']:
        v.append('fsck=%d' % row['fsck_bad'])
    if row.get('rerun', 'ok') != 'ok':
        v.append('repeat: %s' % row['rerun'])
    return v


def zap6_sweep(m, rb, ks=None, rerun=True):
    res, J, link = zap6_journal(m, rb)
    rows = [snapshot_row(m, k, rb, rerun) for k in (ks if ks is not None else range(J + 1))]
    m.disk.goto(J)
    m.disk.mount()
    return res, J, rows


# ---------------------------------------------------------------- link drop: a wrapper over any link
class FlakyLink(L.Link):
    """Link drop at request number k: 'before' — the command did not arrive, 'after' — executed, the reply is lost."""

    def __init__(self, inner, k, where):
        self.inner, self.k, self.where, self.n, self.down = inner, k, where, 0, False

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        self.n += 1
        if self.n == self.k and self.where == 'before':
            self.down = True
            raise L.LinkLost('link dropped before execution')
        out = self.inner.request(cmd, payload, timeout)
        if self.n == self.k and self.where == 'after':
            self.down = True
            raise L.LinkLost('link dropped after execution')
        return out

    def reconnect(self, wait_s=30.0):
        self.inner.reconnect(wait_s)
        self.down = False


# ---------------------------------------------------------------- first transition: after Zap-6 the new loader is installed
def prepare_after_zap6(m, rb):
    """The disk after deleting Zap-6 (over the same model, no journal). -> zap6 result."""
    m.disk.mount()
    return I.zap6(m.ctx(m.link(), rb, stamp='z'))


def first_journal(m, rb, new):
    m.disk.mount()
    link = m.link(new)
    m.disk.journal_start()
    res = I.install_first(m.ctx(link, rb, stamp='f'), new, reboot=False)
    m.disk.journal_stop()
    return res, m.disk.journal_len(), link


def first_row(m, k, rb, new, touch=True, rerun=True, torn=None, tag=''):
    from mcpscope.tools.l1 import restore as RS
    d = m.disk
    known = {OLD: m.old, NEW: new}
    if torn is None:
        d.goto(k)
    else:
        d.torn(k, torn)
    d.mount()
    boot, _ = S0.boot(d, known)
    t = S0.boot(d, known, touch=True)[0] if touch else '—'
    st = m.deleted_state()
    row = dict(k=k, boot=boot, touch=t, loader=file_state(d, M.LOADER, known), tmp=file_state(d, M.LOADER_NEW, known),
               zap_back=sum(v != 'absent' for v in st.values()), others_bad=[p for p in m.others_bad() if p != M.LOADER])
    fs = F.fsck(d)
    row.update(fsck_bad=len(fs['bad_chain']) + fs['crosslinked'] + len(fs['size_mismatch']), lost=fs['lost'])
    if rerun:
        d.scratch_begin()
        try:
            d.mount()
            if boot == S0.STOCK:                 # return: "USB connect" and the return script (FatFs write model)
                how = 'return script'
                try:
                    RS.run(RS.ModelTarget(d), 8, 'min', apply=True, log=lambda *_: None, confirm=lambda i: RS.CONFIRM)
                except (RS.Refuse, RS.Stop) as e:
                    row['recover'] = 'return: %s' % e
                    return row
                d.mount()
                res = S0.boot(d, known)[0]
                ok = res == OLD and file_state(d, M.LOADER, known) == OLD
            elif boot == NEW:
                how = 'new already installed'
                res = boot
                ok = file_state(d, M.LOADER, known) == NEW
            else:
                how = 'install repeat'
                try:
                    I.install_first(m.ctx(m.link(new), rb, stamp='x%d%s%s' % (k, 't' if torn is not None else '', tag)), new, reboot=False)
                except (I.Refused, I.Failed) as e:
                    row['recover'] = 'repeat: %s' % str(e)[:80]
                    return row
                d.mount()
                res = S0.boot(d, known)[0]
                ok = res == NEW
            row['recover'] = '%s -> %s' % (how, res) if ok else 'NOT RECOVERED: %s -> %s' % (how, res)
        finally:
            d.scratch_rollback()
            d.mount()
    return row


def first_violations(row):
    v = []
    if row['boot'] not in (OLD, NEW, S0.STOCK):
        v.append('boot=%s' % row['boot'])
    if row['touch'] not in ('—', S0.STOCK):
        v.append('touch=%s' % row['touch'])
    if row['loader'] not in (OLD, 'empty', NEW):
        v.append('loader=%s' % row['loader'])
    if row['zap_back']:
        v.append('Zap-6 files came back=%d' % row['zap_back'])
    if row['others_bad']:
        v.append('others=%d' % len(row['others_bad']))
    rec = row.get('recover', '')
    if 'NOT RECOVERED' in rec or rec.startswith('repeat:') or rec.startswith('return:'):
        v.append(rec)
    return v


def first_sweep(m, rb, new, step=1, touch_every=25):
    prepare_after_zap6(m, rb)
    res, J, link = first_journal(m, rb, new)
    ks = sorted(set(range(0, J + 1, step)) | {0, J})
    rows = [first_row(m, k, rb, new, touch=(k % touch_every == 0 or k in (0, J))) for k in ks]
    m.disk.goto(J)
    m.disk.mount()
    return res, J, rows, link


def link_drop_sweep(m, rb, new):
    """A link drop at every request of the first-transition procedure: each time a full installer pass over a copy of the disk
    (scratch layer). Outcome of each: the installer finished, or refused/failed; the file is the old or the new one; REBOOT not before the check."""
    d = m.disk
    prepare_after_zap6(m, rb)
    d.mount()
    probe = m.link(new)
    d.scratch_begin()
    try:
        I.install_first(m.ctx(probe, rb, stamp='p0'), new, reboot=False)
    finally:
        d.scratch_rollback()
        d.mount()
    total = len(probe.cmds)   # number of commands that change or read the disk; there are more GET_INFO/BATTERY requests — take a margin
    d.mount()
    rows = []
    for k in range(1, total + 40):
        for where in ('before', 'after'):
            d.scratch_begin()
            d.mount()
            try:
                inner = m.link(new)
                fl = FlakyLink(inner, k, where)
                out = 'ok'
                try:
                    I.install_first(m.ctx(fl, rb, stamp='d%d%s' % (k, where)), new, reboot=False)
                except I.Refused:
                    out = 'refused'
                except I.Failed:
                    out = 'failed'
                d.mount()
                st = file_state(d, M.LOADER, {OLD: m.old, NEW: new})
                rows.append(dict(k=k, where=where, out=out, loader=st, boot=S0.boot(d, {OLD: m.old, NEW: new})[0],
                                 others_bad=len([p for p in m.others_bad() if p != M.LOADER])))
            finally:
                d.scratch_rollback()
                d.mount()
    return rows


# ---------------------------------------------------------------- return to the current system (the restore.py script on the model)
def transition(m, rb, new):
    """The disk "after the transition": Zap-6 done, the new loader installed (both by the installer via the real r7j files.c)."""
    prepare_after_zap6(m, rb)
    m.disk.mount()
    I.install_first(m.ctx(m.link(new), rb, stamp='t'), new, reboot=False)
    m.disk.mount()


def return_journal(m, which='min', battery=8):
    from mcpscope.tools.l1 import restore as RS
    d = m.disk
    d.mount()
    d.journal_start()
    log = []
    res = RS.run(RS.ModelTarget(d), battery, which, apply=True, log=log.append, confirm=lambda i: RS.CONFIRM)
    d.journal_stop()
    return res, d.journal_len(), log


def expected_after_return(m, which):
    """{path: data}, what the files must be after a full return (per the set contents)."""
    from mcpscope.tools.l1 import restore as RS
    return {p: m.orig[p] for p, _ in RS.plan(which)}


def return_row(m, k, which, new, touch=False, rerun=True):
    from mcpscope.tools.l1 import restore as RS
    d = m.disk
    known = {OLD: m.old, NEW: new}
    d.goto(k)
    d.mount()
    boot, _ = S0.boot(d, known)
    t = S0.boot(d, known, touch=True)[0] if touch else '—'
    exp = expected_after_return(m, which)
    plan_paths = set(exp)
    row = dict(k=k, boot=boot, touch=t, loader=file_state(d, M.LOADER, known),
               others_bad=[p for p in m.others_bad() if p not in plan_paths and p not in M.ZAP6 and p != M.LOADER])
    if rerun:
        d.scratch_begin()
        try:
            d.mount()
            try:
                RS.run(RS.ModelTarget(d), 8, which, apply=True, log=lambda *_: None, confirm=lambda i: RS.CONFIRM)
            except (RS.Refuse, RS.Stop) as e:
                row['recover'] = 'NOT RECOVERED: %s' % str(e)[:80]
                return row
            d.mount()
            res = S0.boot(d, known)[0]
            bad = [p for p, data in exp.items() if d.get(p)[:2] != (0, data)]
            row['recover'] = 'script once more -> %s' % res
            if res != OLD or bad:
                row['recover'] = 'NOT RECOVERED: %s, not equal %s' % (res, bad)
        finally:
            d.scratch_rollback()
            d.mount()
    return row


def return_violations(row):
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


def return_sweep(m, rb, new, which='min', step=1, touch_every=50):
    transition(m, rb, new)
    res, J, log = return_journal(m, which)
    ks = sorted(set(range(0, J + 1, step)) | {0, J})
    rows = [return_row(m, k, which, new, touch=(k % touch_every == 0 or k in (0, J))) for k in ks]
    m.disk.goto(J)
    m.disk.mount()
    return res, J, rows


# ---------------------------------------------------------------- what FILE_DELETE of the real files.c deletes on this image
def delete_matrix(m):
    """For EVERY file and every folder of the image (and a few "dangerous" names): the FILE_DELETE command of the real files.c on a copy (scratch
    layer, rollback) — allowed and deleted / refused. -> [(path, status, text, deleted or not)]. Expectation: exactly the 10 Zap-6 paths are deleted."""
    d = m.disk
    paths = sorted(m.orig)
    dirs = set()
    for p in paths:
        parts = p.split('/')[1:-1]
        for i in range(1, len(parts) + 1):
            dirs.add('/' + '/'.join(parts[:i]))
    extra = ['/DPOSMCP.BIN.new', '/apps/', '/apps/../DPOSMCP.BIN', '/apps/x.iso', '/cal/..', '//apps/BARE.BIN', '/apps/BARE.BIN.',
             '/apps/MCP10~1.BIN', '/Captures', '/doom', '/decoders', '/decoders/chips', '/']
    out = []
    for p in paths + sorted(dirs) + extra:
        d.scratch_begin()
        d.mount()
        try:
            before = d.walk('/')
            st, _, text = d.cmd(L.FILE_DELETE, L.p_path(p))
            d.mount()
            after = d.walk('/')
            gone = sorted(set(before) - set(after))
            changed = sorted(q for q in after if after[q] != before.get(q))
            out.append((p, st, text, gone, changed))
        finally:
            d.scratch_rollback()
            d.mount()
    return out


# ---------------------------------------------------------------- later update: LOADER_UPDATE on the fake loader over the disk model
def update_journal(m, rb, new1, new2, operator=None, replace_fn=None):
    """State "first transition done" (new1 on the disk), then the `update` installer against FakeLoader over DiskStorage of the same model:
    disk writes — FatFs (written in chunks, like FILE_WRITE), replacement — replace_fn (by default copy_checked from files.c r7j: STAND-IN,
    not the L1-A code; the L1-A replacement code can be plugged in here). -> (result, number of writes, FakeLoader)."""
    from mcpscope.tools.l1 import fake_loader as FK
    d = m.disk
    transition(m, rb, new1)
    d.mount()
    clock = FK.Clock()
    fake = FK.FakeLoader(FK.DiskStorage(d, replace_fn), clock, operator or FK.Operator('confirm'), version='1.0.0-mid')
    ctx = I.Ctx(fake, rb, log=lambda *_: None, sleep=clock.sleep, now=clock, stamp='u')
    d.journal_start()
    res = I.update(ctx, new2, reboot=False)
    d.journal_stop()
    return res, d.journal_len(), fake


def update_row(m, k, new1, new2, touch=False):
    d = m.disk
    known = {OLD: new1, NEW: new2}
    d.goto(k)
    d.mount()
    boot, _ = S0.boot(d, known)
    t = S0.boot(d, known, touch=True)[0] if touch else '—'
    return dict(k=k, boot=boot, touch=t, loader=file_state(d, M.LOADER, known), tmp=file_state(d, M.LOADER_NEW, known),
                others_bad=[p for p in m.others_bad() if p not in M.ZAP6 and p != M.LOADER])


def update_violations(row):
    v = []
    if row['boot'] not in (OLD, NEW, S0.STOCK):
        v.append('boot=%s' % row['boot'])
    if row['touch'] not in ('—', S0.STOCK):
        v.append('touch=%s' % row['touch'])
    if row['others_bad']:
        v.append('others=%d' % len(row['others_bad']))
    return v


def update_sweep(m, rb, size1=24000, size2=24000, step=1, touch_every=25, operator=None, replace_fn=None):
    from mcpscope.tools.l1 import fake_loader as FK
    new1 = FK.make_image('1.0.0-mid', size1, 11)
    new2 = FK.make_image('2.0.0-new', size2, 12)
    res, J, fake = update_journal(m, rb, new1, new2, operator, replace_fn)
    ks = sorted(set(range(0, J + 1, step)) | {0, J})
    rows = [update_row(m, k, new1, new2, touch=(k % touch_every == 0 or k in (0, J))) for k in ks]
    m.disk.goto(J)
    m.disk.mount()
    return res, J, rows, fake


# ---------------------------------------------------------------- Zap-6: link drop at every request (Z-2 of the L1-V review)
def zap6_link_drops(m, rb):
    """A link drop at every request of the Zap-6 procedure, before and after execution; each run in the scratch layer. Outcome of each: did
    Zap-6 finish in one launch; if not — did a second launch finish it; what was deleted; are the other files and the loader intact."""
    d = m.disk
    d.mount()
    d.scratch_begin()
    try:
        probe = m.link()
        fl = FlakyLink(probe, 10 ** 9, 'before')
        I.zap6(m.ctx(fl, rb, stamp='p'))
        total = fl.n
    finally:
        d.scratch_rollback()
        d.mount()
    rows = []
    for k in range(1, total + 1):
        for where in ('before', 'after'):
            d.scratch_begin()
            d.mount()
            try:
                fl = FlakyLink(m.link(), k, where)
                out, second = 'ok', '—'
                try:
                    I.zap6(m.ctx(fl, rb, stamp='d%d%s' % (k, where)))
                except I.Refused:
                    out = 'refused'
                except I.Failed:
                    out = 'failed'
                d.mount()
                if out != 'ok':
                    try:
                        I.zap6(m.ctx(m.link(), rb, stamp='e%d%s' % (k, where)))
                        second = 'ok'
                    except (I.Refused, I.Failed) as e:
                        second = 'did not finish: %s' % str(e)[:60]
                d.mount()
                rows.append(dict(k=k, where=where, out=out, second=second, left=sum(v != 'absent' for v in m.deleted_state().values()),
                                 loader=file_state(d, M.LOADER, {OLD: m.old}),
                                 others_bad=len(m.others_bad()), extra_deleted=0))
            finally:
                d.scratch_rollback()
                d.mount()
    return rows
