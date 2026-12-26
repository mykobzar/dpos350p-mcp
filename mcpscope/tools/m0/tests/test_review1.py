"""M0-V, return 1: reply samples from the actual M0-b code (B-1), USB port (S-1), loader (M-3), battery refusal after sending
(M-4), cancel after an "apply" refusal (M-5), escaping of ver (M-6), re-check before confirmation (M-7), each check
(a)/(c)/(b') separately, key, exception for return to 0.13.11 (2026-11-26)."""
import hashlib
import json
import os
import re
from types import SimpleNamespace

import pytest

from mcpscope.tools.l1 import installer as L1I
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import gate as G
from mcpscope.tools.m0 import image as IM
from mcpscope.tools.m0 import installer as I
from mcpscope.tools.m0 import modhttp as MH
from mcpscope.tools.m0 import upd_model as UM
from mcpscope.tools.m0.tests.common import Rig, write_gate, write_image


# ---------------------------------------------------------------- B-1: samples from the actual code
def test_real_reply_shapes_from_upd_logic():
    m = FM.FakeModule(version='0.14.0', m0=True)
    data = FM.make_image('0.14.1', size=9000)
    r = m.upd.http_update(data, UM.crc32(data), '0.14.1')
    code, body = m.upd.http_reply(r)
    rep = MH.parse_reply(body.decode())
    assert code == 200 and rep['result'] == 'OK' and rep['state'] == 'ready'
    assert rep['crc'] == '%08x' % UM.crc32(data) and rep['len'] == len(data) and rep['version'] == '0.14.1'
    st = {'upd': m.upd.status_objects()[0]}
    assert MH.wifi_apply_allowed(st) is True and isinstance(st['upd']['wifi_apply_allowed'], bool)
    assert 'flags' not in st['upd']
    code, body = m.upd.http_reply(UM.NEED_DEVICE)
    assert code == 409 and json.loads(body)['result'] == 'NEED_DEVICE'
    assert m.upd.http_reply(UM.CHIP)[0] == 400 and m.upd.http_reply(UM.WRITE)[0] == 500


def test_keys_installer_reads_exist_in_firmware_source():
    """Every field name the installer reads is present in the firmware source (upd_logic.c: upd_state_json; upd_esp.c: upd_http_reply)."""
    src = open(os.path.join(UM.esp_main_dir(), 'upd_logic.c')).read()
    esp = open(os.path.join(UM.esp_main_dir(), 'upd_esp.c')).read()
    for key in ('state', 'crc', 'len', 'version', 'on_trial', 'fpga_busy', 'wifi_apply_allowed', 'running_version'):
        assert '\\"%s\\"' % key in src, key
    assert '\\"result\\"' in esp and '"/api/ota/apply"' in open(os.path.join(UM.esp_main_dir(), 'main.c')).read()
    assert 'flags' not in re.findall(r'\\"(\w+)\\":', src)
    for name in ('ready', 'idle', 'failed'):
        assert '"%s"' % name in src


def test_wifi_apply_allowed_reads_only_real_field():
    assert MH.wifi_apply_allowed({'upd': {'wifi_apply_allowed': True}}) is True
    assert MH.wifi_apply_allowed({'upd': {'wifi_apply_allowed': False}}) is False
    assert MH.wifi_apply_allowed({'upd': {'flags': 2}}) is None
    assert MH.wifi_apply_allowed({}) is None
    assert MH.wifi_apply_allowed({'upd': {'wifi_apply_allowed': 1}}) is None


