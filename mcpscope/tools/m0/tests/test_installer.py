"""M0-V: installer against the fake module (HTTP) and the fake loader (USB)."""
import hashlib

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import image as IM
from mcpscope.tools.m0 import installer as I
from mcpscope.tools.m0.tests.common import OLD_ELF, PW, Rig, write_gate, write_image


@pytest.fixture
def rig(tmp_path):
    r = Rig(tmp_path)
    yield r
    r.stop()


def new_elf(rig):
    return IM.Image(rig.data).elf_sha256


# ---------------------------------------------------------------- without contacting the module
def test_dry_run_default_touches_nothing(rig):
    assert rig.run(go=False) == 0
    assert rig.factory_calls == [] and rig.mod.log == [] and rig.mod.updates == []
    assert any('dry-run' in s for s in rig.out)
    assert rig.mod.run['version'] == '0.13.11'


def test_explicit_dry_run_same(rig):
    assert rig.run('--dry-run', go=False) == 0
    assert rig.factory_calls == []


def test_go_without_rollout_env_refused(rig):
    assert rig.run(env_ok=False) == 4
    assert rig.factory_calls == [] and rig.mod.log == []


def test_go_and_dry_run_together_is_argument_error(rig):
    assert rig.run('--dry-run') == 4
    assert rig.factory_calls == []


def test_no_password_in_command_line_options(rig):
    assert rig.run('--pass=secret', go=False) == 4        # there is no such parameter (and abbreviations are disabled)
    assert rig.run('--password', 'secret', go=False) == 4
    assert rig.factory_calls == []


@pytest.mark.parametrize('over,word', [
    ({'sha256': '0' * 64}, 'no image hash'),
    ({'pins_gate': 'fail'}, 'pins_gate'),
    ({'discrepancies': 2}, 'discrepancies'),
    ({'version': '9.9.9'}, 'version in the gate record'),
    ({'exception_model_test': None}, 'exception_model_test'),
])
def test_gate_record_refusals(tmp_path, over, word):
    r = Rig(tmp_path, gate_over=over)
    try:
        for go in (False, True):
            assert r.run(go=go) == 1
        assert r.factory_calls == [] and r.mod.log == []
        assert word in r.text()
    finally:
        r.stop()


def test_gate_record_missing_file(rig):
    rig.gate_path = '/nonexistent/gate.json'
    assert rig.run() == 1 and rig.factory_calls == []


def test_gate_other_file_sum_refused(rig):
    other = write_image(str(rig.tmp / 'other.bin'), '0.14.1', seed=3)
    write_gate(rig.gate_path, other)                       # the record has a different image
    assert rig.run() == 1 and rig.mod.log == []


def test_return_target_needs_exact_r8c(rig, monkeypatch):
    assert rig.run(target='return') == 1                   # the image is not r8c
    assert rig.mod.log == []
    assert rig.run(target='m0') == 0                       # but m0 passes


def test_version_0_13_11_only_with_return(tmp_path, monkeypatch):
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)
    try:
        monkeypatch.setattr(IM, 'R8C_SHA256', hashlib.sha256(r.data).hexdigest())
        assert r.run(target='m0') == 1
        assert r.mod.log == []
    finally:
        r.stop()


# ---------------------------------------------------------------- normal flow
def test_happy_path_0_13_11_to_m0(rig):
    assert rig.run() == 0, rig.text()
    m = rig.mod
    assert m.run['elf'] == new_elf(rig) and not m.pending and m.confirms == 1
    assert m.updates == [('0.14.0', hashlib.sha256(rig.data).hexdigest())]
    rig.mod.advance(700)
    assert m.run['elf'] == new_elf(rig)                    # confirmed - no self-rollback
    # over USB - read only
    assert {c for _, c, _ in rig.loader.log} <= {L.GET_INFO, L.BATTERY}
    assert rig.loader.writes == []


def test_password_never_printed_or_journaled(rig):
    rig.run()
    assert PW not in rig.text()
    assert (rig.tmp / 'rb').exists() and list((rig.tmp / 'rb').glob('*journal.log'))


def test_password_from_keyboard_when_no_file(rig, monkeypatch):
    import os
    argv = rig.argv()
    i = argv.index('--pass-file')
    del argv[i:i + 2]
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    asked = []
    try:
        rc = I.main(argv, link_factory=lambda: rig.loader,
                    client_factory=lambda h, pw, p: __import__('mcpscope.tools.m0.modhttp', fromlist=['x']).Client('127.0.0.1', pw, rig.mod.port, 3.0),
                    out=rig.out.append, err=rig.err.append, sleep=rig.mod.advance, now=lambda: rig.mod.t,
                    getpass_fn=lambda prompt: asked.append(prompt) or PW)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK')
    assert rc == 0 and asked and PW not in rig.text()


