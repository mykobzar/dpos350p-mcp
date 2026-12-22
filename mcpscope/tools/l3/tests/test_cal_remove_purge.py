"""L3-V: calibrations (Zap-2), app delete (Zap-3, copy of CAL/ on the PC), one-time delete of /doom, /decoders (Zap-3 + check against the L0 copy),
command line. Against the fake loader; a link drop at every request."""
import hashlib
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3.guard import AppPolicy, OneShotPolicy
from mcpscope.tools.l3.tests.common import CHIP, install, make_release, mk_ctx, new_fake, state

CAL1 = '%s_DEVICE.cal' % CHIP
CAL2 = '%s_0000C401.cal' % CHIP


@pytest.fixture
def installed(tmp_path):
    src = make_release(tmp_path / 'rel', seed=1, designs=('FAST',), tmp=1)
    fake = new_fake()
    install(fake, tmp_path / 'i', src)
    return fake


def cal_files(tmp_path, **kw):
    d = tmp_path / 'cal'
    d.mkdir(exist_ok=True)
    out = []
    for n, data in kw.items():
        p = d / n
        p.write_bytes(data)
        out.append(str(p))
    return out


def run_cal(fake, tmp_path, paths, stamp='c'):
    ctx = mk_ctx(fake, tmp_path / ('x' + stamp), stamp=stamp)
    plan = I.plan_cal(ctx, 'MCP', I.load_cal_files(paths), str(tmp_path / 'rb'))
    return I.execute(ctx, plan), plan


# ---------------------------------------------------------------- Zap-2
def test_cal_install_and_update(installed, tmp_path):
    fake = installed
    p1 = cal_files(tmp_path, **{CAL1: b'A' * 100, CAL2: b'B' * 200})
    fake.writes.clear()
    r, plan = run_cal(fake, tmp_path, p1)
    assert fake.disk.data('/apps/MCP/CAL/' + CAL1) == b'A' * 100 and fake.disk.data('/apps/MCP/CAL/' + CAL2) == b'B' * 200
    assert not [p for p in fake.disk.files if p.endswith('.new')]
    assert all(p.lower().startswith('/apps/mcp/cal') for _, p in fake.writes if _ != 'mkdir' or 'CAL' in p.upper())
    assert state(fake) == A.WHOLE                                   # APP.INF not touched
    # update: the old file is copied to the PC
    p2 = cal_files(tmp_path, **{CAL1: b'C' * 150})
    fake.writes.clear()
    run_cal(fake, tmp_path, p2, stamp='d')
    assert (tmp_path / 'rb' / 'd-MCP-CAL-before' / CAL1).read_bytes() == b'A' * 100
    assert fake.disk.data('/apps/MCP/CAL/' + CAL1) == b'C' * 150
    # the same once more: nothing is written
    fake.writes.clear()
    r, _ = run_cal(fake, tmp_path, p2, stamp='e')
    assert r['already'] and fake.writes == []