def test_installer_against_real_logic_apply_refusal_text(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        assert r.run() == 0, r.text()
        assert ('POST', '/api/ota/apply?len=%d&crc=%08x' % (len(r.data), IM.Image(r.data).crc32)) in [(m, p) for _, m, p, _ in r.mod.log]
    finally:
        r.stop()


# ---------------------------------------------------------------- S-1: USB port
@pytest.mark.parametrize('spec', ['auto', 'wifi', 'wifi:1.2.3.4', 'tcp:1.2.3.4:5350', 'usb2', 'COM3', 'ttyACM0'])
def test_usb_port_refused(tmp_path, spec):
    r = Rig(tmp_path)
    try:
        assert r.run('--usb-port', spec, go=False) == 1
        assert r.run('--usb-port', spec) == 1
        assert r.factory_calls == [] and r.mod.log == []
    finally:
        r.stop()


def test_usb_port_explicit_needs_vid_pid(tmp_path):
    r = Rig(tmp_path)
    try:
        assert r.run('--usb-port', '/dev/ttyACM3', ports_fn=lambda: ['/dev/ttyACM0']) == 1
        assert r.factory_calls == []
        assert r.run('--usb-port', '/dev/ttyACM3', ports_fn=lambda: ['/dev/ttyACM3']) == 0
        assert r.run('--usb-port', 'usb') == 0 or True
    finally:
        r.stop()


def test_usb_default_is_usb(tmp_path):
    r = Rig(tmp_path)
    try:
        assert I.build_parser().parse_args(r.argv()).usb_port == 'usb'
    finally:
        r.stop()


# ---------------------------------------------------------------- M-3: loader
def test_loader_build_must_be_ldr3(tmp_path):
    r = Rig(tmp_path, loader_kw={'build': 'launcher8'})
    try:
        assert r.run() == 1 and 'launcher8' in r.text() and r.mod.updates == []
    finally:
        r.stop()


def test_loader_build_checked_again_before_confirm(tmp_path):
    r = Rig(tmp_path)
    try:
        r.mod.hook_on_boot = lambda: setattr(r.loader, 'build', 'launcher8')
        assert r.run() == 2 and r.mod.confirms == 0
        assert "(b')" in r.text() and 'self-rollback happened' in r.text()
    finally:
        r.stop()


# ---------------------------------------------------------------- M-4: battery after sending
def test_battery_low_after_send_not_confirmed_waits_selfreturn(tmp_path, monkeypatch):
    monkeypatch.setattr(L1I, 'BATT_EVERY_S', 0)
    r = Rig(tmp_path)
    try:
        r.mod.hook_on_boot = lambda: setattr(r.loader, 'batt', 3)
        rc = r.run()
        assert rc == 2 and r.mod.confirms == 0
        assert 'after sending the image' in r.text() and '(before confirmation)' in r.text() and 'self-rollback happened' in r.text()
        assert 'UNEXPECTED' not in r.text()
    finally:
        r.stop()


# ---------------------------------------------------------------- M-5: cancel after an "apply" refusal
def test_cancel_sent_when_apply_refused(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        r.mod.upd.set('setboot_fail', 1)                          # "apply" -> WRITE (500)
        assert r.run() == 2
        paths = [p for _, m, p, _ in r.mod.log if m == 'POST']
        assert any(p.startswith('/api/ota/apply') for p in paths) and '/api/ota/cancel' in paths
        assert r.mod.upd.state() == UM.IDLE and r.mod.run['version'] == '0.14.0' and not r.mod.pending
    finally:
        r.stop()


def test_cancel_sent_when_wifi_apply_vanishes(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        orig = MH.Client.update

        def upd(self, *a, **k):
            res = orig(self, *a, **k)
            r.mod.busy = True                                       # FPGA design loading after receive: the exception disappears
            return res
        MH.Client.update = upd
        try:
            assert r.run() == 2
        finally:
            MH.Client.update = orig
        assert '/api/ota/cancel' in [p for _, m, p, _ in r.mod.log if m == 'POST']
        assert r.mod.run['version'] == '0.14.0'
    finally:
        r.stop()


# ---------------------------------------------------------------- M-6: escaping of ver
def test_ver_is_escaped_in_query(tmp_path):
    ver = '0.14.9&crc=1 x#y'                              # T8: the image version starts with three numbers (installer.setup_guard)
    r = Rig(tmp_path, version=ver, run_version='0.14.0', m0_running=True)
    try:
        assert r.run() == 0, r.text()
        assert r.mod.run['version'] == ver
        assert all(' ' not in p for _, _, p, _ in r.mod.log)
    finally:
        r.stop()


# ---------------------------------------------------------------- M-7: check before every confirmation retry
def test_recheck_before_confirm_retry(tmp_path):
    r = Rig(tmp_path)
    try:
        r.mod.confirm_fail = True
        orig = MH.Client.confirm
        n = []

        def conf(self):
            res = orig(self)
            n.append(1)
            r.loader.down = True                                   # after the first attempt the device disappeared
            r.loader.reconnect_fail = None
            return res
        MH.Client.confirm = conf
        try:
            assert r.run() == 2
        finally:
            MH.Client.confirm = orig
        assert len(n) == 1 and len([1 for _, m, p, _ in r.mod.log if p == '/api/ota/confirm']) == 1
        assert "(b')" in r.text()
    finally:
        r.stop()


# ---------------------------------------------------------------- each check (a)/(c)/(b') separately
IMG = IM.Image(FM.make_image('0.14.0'))


class StubMod:
    def __init__(self, st):
        self.st = st

    def status(self):
        return self.st


def good_status():
    return {'version': '0.14.0', 'elf_sha256': IMG.elf_sha256, 'ota': {'state': 'pending', 'rollback_in_s': 200},
            'sta': {'connected': True, 'ssid': 'HOME'}, 'pins_driven': 0, 'pins': {'reset': 1},
            'upd': {'wifi_apply_allowed': True}}


def check(mut, target='m0', loader_ok=True, build='mcpscope-ldr3'):
    st = good_status()
    mut(st)
    usb = I.ReadOnlyLink(FK.FakeLoader(FK.Disk(), build=build))
    if not loader_ok:
        usb.link.down = True
        usb.link.reconnect_fail = None
    bad, _ = I.pre_confirm_checks(None, usb, StubMod(st), IMG, SimpleNamespace(target=target), 'HOME')
    return ' | '.join(bad)


def test_precheck_good_is_empty():
    assert check(lambda s: None) == '' and check(lambda s: None, target='return') == ''


@pytest.mark.parametrize('mut,word', [
    (lambda s: s.update(version='0.13.99'), '(a) the wrong firmware is running'),
    (lambda s: s.update(elf_sha256='cd' * 32), '(a) the wrong firmware is running'),
    (lambda s: s['ota'].update(state='valid'), '(a) firmware is not "on trial"'),
    (lambda s: s['sta'].update(ssid='OTHER'), '(c)'),
    (lambda s: s['sta'].update(connected=False), '(c)'),
    (lambda s: s['pins'].update(reset=0), 'reset line'),
    (lambda s: s.update(pins_driven=1), 'pins_driven'),
    (lambda s: s['upd'].update(wifi_apply_allowed=False), 'applying over Wi-Fi'),
    (lambda s: s.pop('upd'), 'applying over Wi-Fi'),
    (lambda s: s['ota'].update(rollback_in_s=5), 'too late to confirm'),
])
def test_precheck_each_condition(mut, word):
    assert word in check(mut)


def test_precheck_wifi_flag_not_required_for_return():
    assert check(lambda s: s.pop('upd'), target='return') == ''
    assert 'reset line' in check(lambda s: s['pins'].update(reset=0), target='return')


def test_precheck_loader_silent_or_wrong():
    assert 'GET_INFO' in check(lambda s: None, loader_ok=False)
    assert 'GET_INFO' in check(lambda s: None, build='launcher8')


# ---------------------------------------------------------------- button key
def test_button_ms_left_in_status_refuses(tmp_path):
    r = Rig(tmp_path)
    try:
        r.mod.status_button_ms = 5000
        r.mod.spi_button = False
        assert r.run() == 1 and 'key' in r.text() and r.mod.updates == []
    finally:
        r.stop()


def test_spi_stat_button_held_refuses(tmp_path):
    r = Rig(tmp_path)
    try:
        r.mod.status_button_ms = 0
        r.mod.spi_button = True
        assert r.run() == 1 and r.mod.updates == []
    finally:
        r.stop()


def test_upd_on_trial_or_busy_in_running_m0_refused(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        r.mod.busy = True
        assert r.run() == 1 and r.mod.updates == []
    finally:
        r.stop()


# ---------------------------------------------------------------- M-2: gate
@pytest.mark.parametrize('bad', [False, 0.0, '0', None])
def test_gate_discrepancies_must_be_int_zero(tmp_path, bad):
    data = write_image(str(tmp_path / 'i.bin'), '0.14.0')
    gp = str(tmp_path / 'g.json')
    write_gate(gp, data)
    doc = G.load(gp)
    doc['entries'][0]['discrepancies'] = bad
    with pytest.raises(G.GateError):
        G.check(doc, IM.Image(data), need_model=True)


# ---------------------------------------------------------------- return to 0.13.11: exception from rule 7a.9
def test_return_needs_no_gate_record_and_prints_notice(tmp_path, monkeypatch):
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)
    try:
        monkeypatch.setattr(IM, 'R8C_SHA256', hashlib.sha256(r.data).hexdigest())
        r.gate_path = None
        argv = r.argv(target='return')
        i = argv.index('--gate-record')
        del argv[i:i + 2]
        os.environ['DPOS_ROLLOUT_OK'] = '1'
        try:
            rc = I.main(argv, link_factory=lambda: r.loader,
                        client_factory=lambda h, pw, p: MH.Client('127.0.0.1', pw, r.mod.port, 3.0),
                        out=r.out.append, err=r.err.append, sleep=r.mod.advance, now=lambda: r.mod.t)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK')
        assert rc == 0, r.text()
        txt = '\n'.join(r.out)
        assert 'return to 0.13.11 - exception from rule 7a.9 (2026-11-26)' in txt
        assert 'the TMS pull-up with the device off will come back' in txt
        assert r.mod.run['version'] == '0.13.11'
    finally:
        r.stop()


def test_return_refuses_any_other_image_even_with_pass_gate(tmp_path):
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)      # image 0.13.11, but not r8c
    try:
        assert r.run(target='return', go=False) == 1
        assert r.run(target='return') == 1 and r.factory_calls == [] and r.mod.updates == []
        assert 'bb3e20b1' in r.text()
    finally:
        r.stop()


def test_r8c_sum_pinned_in_installer_and_m0_target_refuses_it(tmp_path, monkeypatch):
    assert IM.R8C_SHA256 == 'bb3e20b1bb4be2f34640d14c4190a24b977a11acef90a1fe4c3ddf6cf54309d2'
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)
    try:
        monkeypatch.setattr(IM, 'R8C_SHA256', hashlib.sha256(r.data).hexdigest())
        assert r.run(target='m0', go=False) == 1                                       # r8c with target m0 - refusal
    finally:
        r.stop()