def test_wrong_password_refused_nothing_changed(rig):
    rig.mod.password = 'other'
    assert rig.run() == 1
    assert rig.mod.updates == [] and rig.mod.run['version'] == '0.13.11'


# ---------------------------------------------------------------- step 1: refusals before sending
@pytest.mark.parametrize('setup,word', [
    (lambda r: setattr(r.loader, 'batt', 3), '(before start)'),
    (lambda r: setattr(r.mod, 'busy', True), 'busy loading'),
    (lambda r: setattr(r.mod, 'button_held', True), 'key'),
    (lambda r: setattr(r.mod, 'pins_driven', 1), 'pins_driven'),
    (lambda r: setattr(r.mod, 'reset', 0), 'reset'),
    (lambda r: (setattr(r.mod, 'pending', True), setattr(r.mod, 'pending_since', r.mod.t)), 'on trial'),
    (lambda r: setattr(r.mod, 'connected', False), 'home network'),
    (lambda r: r.mod.run.update(elf=new_elf(r)), 'already installed'),
    (lambda r: setattr(r.mod, 'chip', 'esp32s3'), 'chip'),
])
def test_step1_refusals_change_nothing(rig, setup, word):
    setup(rig)
    assert rig.run() == 1, rig.text()
    assert word in rig.text()
    assert rig.mod.updates == [] and not [e for e in rig.mod.log if e[1] == 'POST']


def test_battery_not_read_refused(rig):
    rig.loader.batt = 11                                   # outside 0…10 - "not read"
    assert rig.run() == 1 and rig.mod.updates == []


def test_loader_silent_refused_before_send(rig):
    rig.loader.down = True
    rig.loader.reconnect_fail = None
    assert rig.run() == 1 and rig.mod.updates == []


def test_module_refuses_busy_at_update(rig):
    rig.mod.busy_update = True
    assert rig.run() == 1
    assert rig.mod.updates == [] and rig.mod.run['version'] == '0.13.11'


# ---------------------------------------------------------------- check before confirmation
def _expect_selfreturn(rig, rc_expected=2, word=None):
    rc = rig.run()
    assert rc == rc_expected, rig.text()
    m = rig.mod
    assert m.confirms == 0
    assert 'self-rollback happened' in rig.text()
    assert m.run['version'] == '0.13.11' and not m.pending
    if word:
        assert word in rig.text()


@pytest.mark.parametrize('on_boot,word', [
    ({'reset': 0}, 'reset line'),
    ({'pins_driven': 1}, 'pins_driven'),
    ({'wifi_build': False}, 'applying over Wi-Fi'),
    ({'ssid': 'OTHER'}, 'not in the same network'),
    ({'connected': False}, 'not in the same network'),
])
def test_unmet_conditions_not_confirmed_and_selfreturn(rig, on_boot, word):
    rig.mod.on_boot = on_boot
    _expect_selfreturn(rig, word=word)


def test_loader_not_answering_after_boot_not_confirmed(rig):
    def kill():
        rig.loader.down = True
        rig.loader.reconnect_fail = None
    rig.mod.hook_on_boot = kill
    _expect_selfreturn(rig, word='GET_INFO')


def test_wrong_version_running_not_confirmed(rig):
    # the module "started" with something other than what was sent
    orig = rig.mod._boot_new

    def boot(img):
        orig(img)
        rig.mod.run['elf'] = 'bb' * 32
    rig.mod._boot_new = boot
    rc = rig.run()
    assert rc == 2 and rig.mod.confirms == 0


def test_return_does_not_require_wifi_apply_field(tmp_path, monkeypatch):
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)
    try:
        monkeypatch.setattr(IM, 'R8C_SHA256', hashlib.sha256(r.data).hexdigest())
        assert r.run(target='return') == 0, r.text()
        assert r.mod.run['version'] == '0.13.11' and r.mod.confirms == 1
        assert 'upd' not in r.mod.status_doc()
    finally:
        r.stop()


