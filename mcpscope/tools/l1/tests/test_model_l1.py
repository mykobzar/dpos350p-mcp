"""L1-V: runs on the L0-B disk model with the real image (Zap-6, first transition, return). The image is read into memory.

The image is outside git: `patch/build/rollback/20261121-L0-disk/disk.img` of the main tree (or L1_L0_COPY). No image — tests are skipped.
Needs gcc and unicorn (`.venv`). Full sweeps — mcpscope/tools/l1/run_l1c.py; here — full for Zap-6 and the small loader,
a sample for the rest."""
import hashlib
import os
import shutil

import pytest

IMAGE = os.path.join(os.environ.get('L1_L0_COPY') or os.path.expanduser('patch/build/rollback/20261121-L0-disk'), 'disk.img')
pytest.importorskip('unicorn')
if not shutil.which('gcc'):
    pytest.skip('no gcc', allow_module_level=True)
if not os.path.isfile(IMAGE):
    pytest.skip('no L0 disk image', allow_module_level=True)

from mcpscope.tools.l1 import installer as I  # noqa: E402
from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1 import model_runs as R  # noqa: E402

NEW_S = R.SC.synth_loader(24000, 24000)
IMAGE_SHA = M.IMAGE_SHA256


@pytest.fixture()
def m():
    return R.Model(IMAGE)


@pytest.fixture()
def rb(tmp_path):
    return str(tmp_path / 'rb')


def test_image_is_the_l0_image():
    h = hashlib.sha256()
    with open(IMAGE, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    assert h.hexdigest() == IMAGE_SHA


def test_image_unchanged_after_runs(rb):
    m = R.Model(IMAGE)
    R.zap6_sweep(m, rb)
    h = hashlib.sha256(open(IMAGE, 'rb').read()).hexdigest()
    assert h == IMAGE_SHA


# ---------------------------------------------------------------- Zap-6
def test_delete_matrix_exactly_ten(m):
    mx = R.delete_matrix(m)
    allowed = {p for p, st, t, g, c in mx if st == 0}
    assert allowed == set(M.ZAP6)
    for p, st, t, gone, changed in mx:
        if st == 0:
            assert gone == [p] and not changed        # only its own file deleted, the others unchanged
        else:
            assert not gone and not changed           # a refusal touches nothing
    assert len(m.orig) == 50 and set(M.ZAP6) < set(m.orig)


def test_zap6_deletes_only_the_ten_and_every_cut_is_safe(m, rb):
    res, J, link = R.zap6_journal(m, rb)
    assert sorted(res['deleted']) == sorted(M.ZAP6) and J == 22
    assert sorted(w[2] for w in link.writes if w[0] == L.FILE_DELETE) == sorted(M.ZAP6)   # no other deletions
    assert [w for w in link.writes if w[0] != L.FILE_DELETE] == []                        # and no other writes
    assert all(v == 'absent' for v in m.deleted_state().values()) and m.others_bad() == []
    rows = [R.snapshot_row(m, k, rb) for k in range(J + 1)]
    assert [(r['k'], R.violations(r)) for r in rows if R.violations(r)] == []
    assert {r['boot'] for r in rows} == {R.OLD} and {r['touch'] for r in rows} == {R.S0.STOCK}
    assert rows[0]['present'] == 10 and rows[-1]['absent'] == 10


def test_zap6_is_resumable_and_idempotent(m, rb):
    m.disk.mount()
    for p in list(M.ZAP6)[:3]:
        st, _, _ = m.disk.cmd(L.FILE_DELETE, L.p_path(p))
        assert st == 0
    res = I.zap6(m.ctx(m.link(), rb))
    assert len(res['absent']) == 3 and len(res['deleted']) == 7
    res2 = I.zap6(m.ctx(m.link(), rb))
    assert res2['deleted'] == [] and len(res2['absent']) == 10


def test_zap6_refuses_when_device_file_differs_and_deletes_nothing(m, rb):
    m.disk.mount()
    m.disk.put('/apps/DRAW.BIN', b'x' * 100)
    link = m.link()
    with pytest.raises(I.Refused, match='DRAW'):
        I.zap6(m.ctx(link, rb))
    assert not [w for w in link.writes]


def test_zap6_refuses_low_battery_and_unknown_loader(m, rb):
    link = m.link(battery=3)
    with pytest.raises(I.Refused, match='30 %'):
        I.zap6(m.ctx(link, rb))
    assert not link.writes
    m.disk.mount()
    m.disk.put('/DPOSMCP.BIN', R.SC.synth_loader(5000, 1))
    link = m.link()
    with pytest.raises(I.Refused, match='not r7j'):
        I.zap6(m.ctx(link, rb))
    assert not link.writes


def test_zap6_leaves_extra_files(m, rb):
    m.disk.mount()
    m.disk.put('/apps/EXTRA.BIN', b'123')
    res = I.zap6(m.ctx(m.link(), rb))
    assert res['extras'] == ['/apps/extra.bin'] or [e.lower() for e in res['extras']] == ['/apps/extra.bin']
    assert m.disk.get('/apps/EXTRA.BIN')[1] == b'123'


def test_zap6_refuses_bad_l0_copy(m, rb, tmp_path):
    with pytest.raises(I.Refused, match='L0 copy'):
        I.zap6(m.ctx(m.link(), rb), copy=str(tmp_path))


# ---------------------------------------------------------------- first transition
def test_first_requires_zap6(m, rb):
    m.disk.mount()
    link = m.link(NEW_S)
    with pytest.raises(I.Refused, match='Zap-6'):
        I.install_first(m.ctx(link, rb), NEW_S, reboot=False)
    assert not link.writes


def test_first_same_commands_as_l0b_and_full_pass(m, rb):
    R.prepare_after_zap6(m, rb)
    res, J, link = R.first_journal(m, rb, NEW_S)
    ref = [(c, pl) for _, _, c, pl in R.SC.one_copy_commands(NEW_S) if c in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)]
    assert [(w[0], w[3]) for w in link.writes if w[0] in (R.F.C_FILE_WRITE, R.F.C_FILE_RENAME)] == ref
    assert res['result'] == I.RESULT_DONE and open(res['rollback'], 'rb').read() == m.old
    assert m.disk.get(M.LOADER)[1] == NEW_S and m.disk.get(M.LOADER_NEW)[0] == R.F.FR_NO_FILE


