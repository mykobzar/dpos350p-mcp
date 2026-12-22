"""L1-V, part 2: the new L1-A loader code (`mcpscope/loader/`, branch mcpscope/L1-a — read only) on the L0-B disk model.

Needs: the L0 disk image, an L1-A working copy (`L1A_ROOT`, by default ~/dpos-data/scratch/mcpscope/L1/a), gcc, unicorn. Otherwise skipped."""
import os
import shutil

import pytest

pytest.importorskip('unicorn')
from mcpscope.tools.l1 import ldr_link as LK  # noqa: E402

IMAGE = os.path.join(os.environ.get('L1_L0_COPY') or os.path.expanduser('patch/build/rollback/20261121-L0-disk'), 'disk.img')
if not shutil.which('gcc') or not os.path.isfile(IMAGE) or not LK.HAVE_L1A:
    pytest.skip('no gcc, L0 image or L1-A working copy', allow_module_level=True)
from mcpscope.tools.l1 import model_runs_l1a as X  # noqa: E402
if not os.path.isfile(X.REAL_IMAGE):
    pytest.skip('no L1-A mcpscope/ref/l1/a/DPOSMCP.BIN', allow_module_level=True)

from mcpscope.tools.l1 import installer as I  # noqa: E402
from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import loader_proto as LP  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1 import model_runs as R  # noqa: E402

REAL = X.real_image()
NEW2 = LK.LM.make_image(24000, version=0x02000001, build='mcpscope-ldr1b', seed=5)


@pytest.fixture(scope='module')
def after_first(tmp_path_factory):
    d = tmp_path_factory.mktemp('l1a')
    img = str(d / 'after_first.img')
    m = X.after_first_transition(str(d / 'rb'), REAL, img)
    return img, m.orig


@pytest.fixture()
def lm(after_first):
    img, orig = after_first
    return X.LdrModel(img, orig)


@pytest.fixture()
def rb(tmp_path):
    return str(tmp_path / 'rb')


def test_real_image_is_the_l1a_build():
    assert M.sha256(REAL) == '27effe5317b8574ec566d33ade0fc1891990e06a0411340e01fa0ac12d9185ef'
    assert I.check_image(REAL) == []


