"""Review of L2-G: own refusal/link-drop scenarios for esp_ctl probe (not the author's code)."""
import zlib
import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_ctl as EC
from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2.tests.test_ctl import Rig
from mcpscope.tools.m0 import upd_model as UM


def flash0(ld):
    u = ld.mod.upd
    return all(u.get(k) == 0 for k in ('ota_begins', 'ota_writes', 'erases', 'setboots', 'marks', 'ota_ends', 'restarts'))


def test_flag_lost_in_transit_no_flash(tmp_path, monkeypatch):
    """The "probe" flag is lost (request corruption): the ESP module is in RX; the command sends no chunk, cancels; flash untouched."""
    orig = P.pack_fw_begin
    monkeypatch.setattr(P, 'pack_fw_begin', lambda ln, crc, fl=0, ver='': orig(ln, crc, 0, ver))
    r = Rig(tmp_path)
    rc = r.run('probe')
    assert rc == 1, r.text()
    assert P.ESP_FW_DATA not in {c for c, _, _ in r.ld.cmd_log}
    assert r.ld.events == ['begin:full', 'cancel'] and flash0(r.ld)


def test_synthetic_image_rejected_as_real():
    """Defence in depth: a synthetic probe image sent WITHOUT the flag is rejected before ota_begin (head_check: not 0xE9)."""
    data = EI.probe_data()
    assert data[0] != 0xE9 and len(data) == 8192 <= 65536
    ld = Rig.__new__(Rig)
    from mcpscope.tools.l2 import fake_loader as FL
    lo = FL.FakeLoaderL2()
    u = lo.mod.upd
    crc = zlib.crc32(data) & 0xffffffff
    assert u.begin(1, len(data), crc, 0, '') == 0
    assert u.piece(1, len(data), 0, crc, data[:4064]) == UM.IMAGE
    assert u.get('ota_begins') == 0 and u.get('erases') == 0 and u.get('ota_writes') == 0


def test_abandoned_probe_times_out_then_rerun(tmp_path):
    """Link drop after BEGIN forever → after 60 s the ESP module itself goes FAILED(TIMEOUT); a repeated probe passes, flash untouched."""
    r = Rig(tmp_path / 'a')
    ld = r.ld
    EL.Esp(ld, L.get_info(ld)).fw_begin(8192, 1, True)
    ld.advance(70)
    d = EL.Esp(ld, L.get_info(ld)).state()['dsu']
    assert d['state'] == P.M_FAILED
    assert r.run('probe') == 0, r.text()
    assert flash0(ld) and EL.Esp(ld, L.get_info(ld)).state()['dsu']['state'] == 0


def test_probe_ok_leftover_then_probe(tmp_path):
    r = Rig(tmp_path)
    ld = r.ld
    data = EI.probe_data()
    EL.Esp(ld, L.get_info(ld)).send_image(data, zlib.crc32(data) & 0xffffffff, '', True)
    assert EL.Esp(ld, L.get_info(ld)).state()['dsu']['state'] == P.M_PROBE_OK
    assert r.run('probe') == 0 and flash0(ld)


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_on_trial_drop_everywhere_never_confirms(tmp_path, mode):
    """ESP module on trial (pending): link drop at every request — confirmation not sent, pending stays, flash untouched."""
    z = Rig(tmp_path / 'z')
    z.ld.mod.pending = True
    assert z.run('probe') == 0
    for k in range(1, z.ld.n + 1):
        r = Rig(tmp_path / ('k%d' % k))
        r.ld.mod.pending = True
        r.ld.drops = [(k, mode)]
        r.ld.reconnect_fail = None
        rc = r.run('probe')
        assert rc in (1, 2), (k, rc)
        assert r.ld.mod.pending and flash0(r.ld) and 'confirm' not in r.ld.events
        assert {c for c, _, _ in r.ld.cmd_log} <= set(EL.PROBE_CMDS)


def test_allowlink_blocks_apply_confirm_restart():
    from mcpscope.tools.l1.installer import Refused
    from mcpscope.tools.l2 import fake_loader as FL
    lo = FL.FakeLoaderL2()
    a = EL.AllowLink(lo, EL.PROBE_CMDS)
    for c in (P.ESP_FW_APPLY, P.ESP_FW_CONFIRM, P.ESP_RESTART, P.ESP_NET_SET, P.ESP_NET_FORGET, L.FILE_WRITE):
        with pytest.raises(Refused):
            a.request(c, b'')
    assert lo.n == 0


def test_password_not_requested(tmp_path):
    r = Rig(tmp_path)
    assert r.run('probe') == 0 and r.getpass_calls == []
