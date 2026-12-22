"""L1-V: the return script restore.py (rollback procedure). Not run on the device; targets — a dummy directory and the disk model."""
import os
import shutil

import pytest

from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l1 import restore as RS

HAVE_COPY = os.path.isfile(os.path.join(M.L0_COPY, 'SHA256SUMS'))
pytestmark = pytest.mark.skipif(not HAVE_COPY, reason='no L0 copy on the PC (patch/build/rollback/20261121-L0-disk)')


EXTRA = ['/Waveform/number_table.sys', '/Captures/num_table.sys']    # other disk files (small): the pre-write check compares them


@pytest.fixture(autouse=True)
def mini_copy(tmp_path, monkeypatch):
    """The L0 copy cut down to what is needed: 11 files + 2 small others; SHA256SUMS only for them. Everything else is the real files."""
    cp = tmp_path / 'copy'
    lines = []
    for p in list(M.ZAP6) + [M.LOADER] + EXTRA:
        dst = cp / 'files' / p.lstrip('/')
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(M.source_path(p), dst)
        lines.append('%s  files/%s' % (M.sha256(open(dst, 'rb').read()), p.lstrip('/')))
    (cp / 'SHA256SUMS').write_text('\n'.join(lines) + '\n')
    monkeypatch.setattr(M, 'L0_COPY', str(cp))
    return cp


def RUN(t, battery, which='min', **kw):
    kw.setdefault('confirm', lambda i: RS.CONFIRM)
    return RS.run(t, battery, which, **kw)


def fill_extra(root):
    for p in EXTRA:
        f = root / p.lstrip('/')
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_bytes(open(M.source_path(p), 'rb').read())


def fake_system(tmp, usb=('0483', '5720'), disk_sectors=RS.DISK_SECTORS, part_sectors=RS.PART_SECTORS, fstype='vfat', opts='rw,relatime',
                dirs=('Captures', 'Screenshots', 'Waveform', 'apps', 'fpga', 'cal'), extra=True):
    """Dummy sysfs/proc and a mounted directory. -> (root, sysfs, proc)."""
    root = tmp / 'mnt'
    for d in dirs:
        (root / d).mkdir(parents=True, exist_ok=True)
    if extra:
        fill_extra(root)
    sysfs, proc = tmp / 'sys', tmp / 'proc'
    usbdev = sysfs / 'devices' / 'usb1' / '1-1'
    blk = usbdev / 'host' / 'block' / 'sda'
    (blk / 'sda1').mkdir(parents=True)
    (usbdev / 'idVendor').write_text(usb[0] + '\n')
    (usbdev / 'idProduct').write_text(usb[1] + '\n')
    (blk / 'size').write_text('%d\n' % disk_sectors)
    (blk / 'ro').write_text('0\n')
    (blk / 'sda1' / 'size').write_text('%d\n' % part_sectors)
    (blk / 'sda1' / 'partition').write_text('1\n')
    (sysfs / 'block').mkdir()
    (sysfs / 'class' / 'block').mkdir(parents=True)
    os.symlink(blk, sysfs / 'block' / 'sda')
    os.symlink(blk / 'sda1', sysfs / 'class' / 'block' / 'sda1')
    (proc / 'self').mkdir(parents=True)
    (proc / 'self' / 'mountinfo').write_text(
        '30 25 8:1 / %s %s shared:1 - %s /dev/sda1 rw\n' % (os.path.realpath(root), opts, fstype))
    return root, str(sysfs), str(proc)


def target(tmp, **kw):
    root, sysfs, proc = fake_system(tmp, **kw)
    return RS.DirTarget(str(root), sysfs, proc), root


def snapshot(root):
    out = {}
    for d, _, fs in os.walk(root):
        for n in fs:
            p = os.path.join(d, n)
            out[os.path.relpath(p, root)] = open(p, 'rb').read()
    return out


# ---------------------------------------------------------------- contents and order
def test_plan_min_and_all_loader_last():
    pm, pa = RS.plan('min'), RS.plan('all')
    assert [p for p, _ in pm] == ['/apps/BARE.BIN', '/fpga/0000C2DA.bin', M.RETURN_MIN[2], M.LOADER]
    assert len(pa) == 11 and pa[-1][0] == M.LOADER and {p for p, _ in pa[:-1]} == set(M.ZAP6)
    for p, d in pa:
        assert M.sha256(d) == (M.ZAP6.get(p) or M.R7J_SHA256)


def test_bad_source_copy_refused(mini_copy):
    cp = mini_copy
    assert len(RS.plan('min', str(cp))) == 4
    with open(cp / 'files' / 'apps' / 'BARE.BIN', 'r+b') as f:
        f.write(b'\xff')
    with pytest.raises(RS.Refuse, match='BARE'):
        RS.plan('min', str(cp))


# ---------------------------------------------------------------- disk identification
def test_identify_ok(tmp_path):
    t, root = target(tmp_path)
    ident = t.identify()
    assert ident['usb_id'] == ('0483', '5720') and ident['fstype'] == 'vfat'


