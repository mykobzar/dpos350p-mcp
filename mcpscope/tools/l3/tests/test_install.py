"""L3-V: app install (temporary names, the "Installer" part of the spec) against the fake loader, including a link drop at every step."""
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3.tests.common import (app_files, install, make_release, mk_ctx, new_fake, read_release, state)


@pytest.fixture
def rel1(tmp_path):
    return make_release(tmp_path / 'r1', seed=1, version='1.0', designs=('FAST', 'STREAM'))


@pytest.fixture
def rel2(tmp_path):
    return make_release(tmp_path / 'r2', seed=2, version='2.0', designs=('FAST',), icon=False)


def test_fresh_install(tmp_path, rel1):
    fake = new_fake()
    r, ctx = install(fake, tmp_path, rel1)
    assert state(fake) == A.WHOLE
    assert app_files(fake) == read_release(rel1)
    assert not [p for p in fake.disk.files if p.endswith('.new')]
    # writes only inside /apps/MCP/ and APP.INF last among the replaced files
    assert all(p.lower().startswith('/apps/mcp') for _, p in fake.writes)
    last_place = [w for w in fake.writes if w[0] == 'rename'][-1]
    assert last_place[1].startswith('/apps/MCP/APP.INF')
    assert fake.refused == []


def test_install_order_all_tmp_before_old_inf_deleted_before_replace(tmp_path, rel1, rel2):
    fake = new_fake()
    install(fake, tmp_path, rel1)
    fake.writes.clear()
    install(fake, tmp_path, rel2, stamp='u')
    w = fake.writes
    i_del = w.index(('delete', '/apps/MCP/APP.INF'))
    tmp_writes = [k for k, x in enumerate(w) if x[0] == 'write']
    renames = [k for k, x in enumerate(w) if x[0] == 'rename']
    assert max(tmp_writes) < i_del < min(renames)              # steps 1 -> 2 -> 3
    assert w[renames[-1]][1].startswith('/apps/MCP/APP.INF.new')  # step 4: APP.INF last
    assert state(fake) == A.WHOLE


def test_update_saves_rollback_copy_and_keeps_cal(tmp_path, rel1, rel2):
    fake = new_fake()
    install(fake, tmp_path, rel1)
    fake.disk.put('/apps/MCP/CAL/%s_DEVICE.cal' % ('0' * 32), b'calibration')
    install(fake, tmp_path, rel2, stamp='u')
    base = tmp_path / 'rb' / 'u-MCP'
    old = read_release(rel1)
    for rel in ('APP.BIN', 'APP.INF'):
        assert (base / rel).read_bytes() == old[rel]
    assert fake.disk.data('/apps/MCP/CAL/%s_DEVICE.cal' % ('0' * 32)) == b'calibration'   # CAL/ is not touched
    assert not any(p == ('delete', '/apps/MCP/CAL') or '/CAL/' in p[1] for p in fake.writes[-30:] if p[0] == 'delete')


def test_reinstall_same_release_changes_nothing(tmp_path, rel1):
    fake = new_fake()
    install(fake, tmp_path, rel1)
    fake.writes.clear()
    r, _ = install(fake, tmp_path, rel1, stamp='u')
    assert r['already'] and fake.writes == []


def test_plan_without_yes_writes_nothing(tmp_path, rel1):
    fake = new_fake()
    ctx = mk_ctx(fake, tmp_path)
    plan = I.plan_install(ctx, I.load_source(rel1, 'MCP'), str(tmp_path / 'rb'))
    assert plan.writes() and fake.writes == [] and fake.disk.listdir('/apps') == []


def test_tmp_folder_only_when_inf_says(tmp_path):
    src = make_release(tmp_path / 'r', seed=3, tmp=1)
    fake = new_fake()
    install(fake, tmp_path, src)
    assert fake.disk.isdir('/apps/MCP/TMP') and not fake.disk.isdir('/apps/MCP/CAL')