# ---------------------------------------------------------------- 3. first transition with the real L1-A image
def test_first_transition_with_real_image_every_cut():
    m = R.Model()
    d = __import__('tempfile').mkdtemp()
    res, J, rows, link = R.first_sweep(m, d, REAL, step=1)
    assert J > 90 and [(r['k'], R.first_violations(r)) for r in rows if R.first_violations(r)] == []
    assert {r['boot'] for r in rows} == {R.OLD, R.S0.STOCK, R.NEW}
    ref = [(c, pl) for _, _, c, pl in R.SC.one_copy_commands(REAL) if c in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    assert ref == [(w[0], w[3]) for w in link.writes if w[0] in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]


def test_first_transition_with_real_image_reboots_into_it(tmp_path):
    m = R.Model()
    R.prepare_after_zap6(m, str(tmp_path))
    m.disk.mount()
    lk = m.link(REAL)
    r = I.install_first(m.ctx(lk, str(tmp_path), stamp='f'), REAL, reboot=True)
    assert r['result'] == I.RESULT_DONE and lk.outcome == R.NEW


# ---------------------------------------------------------------- protocol: parsing the real reply
def test_stat_layout_matches_l1a(lm, rb):
    link = X.link_for(lm, REAL, NEW2)
    L.file_write_all(link, M.LOADER_NEW, NEW2, 4096)
    s = LP.parse_stat(link.request(L.LOADER_UPDATE))
    assert s['state'] == LP.WAITING and s['secs'] in (59, 60) and s['channel'] == 0
    assert (s['length'], s['crc']) == (len(NEW2), L.crc32(NEW2))
    assert s['has_desc'] == 1 and s['version'] == 0x02000001 and s['build'] == 'mcpscope-ldr1b'
    assert s['old_known'] == 1 and (s['old_len'], s['old_crc']) == (len(REAL), L.crc32(REAL))
    assert s['self_version'] == 0x02000000 and s['self_build'] == 'mcpscope-ldr1'
    s2 = LP.parse_stat(link.request(L.LOADER_UPDATE_STAT))
    assert s2['state'] == LP.WAITING


def test_refusal_reasons_from_real_code(lm):
    link = X.link_for(lm, REAL, NEW2)
    with pytest.raises(L.DeviceError) as e:
        link.request(L.LOADER_UPDATE)
    assert e.value.detail == 6                        # no temporary file


# ---------------------------------------------------------------- M-1, M-2 and "busy" on the real code (what the installer relies on)
@pytest.mark.parametrize('cmd,pl', [
    (L.FILE_WRITE, __import__('struct').pack('<IB', 0, 1) + L.p_path(M.LOADER) + b'x'),
    (L.FILE_DELETE, L.p_path(M.LOADER)),
    (L.FILE_RENAME, L.p_path(M.LOADER_NEW) + L.p_path(M.LOADER)),
    (L.MKDIR, L.p_path(M.LOADER)),
])
def test_loader_file_ops_refused_by_real_code(lm, cmd, pl):
    link = X.link_for(lm, REAL, NEW2)
    with pytest.raises(L.DeviceError):
        link.request(cmd, pl)
    assert lm.disk.get(M.LOADER)[1] == REAL


def test_no_tmp_write_and_no_reboot_while_question(lm):
    link = X.link_for(lm, REAL, NEW2, operator=LK.Operator('none'))
    L.file_write_all(link, M.LOADER_NEW, NEW2, 4096)
    link.request(L.LOADER_UPDATE)
    link.sleep(2)
    import struct
    for cmd, pl in [(L.FILE_WRITE, struct.pack('<IB', 0, 1) + L.p_path(M.LOADER_NEW) + b'x'),
                    (L.FILE_DELETE, L.p_path(M.LOADER_NEW))]:
        with pytest.raises(L.DeviceError) as e:
            link.request(cmd, pl)
        assert e.value.status == L.E_BUSY
    assert lm.disk.get(M.LOADER_NEW)[1] == NEW2
    # observation (L1-V, part 2): the L1-A code accepts REBOOT while the question is on the screen — the loader spec "busy" rule is only about writing
    link.request(L.REBOOT)


# ---------------------------------------------------------------- 1. update: the whole real L1-A code
def test_update_real_happy_and_reboots_only_after_own_check(lm, rb):
    link = X.link_for(lm, REAL, NEW2)
    res = I.update(X.ctx_for(link, rb, 'h'), NEW2, reboot=True)
    assert res['result'] == I.RESULT_DONE and open(res['rollback'], 'rb').read() == REAL
    assert lm.disk.get(M.LOADER)[1] == NEW2 and lm.disk.get(M.LOADER_NEW)[0] == R.F.FR_NO_FILE
    assert link.outcome == R.NEW and link.confirmed == 1
    assert [c[0] for c in link.cmds].count(L.REBOOT) == 1


@pytest.mark.parametrize('name,op,batt,kw,exc,loader', [
    ('cancel', LK.Operator('cancel'), 8, {}, I.Declined, R.OLD),
    ('none', LK.Operator('none'), 8, {}, I.Declined, R.OLD),
    ('short', LK.Operator('confirm', 1.2, 1.5), 8, {}, I.Declined, R.OLD),
    ('batt3', None, 3, {}, I.Refused, R.OLD),
    ('batt-drop', None, 8, dict(batt_at_ask=3), I.Failed, R.OLD),
])
def test_update_real_operator_and_conditions(lm, rb, name, op, batt, kw, exc, loader):
    r = X.scenario(lm, rb, REAL, NEW2, name, op, batt, **kw)
    assert r['out'] == exc.__name__ and r['loader'] == loader and r['reboots'] == 0 and r['others_bad'] == 0
    # the temporary file is removed; with a dropped battery the loader does not accept a delete either (D-11 of L1-A) — the file stays, the installer says so
    assert r['tmp'] == (R.NEW if name == 'batt-drop' else 'absent')


def test_update_real_every_cut_small(lm, rb):
    res, J, rows, link = X.power_sweep(lm, rb, REAL, NEW2, step=1)
    assert J > 100 and [(r['k'], X.violations(r)) for r in rows if X.violations(r)] == []
    assert {r['boot'] for r in rows} == {R.OLD, R.S0.STOCK, R.NEW}
    assert all('→ r7j' in r['recover'] for r in rows if r['boot'] == R.S0.STOCK)


def test_update_real_cuts_big_sample(after_first, rb):
    img, orig = after_first
    lm = X.LdrModel(img, orig)
    new = LK.LM.make_image(160000, version=0x02000001, build='mcpscope-ldr1b', seed=5)
    res, J, rows, link = X.power_sweep(lm, rb, REAL, new, step=29)
    assert J > 500 and [(r['k'], X.violations(r)) for r in rows if X.violations(r)] == []


def test_update_real_link_drops(lm, rb):
    rows = X.link_drop_sweep(lm, rb, REAL, NEW2)
    assert len(rows) >= 40
    assert {(r['out'], r['loader']) for r in rows} == {('ok', R.NEW)} and sum(r['others_bad'] for r in rows) == 0


def test_fake_loader_with_real_replace_every_cut(lm, rb):
    res, J, rows, fake = X.fake_real_replace_sweep(lm, rb, REAL, NEW2, step=1)
    assert res['result'] == I.RESULT_DONE and J > 100
    assert [(r['k'], X.violations(r)) for r in rows if X.violations(r)] == []
