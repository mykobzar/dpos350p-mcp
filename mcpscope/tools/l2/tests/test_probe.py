"""L2-G: `esp_ctl.py probe` — probe of the frame 9 and 10 path against the fake loader and the REAL ESP module logic (upd_logic.c via
ctypes, with flash write counters `ota_begins`/`ota_writes`/`erases`). Against the real loader — in `test_vs_real_loader.py`."""
import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2.tests.test_ctl import Rig


def flash_untouched(ld):
    u = ld.mod.upd
    return u.flash_writes == 0 and u.get('ota_begins') == 0 and u.get('erases') == 0


def no_apply_confirm(ld):
    ev = ld.events
    return not any(e in ev for e in ('apply:req', 'apply:sent', 'confirm')) and not {c for c, _, _ in ld.cmd_log} & {P.ESP_FW_APPLY, P.ESP_FW_CONFIRM}


def idle_same(ld):
    d = EL.Esp(ld, L.get_info(ld)).state()['dsu']
    return d['state'] == 0 and d['run_version'] == '0.14.2' and not ld.mod.pending


def test_probe_ok(tmp_path):
    r = Rig(tmp_path)
    assert r.run('probe') == 0, r.text()
    assert r.ld.events == ['begin:probe', 'cancel'] and no_apply_confirm(r.ld) and flash_untouched(r.ld) and idle_same(r.ld)
    assert {c for c, _, _ in r.ld.cmd_log} <= set(EL.PROBE_CMDS)
    assert 'frame 9 and 10 path verified' in r.text() and 'were not sent' in r.text()


def test_probe_on_trial_module_allowed(tmp_path):
    r = Rig(tmp_path)
    r.ld.mod.pending = True
    assert r.run('probe') == 0 and r.ld.mod.pending and flash_untouched(r.ld)


def test_dry_run_env_port(tmp_path):
    r = Rig(tmp_path)
    assert r.run('probe', go=False) == 0 and r.ld.n == 0 and 'ESP_FW_BEGIN(probe)' in r.text()
    assert r.run('probe', env=False) == 4 and r.ld.n == 0
    assert r.run('probe', '--usb-port', 'wifi') == 1 and r.ld.n == 0
    assert r.run('probe', rb=False) == 4 and r.ld.n == 0


@pytest.mark.parametrize('how', ['batt-low', 'batt-unread', 'ready-image', 'busy-fpga', 'factory', 'no-cap', 'silent'])
def test_preconditions_refuse_without_begin(tmp_path, how):
    r = Rig(tmp_path)
    ld = r.ld
    if how == 'batt-low':
        ld.batt = 3
    elif how == 'batt-unread':
        ld.batt = None
    elif how == 'ready-image':
        import zlib
        from mcpscope.tools.m0 import fake_module as FM
        img = FM.make_image('0.14.3', size=9000)
        EL.Esp(ld, L.get_info(ld)).send_image(img, zlib.crc32(img) & 0xffffffff, '0.14.3')
    elif how == 'busy-fpga':
        ld.mod.busy = True
    elif how == 'factory':
        ld.factory = True
    elif how == 'no-cap':
        ld.esp = False
    else:
        ld.mod.run['broken'] = True
    rc = r.run('probe')
    assert rc == 1, r.text()
    assert 'begin:probe' not in ld.events and no_apply_confirm(ld) and (how == 'ready-image' or flash_untouched(ld))
    if how == 'ready-image':
        assert ld.events == ['begin:full']                       # the probe did not discard the image (the probe BEGIN was not sent)


def test_begin_refused_by_module(tmp_path):
    r = Rig(tmp_path)
    ld = r.ld
    orig = ld._fw_begin
    ld._fw_begin = lambda *a: (setattr(ld.mod, 'busy', True), orig(*a))[1]
    assert r.run('probe') == 1 and 'BUSY_FPGA' in r.text()
    ld.mod.busy = False
    assert idle_same(ld) and no_apply_confirm(ld) and flash_untouched(ld)


@pytest.mark.parametrize('nth', [1, 2, 3])
def test_data_refused_by_module_each_piece(tmp_path, nth):
    r = Rig(tmp_path)
    ld = r.ld
    orig, cnt = ld._fw_data, [0]

    def data(p):
        cnt[0] += 1
        if cnt[0] == nth:
            raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'CRC', 0x100 | 8)
        return orig(p)
    ld._fw_data = data
    assert r.run('probe') == 1 and 'CRC' in r.text() and 'ESP module idle' in r.text()
    assert idle_same(ld) and no_apply_confirm(ld) and flash_untouched(ld) and ld.events[-1] == 'cancel'


def test_cancel_refused_is_exit2(tmp_path):
    r = Rig(tmp_path)
    ld = r.ld
    ld._fw_cancel = lambda: (_ for _ in ()).throw(L.DeviceError(P.ESP_FW_CANCEL, L.E_STATE, 'x', 16))
    assert r.run('probe') == 2 and 'OUTCOME NOT VERIFIED' in r.text()
    assert no_apply_confirm(ld) and flash_untouched(ld)


def test_firmware_changed_during_probe_is_reported(tmp_path):
    r = Rig(tmp_path)
    ld = r.ld
    orig = ld._fw_cancel

    def cancel():
        ld.mod.pending = True                       # the firmware is suddenly "on trial": "same firmware" is not met
        return orig()
    ld._fw_cancel = cancel
    assert r.run('probe') == 2 and 'running firmware changed' in r.text()


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_probe_link_drop_at_every_request(tmp_path, mode, die):
    z = Rig(tmp_path / 'z')
    assert z.run('probe') == 0
    total = z.ld.n
    assert total >= 8
    for k in range(1, total + 1):
        r = Rig(tmp_path / ('k%d' % k))
        ld = r.ld
        ld.drops = [(k, mode)]
        ld.reconnect_fail = None if die else 0
        rc = r.run('probe')
        assert rc in (0, 1, 2), (k, rc)
        assert not (die and rc == 0), k
        assert no_apply_confirm(ld) and flash_untouched(ld), (k, mode, die)
        assert {c for c, _, _ in ld.cmd_log} <= set(EL.PROBE_CMDS)
        # the ESP module ends up idle: after resetting reception (the fw-cancel command or its own 60 s timeout) and the firmware is the same
        ld.drops, ld.down, ld.reconnect_fail = [], False, 0
        ld.advance(70)
        d = EL.Esp(ld, L.get_info(ld)).state()['dsu']
        if d['state'] != 0:
            EL.Esp(ld, L.get_info(ld)).fw_cancel()
            d = EL.Esp(ld, L.get_info(ld)).state()['dsu']
        assert d['state'] == 0 and d['run_version'] == '0.14.2' and not ld.mod.pending, (k, mode, die)
        assert flash_untouched(ld)