def test_source_checks_before_touching_device(tmp_path, rel1):
    fake = new_fake()
    # an extra file in the release folder (for example CAL)
    os.makedirs(os.path.join(rel1, 'CAL'))
    open(os.path.join(rel1, 'CAL', 'x.cal'), 'wb').write(b'x')
    with pytest.raises(I.Refused, match='extra files'):
        I.load_source(rel1, 'MCP')
    os.remove(os.path.join(rel1, 'CAL', 'x.cal'))
    os.rmdir(os.path.join(rel1, 'CAL'))
    # firmware sum
    p = os.path.join(rel1, 'APP.BIN')
    d = bytearray(open(p, 'rb').read())
    d[-1] ^= 1
    open(p, 'wb').write(bytes(d))
    with pytest.raises(I.Refused, match='sum'):
        I.load_source(rel1, 'MCP')
    for bad in ('mcp', 'TOOLONGNAME', '..', 'A/B', 'A B'):
        with pytest.raises(I.Refused):
            I.load_source(rel1, bad)
    assert fake.n == 0


def test_loader_r7j_and_missing_apps_refused(tmp_path, rel1):
    fake = new_fake(build='launcher8')
    ctx = mk_ctx(fake, tmp_path)
    with pytest.raises(I.Refused, match='r7j'):
        I.plan_install(ctx, I.load_source(rel1, 'MCP'), str(tmp_path / 'rb'))
    assert fake.writes == []


def test_battery_below_4_refused_before_any_write(tmp_path, rel1):
    fake = new_fake(battery=3)
    ctx = mk_ctx(fake, tmp_path)
    with pytest.raises(I.Refused, match='30 %'):
        I.plan_install(ctx, I.load_source(rel1, 'MCP'), str(tmp_path / 'rb'))
    assert fake.writes == []


def test_long_cal_style_name_fits_with_tmp_rule():
    n = '%s_0000C401.cal' % ('0' * 32)
    assert len(n) == 45 and len(A.tmp_name(n)) <= 48 and A.tmp_name(n) != n
    assert A.tmp_name('APP.BIN') == 'APP.BIN.new'


# ---------------------------------------------------------------- link drop at every step
def _count(tmp_path, rel_old, rel_new):
    fake = new_fake()
    if rel_old:
        install(fake, tmp_path / 'c0', rel_old)
    n0 = fake.n
    install(fake, tmp_path / 'c1', rel_new, stamp='z')
    return fake.n - n0


def _mix_ok(fake, old, new):
    """If the app is "whole", all files are old or all are new (no mix); no temporary files is not required."""
    if state(fake) != A.WHOLE:
        return True
    got = {k: v for k, v in app_files(fake).items() if not k.lower().endswith('.new')}
    return _only(got, new) == new or (bool(old) and _only(got, old) == old)


def _only(got, ref):
    """Release files `ref` are on the disk. Files of the old release that are not in the new one stay (the spec does not say to delete them)."""
    return {k: v for k, v in got.items() if k in ref}


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('scenario', ['fresh', 'update'])
@pytest.mark.parametrize('die', [False, True])
def test_link_drop_at_every_request(tmp_path, rel1, rel2, mode, scenario, die):
    """After a drop at every step a repeated run leads to a whole app (old or new).
    die=False: the installer reconnects by itself and completes; die=True: the link did not come back, the run ended with a refusal,
    the second run (link present) completes to the new whole app."""
    old = read_release(rel1) if scenario == 'update' else None
    new = read_release(rel2)
    total = _count(tmp_path, rel1 if old else None, rel2)
    assert total > 20
    for k in range(1, total + 1):
        fake = new_fake()
        t = tmp_path / ('s%d' % k)
        if old:
            install(fake, t / 'a', rel1)
        base = fake.n
        fake.drops = [(base + k, mode)]
        fake.reconnect_fail = None if die else 0
        try:
            install(fake, t / 'b', rel2, stamp='b')
            died = False
        except (I.Failed, I.Refused):
            died = True
        assert died == die, 'k=%d' % k
        assert _mix_ok(fake, old or {}, new), 'k=%d: mix of files in a "whole" app' % k
        if died:                                             # old whole / "not fully installed" / new: not damaged by a mix
            assert state(fake) in (A.WHOLE, A.NOT_FINISHED, None), 'k=%d: state %s' % (k, state(fake))
        fake.drops, fake.down, fake.reconnect_fail = [], False, 0
        install(fake, t / 'c', rel2, stamp='c')               # repeated run
        assert state(fake) == A.WHOLE, 'k=%d' % k
        assert _only(app_files(fake), new) == new, 'k=%d' % k
        assert not [p for p in fake.disk.files if p.endswith('.new')], 'k=%d' % k
        assert fake.refused == []


def test_loader_refuses_nothing_valid_installer_never_hits_admission(tmp_path, rel1):
    """The installer itself does not send non-admitted paths: the fake loader records no admission refusals."""
    fake = new_fake()
    install(fake, tmp_path, rel1)
    assert fake.refused == []