@pytest.mark.parametrize('kw,match', [
    (dict(usb=('0951', '1666')), 'not the device disk'),
    (dict(disk_sectors=1000), 'disk size'),
    (dict(part_sectors=1000), 'partition size'),
    (dict(fstype='ntfs'), 'vfat'),
    (dict(opts='ro,relatime'), 'not mounted read-write'),
    (dict(dirs=('docs', 'photos'), extra=False), 'no stock firmware folders'),
])
def test_identify_refuses(tmp_path, kw, match):
    t, _ = target(tmp_path, **kw)
    with pytest.raises(RS.Refuse, match=match):
        t.identify()


def test_not_a_mount_point(tmp_path):
    root, sysfs, proc = fake_system(tmp_path)
    other = tmp_path / 'other'
    other.mkdir()
    with pytest.raises(RS.Refuse, match='is not a mount point'):
        RS.DirTarget(str(other), sysfs, proc).identify()


# ---------------------------------------------------------------- run
def test_dry_run_writes_nothing(tmp_path):
    t, root = target(tmp_path)
    before = snapshot(root)
    r = RUN(t, 8, 'min', apply=False, log=lambda *_: None)
    assert 'nothing written' in r['result'] and snapshot(root) == before


def test_apply_writes_and_verifies(tmp_path):
    t, root = target(tmp_path)
    (root / 'Screenshots' / '1.bmp').write_bytes(b'bmp')
    logs = []
    r = RUN(t, 8, 'min', apply=True, log=logs.append, confirm=lambda i: RS.CONFIRM)
    assert r['result'] == 'written and verified'
    s = snapshot(root)
    for p, d in RS.plan('min'):
        assert s[p.lstrip('/')] == d
    assert s['Screenshots/1.bmp'] == b'bmp'
    order = [x.split(':')[0] for x in logs if 'written and read back' in x]
    assert order[-1] == M.LOADER and order[0] == '/apps/BARE.BIN'


def test_existing_equal_file_not_rewritten(tmp_path):
    t, root = target(tmp_path)
    (root / 'apps' / 'BARE.BIN').write_bytes(dict(RS.plan('min'))['/apps/BARE.BIN'])
    logs = []
    RUN(t, 8, 'min', apply=True, log=logs.append)
    assert any('already equals the source' in x for x in logs)


@pytest.mark.parametrize('b', [None, 3, -1, 11, True, '8'])
def test_battery_refused(tmp_path, b):
    t, root = target(tmp_path)
    before = snapshot(root)
    with pytest.raises(RS.Refuse):
        RUN(t, b, 'min', apply=True, log=lambda *_: None)
    assert snapshot(root) == before


def test_battery_4_ok(tmp_path):
    t, _ = target(tmp_path)
    assert RUN(t, 4, 'min', apply=True, log=lambda *_: None)['result'] == 'written and verified'


def test_wrong_confirmation_refused(tmp_path):
    t, root = target(tmp_path)
    before = snapshot(root)
    with pytest.raises(RS.Refuse, match='confirmation from the person not received'):
        RUN(t, 8, 'min', apply=True, log=lambda *_: None, confirm=lambda i: 'yes')
    assert snapshot(root) == before


def test_readback_mismatch_stops_before_loader(tmp_path):
    t, root = target(tmp_path)
    real_read = t.read
    bad = {'/fpga/0000C2DA.bin'}

    def read(p):
        d = real_read(p)
        return d[:-1] + b'\0' if p in bad and d else d
    t.read = read
    with pytest.raises(RS.Stop, match='0000C2DA'):
        RUN(t, 8, 'min', apply=True, log=lambda *_: None)
    assert not (root / 'DPOSMCP.BIN').exists()                  # the loader is last — it was not reached


def test_write_error_stops(tmp_path):
    t, root = target(tmp_path)
    real_write = t.write

    def write(p, d):
        if p == '/fpga/0000C2DA.bin':
            raise OSError('I/O')
        real_write(p, d)
    t.write = write
    with pytest.raises(RS.Stop):
        RUN(t, 8, 'min', apply=True, log=lambda *_: None)
    assert not (root / 'DPOSMCP.BIN').exists()


def test_foreign_change_detected(tmp_path):
    t, root = target(tmp_path)
    real_write = t.write

    def write(p, d):
        real_write(p, d)
        if p == M.LOADER:
            (root / 'Waveform' / 'x.wav').write_bytes(b'?')       # someone else writes to the disk
    t.write = write
    with pytest.raises(RS.Stop, match='outside the set'):
        RUN(t, 8, 'min', apply=True, log=lambda *_: None)


# ---------------------------------------------------------------- command line
def test_cli_exit_codes(tmp_path, monkeypatch):
    t, root = target(tmp_path)
    monkeypatch.setattr(RS, 'DirTarget', lambda r: t)
    assert RS.main(['--target', str(root), '--battery', '80'], confirm_fn=lambda *_: '') == 0           # without --apply
    assert not (root / 'DPOSMCP.BIN').exists()
    assert RS.main(['--target', str(root), '--battery', '80', '--apply'], confirm_fn=lambda *_: 'no') == 1
    assert RS.main(['--target', str(root), '--battery', '20', '--apply'], confirm_fn=lambda *_: RS.CONFIRM) == 1
    assert RS.main(['--target', str(root), '--battery', '80', '--apply'], confirm_fn=lambda *_: RS.CONFIRM) == 0
    assert (root / 'DPOSMCP.BIN').read_bytes() == dict(RS.plan('min'))[M.LOADER]