def test_return_blocked_when_wifi_apply_not_allowed(tmp_path, monkeypatch):
    r = Rig(tmp_path, version='0.13.11', run_version='0.14.0', m0_running=True)
    try:
        monkeypatch.setattr(IM, 'R8C_SHA256', hashlib.sha256(r.data).hexdigest())
        r.mod.wifi_build = False                           # no exception in the build: applying over Wi-Fi is not possible
        r.mod._new_model()
        assert r.run(target='return') == 1
        assert r.mod.updates == [] and r.mod.run['version'] == '0.14.0'
        assert 'not allowed' in r.text()
    finally:
        r.stop()


def test_m0_to_m0_replacement_via_exception(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        assert r.run() == 0, r.text()
        assert r.mod.run['version'] == '0.14.1' and r.mod.confirms == 1
    finally:
        r.stop()


def test_confirm_refused_selfreturn(rig):
    rig.mod.confirm_fail = True
    _expect_selfreturn(rig, word='confirmation not accepted')


def test_late_confirm_not_attempted(rig):
    # self-rollback is imminent: less than 20 s left - do not try to confirm
    rig.mod.rollback_s = 15.0
    rc = rig.run()
    assert rc == 2 and rig.mod.confirms == 0


def test_no_new_firmware_appears_waits_selfreturn(rig):
    rig.mod.boot_s = 10 ** 6                                # will not come up within the waiting time
    rig.mod.rollback_s = 300
    rc = rig.run()
    assert rc == 2 and rig.mod.confirms == 0
    assert 'did not appear' in rig.text()


# ---------------------------------------------------------------- connection drop at every step
@pytest.mark.parametrize('when', ['before', 'after', 'mid'])
def test_http_drop_at_every_request(tmp_path, when):
    probe = Rig(tmp_path / 'p')
    assert probe.run() == 0
    total = probe.mod.n
    probe.stop()
    assert total >= 8
    for n in range(1, total + 3):
        r = Rig(tmp_path / ('r%s%d' % (when, n)), faults=[(n, when)])
        try:
            rc = r.run()
            m = r.mod
            assert rc in (0, 1, 2), (n, when, r.text())
            old, new = m.run['version'] == '0.13.11', m.run['elf'] == new_elf(r)
            if rc == 0:
                assert new and not m.pending and m.confirms == 1, (n, when)
            if rc == 1:
                assert old and not m.pending, (n, when)
            # after the due time - only two allowed outcomes: the previous firmware, or the new one confirmed
            m.advance(700)
            final_new = m.run['elf'] == new_elf(r)
            assert not m.pending, (n, when)
            if final_new:
                assert m.confirms == 1, (n, when)
            else:
                assert m.run['version'] == '0.13.11', (n, when)
        finally:
            r.stop()


@pytest.mark.parametrize('drop_no', range(1, 9))
def test_usb_drop_each_request(tmp_path, drop_no):
    for when in ('before', 'after'):
        r = Rig(tmp_path / ('u%s%d' % (when, drop_no)), loader_kw={'drops': [(drop_no, when)]})
        try:
            rc = r.run()
            assert rc in (0, 1, 2)
            r.mod.advance(700)
            assert not r.mod.pending
            if r.mod.run['elf'] == new_elf(r):
                assert r.mod.confirms == 1
        finally:
            r.stop()


def test_unexpected_http_garbage_not_confirmed(rig):
    # the module answers non-JSON after start: no confirmation
    orig = rig.mod._route

    def route(method, path, n, rb):
        if path == '/api/status' and rig.mod.pending:
            return 200, b'<html>'
        return orig(method, path, n, rb)
    rig.mod._route = route
    assert rig.run() == 2 and rig.mod.confirms == 0


# ---------------------------------------------------------------- helpers
def test_image_checks():
    img = IM.Image(FM.make_image('1.0', chip='esp32c5'))
    assert IM.check_for_chip(img, 'esp32c5') == []
    assert IM.check_for_chip(img, 'esp32s3')
    assert IM.check_for_chip(img, 'esp32xx')
    assert IM.check_for_chip(IM.Image(FM.make_image('1.0', project='other')), 'esp32c5')
    with pytest.raises(IM.ImageError):
        IM.Image(b'\0' * 400)


def test_readonly_link_refuses_writes():
    from mcpscope.tools.l1.installer import Refused
    ro = I.ReadOnlyLink(object())
    with pytest.raises(Refused):
        ro.request(L.FILE_WRITE, b'x')
    with pytest.raises(Refused):
        ro.request(L.REBOOT, b'')


def test_client_repr_hides_password():
    from mcpscope.tools.m0.modhttp import Client
    assert PW not in repr(Client('h', PW))