def test_cal_refusals(installed, tmp_path):
    for bad in ('x.cal', CHIP + '.cal', CHIP + '_0000C4.cal', CHIP[:-1] + '_DEVICE.cal', CHIP + '_DEVICE.cal.bak'):
        with pytest.raises(I.Refused):
            I.load_cal_files(cal_files(tmp_path, **{bad: b'x'}))
    with pytest.raises(I.Refused, match='256|1…'):
        I.load_cal_files(cal_files(tmp_path, **{CAL1: b'x' * (256 * 1024 + 1)}))
    with pytest.raises(I.Refused):
        I.load_cal_files(cal_files(tmp_path, **{CAL1: b''}))
    fake = new_fake()                                              # the app folder does not exist
    ctx = mk_ctx(fake, tmp_path)
    with pytest.raises(I.Refused, match='does not exist'):
        I.plan_cal(ctx, 'MCP', I.load_cal_files(cal_files(tmp_path, **{CAL1: b'x'})), str(tmp_path / 'rb'))
    assert fake.writes == []


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_cal_link_drop_every_request(installed, tmp_path, mode, die):
    paths = cal_files(tmp_path, **{CAL1: b'N' * 120, CAL2: b'M' * 90})
    fake0 = new_fake()
    install(fake0, tmp_path / 'i0', make_release(tmp_path / 'rel0', seed=1, designs=('FAST',), tmp=1))
    fake0.disk.put('/apps/MCP/CAL/' + CAL1, b'old')
    base_disk = dict(fake0.disk.files), dict(fake0.disk.dirs)
    n0 = fake0.n
    run_cal(fake0, tmp_path / 'c0', paths)
    total = fake0.n - n0
    for k in range(1, total + 1):
        fake = new_fake()
        fake.disk.files, fake.disk.dirs = dict(base_disk[0]), dict(base_disk[1])
        fake.drops = [(k, mode)]
        fake.reconnect_fail = None if die else 0
        try:
            run_cal(fake, tmp_path / ('k%d' % k), paths, stamp='k')
            died = False
        except (I.Failed, I.Refused):
            died = True
        assert died == die, k
        # the old calibration on the device is either whole or new, not a truncated piece; the app is whole
        cur = fake.disk.data('/apps/MCP/CAL/' + CAL1)
        assert cur in (b'old', b'N' * 120) or (died and cur is None), k
        assert state(fake) == A.WHOLE
        fake.drops, fake.down, fake.reconnect_fail = [], False, 0
        run_cal(fake, tmp_path / ('r%d' % k), paths, stamp='r')
        assert fake.disk.data('/apps/MCP/CAL/' + CAL1) == b'N' * 120 and fake.disk.data('/apps/MCP/CAL/' + CAL2) == b'M' * 90
        assert not [p for p in fake.disk.files if p.endswith('.new')], k


# ---------------------------------------------------------------- Zap-3: app delete
# L2-V: `remove` only via APP_DELETE (bit 20); the old byte-level path tests were replaced by `test_remove_app_delete.py`.
# What remains here are the CalBackup checks (copy of CAL/ on the PC).
def put_cal(fake):
    fake.disk.put('/apps/MCP/CAL/' + CAL1, b'dev-cal-' * 10)
    fake.disk.put('/apps/MCP/CAL/' + CAL2, b'build-cal-' * 7)


def remove(fake, tmp_path, drop_tmp=False, stamp='r'):
    ctx = mk_ctx(fake, tmp_path / ('x' + stamp), stamp=stamp)
    plan = I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'), drop_tmp)
    return I.execute(ctx, plan), ctx








def test_remove_refuses_when_copy_differs_or_cal_changed(installed, tmp_path):
    """CalBackup.verify (delete condition): the copy on the PC is corrupted/missing, a file on the device changed or a new one appeared: refusal."""
    fake2 = installed
    for how in ('local-edit', 'local-delete', 'device-changed', 'device-new-file'):
        put_cal(fake2)
        for p in list(fake2.disk.files):
            if p.startswith('/apps/mcp/cal/') and not p.endswith(('device.cal', '0000c401.cal')):
                del fake2.disk.files[p]
        ctx = mk_ctx(fake2, tmp_path, stamp='v' + how)
        b = I.backup_cal(ctx, 'MCP', str(tmp_path / ('rbv-' + how)))
        b.verify(ctx)                                               # an intact copy passes
        if how == 'local-edit':
            open(b.local('/apps/MCP/CAL/' + CAL1), 'wb').write(b'tampered')
        elif how == 'local-delete':
            os.remove(b.local('/apps/MCP/CAL/' + CAL1))
        elif how == 'device-changed':
            fake2.disk.put('/apps/MCP/CAL/' + CAL1, b'changed-after-copy')
        else:
            fake2.disk.put('/apps/MCP/CAL/%s_0000C499.cal' % CHIP, b'late')
        with pytest.raises(I.Refused):
            b.verify(ctx)
    assert not [w for w in fake2.writes if w[0] == 'delete']