def test_script_does_not_mount_or_touch_devices():
    src = open(RS.__file__).read()
    for bad in ('os.system', 'umount', "'/dev/", '"/dev/', 'ioctl', 'O_WRONLY', 'mount -', "'mount'"):
        assert bad not in src.replace('/dev/sda1', ''), bad


# ---------------------------------------------------------------- P1-1: the pre-write check — integrity and space, not equality with L0
def test_works_when_doom_removed_and_screenshots_changed(tmp_path):
    t, root = target(tmp_path)
    (root / 'doom').mkdir()
    # /doom is not there and will not be (deleted in L3); /Screenshots changed by the stock firmware, new files added
    (root / 'Screenshots' / 'number_table.sys').write_bytes(b'changed by stock firmware')
    (root / 'Screenshots' / '7.bmp').write_bytes(b'bmp' * 1000)
    r = RUN(t, 8, 'min', apply=True, log=lambda *_: None)
    assert r['result'] == 'written and verified'


def test_refuses_when_free_space_short(tmp_path, monkeypatch):
    t, root = target(tmp_path)
    monkeypatch.setattr(t, 'free_bytes', lambda: 1000)
    before = snapshot(root)
    with pytest.raises(RS.Refuse, match='free space'):
        RUN(t, 8, 'min', apply=True, log=lambda *_: None)
    assert snapshot(root) == before


def test_refuses_when_file_unreadable_or_length_differs(tmp_path, monkeypatch):
    t, root = target(tmp_path)
    real_read = t.read

    def bad_read(p):
        if p.endswith('number_table.sys'):
            raise OSError(5, 'Input/output error')
        return real_read(p)
    monkeypatch.setattr(t, 'read', bad_read)
    with pytest.raises(RS.Refuse, match='not intact'):
        RUN(t, 8, 'min', apply=False, log=lambda *_: None)
    monkeypatch.setattr(t, 'read', lambda p: real_read(p)[:-1] if p.endswith('num_table.sys') else real_read(p))
    with pytest.raises(RS.Refuse, match='directory says'):
        RUN(t, 8, 'min', apply=False, log=lambda *_: None)


def test_fsck_option(tmp_path):
    t, root = target(tmp_path)
    ok = (0, '', 'fsck.fat 4.2')
    assert RS.run(t, 8, 'min', apply=False, log=lambda *_: None, fsck=ok)['result'].startswith('checks')
    with pytest.raises(RS.Refuse, match='fsck.fat -n found'):
        RS.run(t, 8, 'min', apply=False, log=lambda *_: None, fsck=(1, 'Dirty bit', 'fsck.fat 4.2'))
    with pytest.raises(RS.Refuse, match='not installed'):
        RS.run(t, 8, 'min', apply=False, log=lambda *_: None, fsck=(None, 'no', ''))
    calls = []

    class R:
        returncode, stdout, stderr = 0, 'x', ''
    code, out, ver = RS.run_fsck_fat('/dev/sdz1', runner=lambda argv: (calls.append(argv), R)[1])
    if code is not None:                               # fsck.fat exists on this PC: it was called only with -n and --version
        assert [a[1] for a in calls] == ['--version', '-n']


def test_apply_without_confirm_refused(tmp_path):
    t, root = target(tmp_path)
    before = snapshot(root)
    with pytest.raises(RS.Refuse, match='without the person'):
        RS.run(t, 8, 'min', apply=True, log=lambda *_: None)
    assert snapshot(root) == before


def test_cli_journal_has_battery(tmp_path, monkeypatch):
    t, root = target(tmp_path)
    monkeypatch.setattr(RS, 'DirTarget', lambda r: t)
    j = tmp_path / 'j.log'
    assert RS.main(['--target', str(root), '--battery', '80', '--apply', '--journal', str(j)], confirm_fn=lambda *_: RS.CONFIRM) == 0
    assert 'battery as reported by the person: 80 %' in j.read_text() and 'written and read back' in j.read_text()


def test_restore_exit_codes(tmp_path, monkeypatch):
    t, root = target(tmp_path)
    monkeypatch.setattr(RS, 'DirTarget', lambda r: t)
    c = lambda *_: RS.CONFIRM    # noqa: E731
    assert RS.main(['--target', str(root), '--battery', '80'], confirm_fn=c) == 0
    assert RS.main(['--target', str(root), '--battery', '20', '--apply'], confirm_fn=c) == 1
    assert RS.main([], confirm_fn=c) == 4 and RS.main(['--target', str(root), '--battery', 'x'], confirm_fn=c) == 4
    real_write = t.write

    def bad(p, d):
        raise OSError('io')
    t.write = bad
    assert RS.main(['--target', str(root), '--battery', '80', '--apply'], confirm_fn=c) == 2