def test_failed_message_lists_what_changed(tmp_path, rel1):
    fake = new_fake()
    ctx = mk_ctx(fake, tmp_path)
    s = I.load_source(rel1, 'MCP')
    plan = I.plan_install(ctx, s, str(tmp_path / 'rb'))
    fake.drops = [(fake.n + 1, 'before')]
    fake.reconnect_fail = None
    with pytest.raises(I.Failed, match='already changed on the device'):
        I.execute(ctx, plan)


# ---------------------------------------------------------------- return 1 (L3-V review)
import random  # noqa: E402

from mcpscope.tools.l3.tests.common import CHIP, firmware  # noqa: E402


def _release_with(root, extra_rel=None, firmware_name='APP.BIN', design_rel='FAST_PATH'):
    files = {firmware_name: firmware(1, 3000)}
    des = {}
    if extra_rel:
        files[extra_rel] = random.Random(5).randbytes(2048)
        des = {'FAST': extra_rel}
    inf = A.build('T', 'x', '2', firmware_name, files, designs=des or None, default='FAST' if des else None, validate=False)
    files['APP.INF'] = inf
    for r, d in files.items():
        p = os.path.join(root, *r.split('/'))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, 'wb').write(d)
    return str(root)


@pytest.mark.parametrize('rel', ['CAL/0000C401.FPG', 'cal/0000C401.FPG', 'Cal/0000C401.FPG', 'TMP/0000C401.FPG', 'tmp/0000C401.FPG',
                                 'tMp/a/0000C401.FPG'])
def test_release_in_cal_or_tmp_refused_everywhere(tmp_path, rel):
    """Item 1: CAL/ and TMP/ (any case) in a release are refused both in APP.INF and in load_source; the device is not touched."""
    with pytest.raises(A.InfError):
        A.parse(A.build('T', 'x', '2', 'APP.BIN', {'APP.BIN': b'x', rel: b'y'}, designs={'FAST': rel}, default='FAST', validate=False))
    src = _release_with(tmp_path / 'r', rel)
    with pytest.raises(I.Refused):
        I.load_source(src, 'MCP')


def test_install_never_touches_cal_any_state(tmp_path):
    """A folder without APP.INF (interrupted install) with a calibration: installing a release does not change or delete it."""
    fake = new_fake()
    cal = '/apps/MCP/CAL/%s_DEVICE.cal' % CHIP
    fake.disk.put(cal, b'precious-cal' * 50)
    install(fake, tmp_path / 'i', make_release(tmp_path / 'r', seed=4))
    assert fake.disk.data(cal) == b'precious-cal' * 50
    assert not [w for w in fake.writes if '/cal' in w[1].lower()]


def test_release_file_named_new_refused(tmp_path):
    src = _release_with(tmp_path / 'r', 'FPGA/0000C401.FPG', firmware_name='APP.new')
    with pytest.raises(I.Refused):
        I.load_source(src, 'MCP')
    with pytest.raises(A.InfError):
        A.parse(A.build('T', 'x', '2', 'a.NEW', {'a.NEW': b'x'}, validate=False))


def test_tmp_name_collision_refused(tmp_path):
    stem = 'X' * 41                                           # 41 + ".BIN" = 45 characters: the temporary name replaces the extension
    files = {stem + '.BIN': firmware(1, 3000), stem + '.565': bytes(A.ICON_SIZE)}
    files['APP.INF'] = A.build('T', 'x', '2', stem + '.BIN', files, icon=stem + '.565')
    root = tmp_path / 'r'
    root.mkdir()
    for r, d in files.items():
        (root / r).write_bytes(d)
    with pytest.raises(I.Refused, match='same name'):
        I.load_source(str(root), 'MCP')


def test_old_files_copied_to_pc_even_without_old_inf(tmp_path):
    """Item 5: no old APP.INF, but an old APP.BIN with different contents: a copy to the PC before overwriting."""
    fake = new_fake()
    fake.disk.put('/apps/MCP/APP.BIN', b'half-installed-old-firmware')
    install(fake, tmp_path / 'i', make_release(tmp_path / 'r', seed=4), stamp='s')
    assert (tmp_path / 'i' / 'rb' / 's-MCP' / 'APP.BIN').read_bytes() == b'half-installed-old-firmware'