def test_first_reboot_only_after_own_check(m, rb):
    R.prepare_after_zap6(m, rb)
    m.disk.mount()
    link = m.link(NEW_S)
    res = I.install_first(m.ctx(link, rb), NEW_S, reboot=True)
    assert link.outcome == R.NEW and 'new-loader-stub' in res['after']
    assert [w[2] for w in link.writes if w[0] == L.FILE_RENAME] == ['/DPOSMCP.BIN.new']


def test_first_every_cut_small_loader(m, rb):
    res, J, rows, link = R.first_sweep(m, rb, NEW_S, step=1)
    assert [(r['k'], R.first_violations(r)) for r in rows if R.first_violations(r)] == []
    got = {r['boot'] for r in rows}
    assert got == {R.OLD, R.S0.STOCK, R.NEW}            # the worst outcome is the stock firmware
    assert all('-> ' + R.OLD in r['recover'] for r in rows if r['boot'] == R.S0.STOCK)
    assert all(r['boot'] != R.S0.BAD for r in rows)


def test_first_cuts_big_loader_sample(m, rb):
    new = R.SC.synth_loader(160000, 5)
    res, J, rows, link = R.first_sweep(m, rb, new, step=23)
    assert J > 500 and [(r['k'], R.first_violations(r)) for r in rows if R.first_violations(r)] == []


def test_first_link_drops_everywhere(m, rb):
    rows = R.link_drop_sweep(m, rb, NEW_S)
    assert len(rows) > 100
    assert {(r['out'], r['loader'], r['boot']) for r in rows} <= {('ok', R.NEW, R.NEW), ('refused', R.OLD, R.OLD),
                                                                   ('failed', R.OLD, R.OLD)}
    assert sum(r['others_bad'] for r in rows) == 0


def test_first_refuses_non_r7j_loader_on_disk(m, rb):
    R.prepare_after_zap6(m, rb)
    m.disk.put('/DPOSMCP.BIN', R.SC.synth_loader(5000, 3))
    m.disk.mount()
    link = m.link(NEW_S)
    with pytest.raises(I.Refused, match='not r7j'):
        I.install_first(m.ctx(link, rb), NEW_S, reboot=False)
    assert not link.writes


# ---------------------------------------------------------------- return
def test_return_all_restores_every_file_and_old_loader(m, rb):
    R.transition(m, rb, NEW_S)
    assert m.disk.get(M.LOADER)[1] == NEW_S
    res, J, log = R.return_journal(m, 'all')
    d = m.disk
    d.mount()
    assert d.walk('/') == m.orig                                                   # all 50 files equal the originals
    assert R.S0.boot(d, {R.OLD: m.old})[0] == R.OLD
    for p in M.ZAP6:
        assert M.sha256(d.get(p)[1]) == M.ZAP6[p]
    assert M.sha256(d.get(M.LOADER)[1]) == M.R7J_SHA256


def test_return_min_cuts_full(m, rb):
    res, J, rows = R.return_sweep(m, rb, NEW_S, 'min', step=1)
    assert J > 1000
    assert [(r['k'], R.return_violations(r)) for r in rows if R.return_violations(r)] == []
    assert {r['boot'] for r in rows} <= {R.OLD, R.S0.STOCK, R.NEW}


def test_return_all_cuts_sample(m, rb):
    res, J, rows = R.return_sweep(m, rb, NEW_S, 'all', step=41)
    assert [(r['k'], R.return_violations(r)) for r in rows if R.return_violations(r)] == []


