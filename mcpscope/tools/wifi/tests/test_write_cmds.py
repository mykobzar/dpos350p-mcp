"""Writes over Wi-Fi: install / remove / loader-update — result, battery before the write, question on the screen, operator refusal, TCP drop in the middle of a write.
The installers of the earlier stages are real (tools/l1, l3), the channel is a real WifiLink against the fake L4 module and fake loaders."""
import os

import pytest

from mcpscope.tools.l1 import fake_loader as F1
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL2
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3.tests import common as C3
from mcpscope.tools.wifi import cmds as K

from .fakes import PW, FakeHttp, Rig, W1Loader


@pytest.fixture(autouse=True)
def rollout(monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')


@pytest.fixture
def rig():
    made = []

    def mk(loader=None, **kw):
        r = Rig(loader=loader, **kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


@pytest.fixture(scope='module')
def rel(tmp_path_factory):
    return C3.make_release(tmp_path_factory.mktemp('rel'), seed=1, version='1.0', designs=('FAST', 'STREAM'), tmp=1)


def state(ld):
    return C3.state(ld)


def no_password_anywhere(r, rb):
    assert PW not in r.text()
    for dp, _, fs in os.walk(rb):
        for f in fs:
            assert PW.encode() not in open(os.path.join(dp, f), 'rb').read()


def inst_args(rel, rb, *extra):
    return ['install', '--name', 'MCP', '--src', rel, '--rollback-dir', str(rb)] + list(extra)


# ---------------------------------------------------------------- install
def test_install_lists_without_yes_and_writes_nothing(rig, rel, tmp_path):
    r = rig(loader=W1Loader())
    assert r.run(inst_args(rel, tmp_path / 'rb')) == K.OK
    assert 'ACTION LIST' in r.text() and 'nothing is written' in r.text()
    assert r.loader.writes == []


def test_install_over_wifi_battery_checked_before_first_write(rig, rel, tmp_path):
    r = rig(loader=W1Loader())
    assert r.run(inst_args(rel, tmp_path / 'rb', '--yes')) == K.OK, r.text()
    assert state(r.loader) == A.WHOLE
    cmds = r.relay.cmds()
    assert L.BATTERY in cmds and cmds.index(L.BATTERY) < cmds.index(L.FILE_WRITE)
    assert all(p.lower().startswith('/apps/mcp') for _, p in r.loader.writes) and r.loader.refused == []
    no_password_anywhere(r, tmp_path / 'rb')


def test_install_refused_on_low_battery_nothing_written(rig, rel, tmp_path):
    r = rig(loader=W1Loader(battery=3))
    assert r.run(inst_args(rel, tmp_path / 'rb', '--yes')) != K.OK
    assert r.loader.writes == [] and L.FILE_WRITE not in r.relay.cmds() and L.MKDIR not in r.relay.cmds()
    assert '30 %' in r.text() or 'batter' in r.text()


def test_write_commands_need_rollout_ok(rig, rel, tmp_path, monkeypatch):
    monkeypatch.delenv('DPOS_ROLLOUT_OK')
    r = rig(loader=W1Loader())
    assert r.run(inst_args(rel, tmp_path / 'rb', '--yes')) == K.ARGS
    assert 'DPOS_ROLLOUT_OK' in r.text() and r.loader.writes == []


def test_install_dry_run_never_touches_module(rig, rel, tmp_path):
    r = rig(loader=W1Loader())
    assert r.run(inst_args(rel, tmp_path / 'rb', '--dry-run'), host=False) == K.OK
    assert r.relay.connections == 0 and r.http.seen == []


def test_install_channel_not_ready_nothing_sent(rig, rel, tmp_path):
    r = rig(loader=W1Loader(), http=FakeHttp(ready_after=10 ** 6))
    assert r.run(inst_args(rel, tmp_path / 'rb', '--yes', '--wait', '6')) == K.NOTREADY
    assert r.relay.connections == 0 and r.loader.writes == []


def test_install_wrong_password_nothing_written(rig, rel, tmp_path):
    r = rig(loader=W1Loader(), relay_password='another-relay-pass')
    assert r.run(inst_args(rel, tmp_path / 'rb', '--yes')) != K.OK
    assert r.loader.writes == [] and 'another-relay-pass' not in r.text() and PW not in r.text()


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_install_tcp_drop_midway_then_resume(rig, rel, tmp_path, mode):
    """TCP drop in the middle of a write (the module then disappeared): the result is a known folder state; a retry brings it to "whole"; nothing outside /apps/MCP."""
    clean = rig(loader=W1Loader())
    assert clean.run(inst_args(rel, tmp_path / 'rbc', '--yes')) == K.OK
    total, ref_tree = clean.relay.n, clean.loader.disk.tree()
    outcomes = set()
    for k in (3, total // 3, total // 2, 2 * total // 3, total - 2):
        ld = W1Loader()
        r = rig(loader=ld, relay_kw=dict(tcp_drops=[(k, mode)], die_on_drop=True))
        rc = r.run(inst_args(rel, tmp_path / ('rb%d%s' % (k, mode)), '--yes'))
        assert rc != K.OK, k
        outcomes.add(rc)
        if rc == K.REFUSED:                                            # "nothing changed" — this must be true
            assert ld.writes == [], k
        assert all(p.lower().startswith('/apps/mcp') for _, p in ld.writes) and ld.refused == [], k
        assert PW not in r.text()
        r.start_relay(tcp_drops=[], die_on_drop=False)                 # the module is back
        r.out.clear()
        r.err.clear()
        assert r.run(inst_args(rel, tmp_path / ('rb%d%s2' % (k, mode)), '--yes')) == K.OK, (k, r.text())
        assert state(ld) == A.WHOLE and ld.disk.tree() == ref_tree, k
    assert outcomes <= {K.REFUSED, K.FAILED, K.NOTREADY}


# ---------------------------------------------------------------- remove
def installed(rig, rel, tmp_path, **kw):
    ld = W1Loader(**kw)
    r = rig(loader=ld)
    assert r.run(inst_args(rel, tmp_path / 'rbi', '--yes')) == K.OK
    ld.disk.put('/apps/MCP/CAL/%s_DEVICE.cal' % C3.CHIP, b'cal-' * 20)
    ld.cmd_log.clear()
    r.out.clear()
    r.err.clear()
    return r, ld


def rm_args(tmp_path, *extra, rb='rb'):
    return ['remove', '--name', 'MCP', '--rollback-dir', str(tmp_path / rb), '--drop-tmp'] + list(extra)


def test_remove_over_wifi_asks_on_screen_and_copies_cal_first(rig, rel, tmp_path):
    r, ld = installed(rig, rel, tmp_path, operator=FL2.Operator('confirm'))
    assert r.run(rm_args(tmp_path, '--yes')) == K.OK, r.text()
    t = r.text()
    assert 'DELETE APPLICATION' in t and 'deleted and verified' in t and 'question' in t
    assert not ld.disk.isdir('/apps/MCP')
    assert [c for c, _, _ in ld.cmd_log if c == P.APP_DELETE] == [P.APP_DELETE]            # one request with a question on the screen
    assert not [x for x in ld.log if x[1] == L.FILE_DELETE]                              # no per-file FILE_DELETE
    cmds = r.relay.cmds()
    assert cmds.index(L.BATTERY) < cmds.index(P.APP_DELETE)                              # battery before the write
    cp = [d for d in os.listdir(tmp_path / 'rb') if d.endswith('MCP-CAL')]
    assert cp and os.listdir(tmp_path / 'rb' / cp[0])                                    # copy of CAL/ on the PC
    no_password_anywhere(r, tmp_path / 'rb')


def test_remove_operator_declines_nothing_deleted(rig, rel, tmp_path):
    r, ld = installed(rig, rel, tmp_path, operator=FL2.Operator('cancel'))
    assert r.run(rm_args(tmp_path, '--yes')) == K.DECLINED
    assert ld.disk.isdir('/apps/MCP') and state(ld) == A.WHOLE


def test_remove_operator_silent_nothing_deleted(rig, rel, tmp_path):
    r, ld = installed(rig, rel, tmp_path, operator=FL2.Operator('none'))
    assert r.run(rm_args(tmp_path, '--yes')) == K.DECLINED
    assert ld.disk.isdir('/apps/MCP')


def test_remove_low_battery_no_app_delete_sent(rig, rel, tmp_path):
    r, ld = installed(rig, rel, tmp_path)
    ld.batt = 3
    assert r.run(rm_args(tmp_path, '--yes')) != K.OK
    assert P.APP_DELETE not in r.relay.cmds() and ld.disk.isdir('/apps/MCP')


def test_remove_without_yes_is_listing_only(rig, rel, tmp_path):
    r, ld = installed(rig, rel, tmp_path)
    assert r.run(rm_args(tmp_path)) == K.OK
    assert 'ACTION LIST' in r.text() and P.APP_DELETE not in r.relay.cmds() and ld.disk.isdir('/apps/MCP')


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_remove_tcp_drop_at_app_delete(rig, rel, tmp_path, mode):
    """Drop on APP_DELETE itself: "before" — the folder is intact, a retry asks again and deletes; "after" (answer lost) — the folder is gone, a retry says "nothing to delete"."""
    probe, _ = installed(rig, rel, tmp_path / 'z', operator=FL2.Operator('confirm'))
    probe.start_relay()
    assert probe.run(rm_args(tmp_path / 'z', '--yes')) == K.OK
    k = probe.relay.cmds().index(P.APP_DELETE) + 1                  # number of the APP_DELETE request in the run (new module numbering from 1)
    r, ld = installed(rig, rel, tmp_path / 'q', operator=FL2.Operator('confirm'))
    r.start_relay(tcp_drops=[(k, mode)], die_on_drop=True)
    rc = r.run(rm_args(tmp_path, '--yes'))
    assert rc != K.OK, r.text()
    assert ld.disk.isdir('/apps/MCP') == (mode == 'before')
    assert PW not in r.text()
    r.start_relay(tcp_drops=[], die_on_drop=False)                   # the module is back
    r.out.clear()
    r.err.clear()
    assert r.run(rm_args(tmp_path, '--yes', rb='rb2')) == K.OK, r.text()
    assert not ld.disk.isdir('/apps/MCP')
    assert ('does not exist: nothing to delete' in r.text()) == (mode == 'after')


# ---------------------------------------------------------------- loader-update (l1)
OLD = F1.make_image('1.0.0-old', 6000, 1)
NEW = F1.make_image('2.0.0-new', 9000, 2)


def l1_rig(rig, monkeypatch, tmp_path, operator=None, **rk):
    clock = F1.Clock()
    st = F1.MemStorage({M.LOADER: OLD})
    fake = F1.FakeLoader(st, clock, operator or F1.Operator('confirm', 0.0))
    monkeypatch.setattr('time.sleep', lambda dt: clock.sleep(dt))
    monkeypatch.setattr('time.monotonic', lambda: clock())
    r = rig(loader=fake, relay_kw=rk)
    tmp_path.mkdir(parents=True, exist_ok=True)
    f = tmp_path / 'new.bin'
    f.write_bytes(NEW)
    return r, fake, st, str(f)


def up_args(f, tmp_path, *extra, rb='rb'):
    return ['loader-update', '--new', f, '--rollback-dir', str(tmp_path / rb)] + list(extra)


def test_loader_update_over_wifi(rig, monkeypatch, tmp_path):
    r, fake, st, f = l1_rig(rig, monkeypatch, tmp_path)
    assert r.run(up_args(f, tmp_path)) == K.OK, r.text()
    assert st.data(M.LOADER) == NEW and st.data(M.LOADER_NEW) is None and fake.reboots == 1
    assert 'question' in r.text() and 0x0520 in r.relay.cmds()
    assert os.listdir(tmp_path / 'rb')                                                    # the previous file — on the PC
    no_password_anywhere(r, tmp_path / 'rb')


def test_loader_update_operator_declines(rig, monkeypatch, tmp_path):
    r, fake, st, f = l1_rig(rig, monkeypatch, tmp_path, operator=F1.Operator('cancel', 1.0))
    assert r.run(up_args(f, tmp_path)) == K.DECLINED
    assert st.data(M.LOADER) == OLD and st.data(M.LOADER_NEW) is None


def test_loader_update_dry_run_offline(rig, monkeypatch, tmp_path):
    r, fake, st, f = l1_rig(rig, monkeypatch, tmp_path)
    assert r.run(up_args(f, tmp_path, '--dry-run'), host=False) == K.OK
    assert r.relay.connections == 0 and st.data(M.LOADER) == OLD


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_loader_update_tcp_drop_midway_loader_whole(rig, monkeypatch, tmp_path, mode):
    r0, f0, st0, f = l1_rig(rig, monkeypatch, tmp_path)
    assert r0.run(up_args(f, tmp_path)) == K.OK
    total = r0.relay.n
    for k in (2, total // 3, total // 2, 2 * total // 3, total - 2):
        r, fake, st, f = l1_rig(rig, monkeypatch, tmp_path / ('k%d%s' % (k, mode)), tcp_drops=[(k, mode)], die_on_drop=True)
        rc = r.run(up_args(f, tmp_path / ('k%d%s' % (k, mode))))
        cur = st.data(M.LOADER)
        assert cur in (OLD, NEW), (k, rc)                                              # the loader is intact: old or new, not a mix and not empty
        assert PW not in r.text()
        r.start_relay(tcp_drops=[], die_on_drop=False)
        r.out.clear()
        for _ in range(2):                  # time passes without the PC too: the question on the screen (if shown) is settled by the operator/60 s timeout and the replacement, if any, is finished —
            fake.clock.sleep(70.0)          # before that the loader write is "busy" (per the loader spec); the fake loader counts time by requests
            fake._tick()
        rc2 = r.run(up_args(f, tmp_path / ('k%d%s' % (k, mode)), rb='rb2'))     # another folder: the same one-second timestamp — the installer does not overwrite copies
        assert st.data(M.LOADER) == NEW and st.data(M.LOADER_NEW) is None, (k, rc, rc2, r.text())