# ---------------------------------------------------------------- one-time delete of /doom, /decoders
def make_l0(tmp_path, files=None):
    """A copy like patch/build/rollback/20261121-L0-disk: files/..., SHA256SUMS."""
    files = files or {'doom/doom1.wad': os.urandom(5000), 'decoders/chips/a.chip': b'chipA' * 20,
                      'decoders/chips/b.chip': b'chipB' * 30, 'decoders/top.txt': b'top'}
    root = tmp_path / 'l0'
    lines = []
    for rel, d in files.items():
        p = root / 'files' / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(d)
        lines.append('%s  files/%s' % (hashlib.sha256(d).hexdigest(), rel))
    (root / 'SHA256SUMS').write_text('\n'.join(lines) + '\n')
    return str(root), files


def device_with(files, extra=None):
    fake = new_fake()
    for rel, d in files.items():
        fake.disk.put('/' + rel, d)
    for p, d in (extra or {}).items():
        fake.disk.put(p, d)
    return fake


def purge(fake, tmp_path, copy, stamp='p'):
    j = tmp_path / 'rb'
    j.mkdir(parents=True, exist_ok=True)
    ctx = I.make_ctx(fake, OneShotPolicy(), str(j), log=lambda s: None, sleep=lambda d: None, now=lambda: 0.0, stamp=stamp,
                     journal=str(j / ('%s-purge-journal.log' % stamp)))
    plan = I.plan_purge(ctx, copy, str(j))
    return I.execute(ctx, plan), ctx


def test_purge_ok_deletes_only_doom_decoders_and_journals(tmp_path):
    copy, files = make_l0(tmp_path)
    fake = device_with(files, {'/apps/KEEP/APP.INF': b'x', '/DPOSMCP.BIN': b'ldr', '/Screenshots/a.bmp': b'img'})
    r, ctx = purge(fake, tmp_path, copy)
    assert not fake.disk.isdir('/doom') and not fake.disk.isdir('/decoders')
    assert fake.disk.data('/apps/KEEP/APP.INF') == b'x' and fake.disk.data('/DPOSMCP.BIN') == b'ldr' and fake.disk.data('/Screenshots/a.bmp')
    assert all(op == 'delete' and p.lower().startswith(('/doom', '/decoders')) for op, p in fake.writes)
    assert os.path.getsize(ctx.journal) > 0
    assert fake.refused == []
    r2, _ = purge(fake, tmp_path, copy, stamp='p2')                   # repeat: already gone
    assert r2['already']


@pytest.mark.parametrize('what', ['device-byte', 'device-extra-file', 'device-extra-dir', 'device-truncated', 'copy-sums', 'copy-file'])
def test_purge_mismatch_refuses_everything(tmp_path, what):
    copy, files = make_l0(tmp_path)
    fake = device_with(files)
    if what == 'device-byte':
        d = bytearray(files['decoders/chips/b.chip'])
        d[3] ^= 1
        fake.disk.put('/decoders/chips/b.chip', bytes(d))
    elif what == 'device-extra-file':
        fake.disk.put('/decoders/chips/zzz.chip', b'unknown')
    elif what == 'device-extra-dir':
        fake.disk.mkdirs('/doom/saves')
    elif what == 'device-truncated':
        fake.disk.put('/doom/doom1.wad', files['doom/doom1.wad'][:-1])
    elif what == 'copy-sums':
        lines = open(os.path.join(copy, 'SHA256SUMS')).read().replace('a', 'b', 1)
        open(os.path.join(copy, 'SHA256SUMS'), 'w').write(lines)
    else:
        with open(os.path.join(copy, 'files', 'doom', 'doom1.wad'), 'ab') as f:
            f.write(b'!')
    before = fake.disk.tree()
    with pytest.raises(I.Refused):
        purge(fake, tmp_path, copy)
    assert fake.disk.tree() == before and fake.writes == []         # nothing deleted


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_purge_link_drop_every_request(tmp_path, mode, die):
    copy, files = make_l0(tmp_path, {'doom/doom1.wad': b'w' * 3000, 'decoders/chips/a.chip': b'a' * 40, 'decoders/chips/b.chip': b'b' * 50})
    f0 = device_with(files)
    snap = dict(f0.disk.files), dict(f0.disk.dirs)
    purge(f0, tmp_path / 'z0', copy, stamp='z')
    total = f0.n
    for k in range(1, total + 1):
        fake = new_fake()
        fake.disk.files, fake.disk.dirs = dict(snap[0]), dict(snap[1])
        fake.drops = [(k, mode)]
        fake.reconnect_fail = None if die else 0
        t = tmp_path / ('k%d' % k)
        try:
            purge(fake, t, copy, stamp='a')
            died = False
        except (I.Failed, I.Refused):
            died = True
        assert died == die, k
        fake.drops, fake.down, fake.reconnect_fail = [], False, 0
        purge(fake, t, copy, stamp='b')
        assert not fake.disk.isdir('/doom') and not fake.disk.isdir('/decoders'), k
        assert all(op == 'delete' for op, _ in fake.writes)