def test_return_does_not_touch_other_files(m, rb):
    R.transition(m, rb, NEW_S)
    others_before = {p: d for p, d in m.disk.walk('/').items() if p not in M.ZAP6 and p != M.LOADER}
    R.return_journal(m, 'min')
    m.disk.mount()
    assert {p: d for p, d in m.disk.walk('/').items() if p not in M.ZAP6 and p != M.LOADER} == others_before


# ---------------------------------------------------------------- later update via LOADER_UPDATE on the fake loader over the model
def test_update_on_model_disk_every_cut(m, rb):
    res, J, rows, fake = R.update_sweep(m, rb, 24000, 24000, step=1)
    assert res['result'] == I.RESULT_DONE and J > 100
    assert [(r['k'], R.update_violations(r)) for r in rows if R.update_violations(r)] == []
    assert {r['boot'] for r in rows} == {R.OLD, R.S0.STOCK, R.NEW}
    # while the question was on the screen `.new` was not written: no disk writes between the request and the confirmation
    assert fake.writes_during_ask == 0


def test_update_decline_leaves_disk_without_changes(m, rb):
    from mcpscope.tools.l1 import fake_loader as FK
    new1 = FK.make_image('1.0.0-mid', 24000, 11)
    new2 = FK.make_image('2.0.0-new', 24000, 12)
    with pytest.raises(I.Declined):
        R.update_journal(m, rb, new1, new2, operator=FK.Operator('cancel', 2))
    d = m.disk
    d.mount()
    assert d.get(M.LOADER)[1] == new1 and d.get(M.LOADER_NEW)[0] == R.F.FR_NO_FILE


# ---------------------------------------------------------------- Z-2, S-1 on the model
def test_zap6_link_drops_everywhere_finish_in_one_run(m, rb):
    rows = R.zap6_link_drops(m, rb)
    assert len(rows) > 150
    assert {(r['out'], r['left'], r['loader']) for r in rows} == {('ok', 0, R.OLD)} and sum(r['others_bad'] for r in rows) == 0


def test_zap6_battery_drop_midway_is_not_reported_as_unchanged(m, rb, monkeypatch, capsys, tmp_path):
    """S-1: after four deletions the battery is 30 % -> code 2, the message lists what was deleted, the phrase "nothing changed" is absent."""
    m.disk.mount()
    link = R7jLinkSeq(m)
    monkeypatch.setattr(L, 'DposLink', lambda port: link)
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    rc = I.main(['zap6', '--rollback-dir', str(tmp_path / 'rb')])
    err = capsys.readouterr().err
    assert rc == 2 and I.CHANGED_PREFIX in err and '/apps/BARE.BIN' in err and 'nothing changed' not in err
    st = m.deleted_state()
    assert sum(v == 'absent' for v in st.values()) == 4 and m.others_bad() == []


def R7jLinkSeq(m):
    # BATTERY: before deletion, then before each of the four deletions — 8; before the fifth — 3
    return m.link(battery_seq=[8, 8, 8, 8, 8, 3])


# ---------------------------------------------------------------- P1-1: return on the model — a legitimate state passes, a damaged file system does not
def test_return_passes_with_doom_removed_and_screenshots_changed(m, rb):
    from mcpscope.tools.l1 import restore as RS
    R.transition(m, rb, NEW_S)
    d = m.disk
    d.mount()
    assert d.unlink('/doom/doom1.wad') == 0                       # deleted in L3 by the Zap-3 function
    d.put('/Screenshots/number_table.sys', b'x' * 1004)           # the stock firmware writes an index when taking screenshots
    d.put('/Screenshots/9.bmp', b'bmp' * 5000)
    res = RS.run(RS.ModelTarget(d), 8, 'min', apply=True, log=lambda *_: None, confirm=lambda i: RS.CONFIRM)
    assert res['result'] == 'written and verified'
    d.mount()
    assert d.get(M.LOADER)[1] == m.old and R.S0.boot(d, {R.OLD: m.old})[0] == R.OLD


def test_return_refuses_on_damaged_fat_or_directory(m, rb):
    from mcpscope.tools.l1 import restore as RS
    R.prepare_after_zap6(m, rb)
    res, J, link = R.first_journal(m, rb, NEW_S)
    d = m.disk
    fat = [k for k in range(1, J + 1) if 64 <= d.journal_sec(k - 1) <= 66]
    root = [k for k in range(1, J + 1) if d.journal_sec(k - 1) == 94 or d.journal_sec(k - 1) == 95]
    assert fat and root
    refused = 0
    for k in fat[:3] + root[:3]:
        for pat in (b'\xff' * 512, b'\0' * 512):
            d.torn(k, pat)
            d.mount()
            d.scratch_begin()
            try:
                try:
                    RS.run(RS.ModelTarget(d), 8, 'min', apply=True, log=lambda *_: None, confirm=lambda i: RS.CONFIRM)
                except RS.Refuse:
                    refused += 1
                    assert d.scratch_secs() == []             # nothing written
            finally:
                d.scratch_rollback()
                d.mount()
    assert refused >= 4