REAL_L0 = os.path.join(M.L0_COPY, 'files', 'doom')


@pytest.mark.skipif(not os.path.isdir(REAL_L0), reason='no L0 copy on this PC')
def test_purge_against_real_l0_copy_read_only(tmp_path):
    """The real L0 copy (read only): the device disk is made from it; everything in the list is deleted, the rest is intact."""
    files = {}
    for top in ('doom', 'decoders'):
        for dp, dn, fn in os.walk(os.path.join(M.L0_COPY, 'files', top)):
            for f in fn:
                full = os.path.join(dp, f)
                files[os.path.relpath(full, os.path.join(M.L0_COPY, 'files')).replace(os.sep, '/')] = open(full, 'rb').read()
    assert len(files) == 28                                          # doom1.wad + 27 files of decoders/chips
    fake = device_with(files, {'/DPOSMCP.BIN': b'keep'})
    purge(fake, tmp_path, M.L0_COPY)
    assert fake.disk.listdir('/') == [('DPOSMCP.BIN', 4, 0x20), ('apps', 0, 0x10)] or fake.disk.data('/DPOSMCP.BIN') == b'keep'
    assert not fake.disk.isdir('/doom') and not fake.disk.isdir('/decoders')


# ---------------------------------------------------------------- command line
def test_cli_requires_env_and_yes(tmp_path, monkeypatch, capsys):
    src = make_release(tmp_path / 'rel', seed=5, designs=('FAST',))
    rb = str(tmp_path / 'rb')
    args = ['install', '--name', 'MCP', '--src', src, '--rollback-dir', rb]
    monkeypatch.delenv('DPOS_ROLLOUT_OK', raising=False)
    made = []
    assert I.main(args, link_factory=lambda: made.append(1) or new_fake()) == 4 and not made          # without env we do not go to the device
    assert I.main(args + ['--dry-run']) == 0 and not made
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    fake = new_fake()
    out = []
    assert I.main(args, link_factory=lambda: fake, out=out.append) == 0                              # without --yes only the action list
    assert fake.writes == [] and any('ACTION LIST' in s for s in out) and any('without --yes' in s for s in out)
    assert I.main(args + ['--yes'], link_factory=lambda: fake, out=out.append) == 0
    assert state(fake) == A.WHOLE


def test_cli_exit_codes(tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    rb = str(tmp_path / 'rb')
    assert I.main(['install', '--name', 'bad', '--src', str(tmp_path), '--rollback-dir', rb]) == 1
    assert I.main(['install', '--rollback-dir', rb]) == 4
    assert I.main(['remove', '--name', 'MCP', '--rollback-dir', 'relative']) == 4
    fake = new_fake(battery=2)
    src = make_release(tmp_path / 'rel', seed=5, designs=('FAST',))
    assert I.main(['install', '--name', 'MCP', '--src', src, '--rollback-dir', rb, '--yes'], link_factory=lambda: fake,
                  out=lambda s: None, err=lambda s: None) == 1
    fake = new_fake(drops=[(20, 'before')], reconnect_fail=None)
    assert I.main(['install', '--name', 'MCP', '--src', src, '--rollback-dir', rb, '--yes'], link_factory=lambda: fake,
                  out=lambda s: None, err=lambda s: None) == 2


