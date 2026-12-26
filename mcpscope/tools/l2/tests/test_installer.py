"""L2-V: installer of the ESP module firmware through the loader (esp_installer) against the fake loader and the REAL ESP module logic (upd_logic.c)."""
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2.tests.common import Rig, write_gate, write_image


def codes(r):
    return [c for c, _, _ in r.loader.cmd_log]


def assert_safe_end(r):
    """Invariant: after any outcome the ESP module runs the previous firmware or the new CONFIRMED one; it never stays "on trial" forever."""
    m = r.settle()
    assert not m.pending, 'the ESP module stayed on trial'
    if m.run['version'] == '0.14.3':
        assert m.confirms == 1
    else:
        assert m.run['version'] == '0.14.2' and m.confirms == 0


def only_allowed_commands(r):
    got = {c for c, _, _ in r.loader.cmd_log}
    assert got <= set(EI.EL.INSTALL_CMDS), got
    assert not {w[0] for w in r.loader.writes if w[0] in ('write', 'delete', 'rename', 'mkdir')}


# ---------------------------------------------------------------- success
def test_happy_path(tmp_path):
    r = Rig(tmp_path)
    assert r.run() == 0
    m = r.mod
    assert m.run['version'] == '0.14.3' and not m.pending and m.confirms == 1
    assert r.loader.events[0] == 'begin:full' and 'apply:sent' in r.loader.events
    i = r.loader.events.index('apply:sent')
    assert r.loader.events[i + 1:] == ['begin:probe', 'cancel', 'confirm']                  # probe of the frame 9 and 10 path — before confirmation
    only_allowed_commands(r)
    t = r.text()
    assert 'MODULE FIRMWARE UPDATE' in t and 'probe of the frame 9 and 10 path passed' in t and 'confirmed' in t
    assert list((tmp_path / 'rb').glob('*-esp-install-journal.log'))


def test_probe_writes_nothing_to_flash(tmp_path):
    r = Rig(tmp_path)
    r.run()
    # an ESP module that accepted the new firmware has a new write counter; we check on the previous one: the probe on the MODEL of the old firmware does not write to flash
    import zlib
    old = FL.make_module('0.14.3')
    ld = FL.FakeLoaderL2(module=old)
    e = EI.EL.Esp(ld, L.get_info(ld))
    p = EI.probe_data()
    e.send_image(p, zlib.crc32(p) & 0xffffffff, '', True)
    e.fw_cancel()
    assert old.upd.get('ota_begins') == 0 and old.upd.flash_writes == 0 and old.upd.get('erases') == 0


# ---------------------------------------------------------------- before accessing the device
def test_dry_run_default_touches_nothing(tmp_path):
    r = Rig(tmp_path)
    assert r.run(go=False) == 0
    assert r.factory_calls == 0 and r.loader.n == 0 and r.loader.nframes == 0
    assert 'LIST OF ACTIONS' in r.text() and 'did not access the device' in r.text()
    assert r.run('--dry-run', go=False) == 0 and r.factory_calls == 0


def test_go_needs_env(tmp_path):
    r = Rig(tmp_path)
    assert r.run(env_ok=False) == 4
    assert r.factory_calls == 0 and r.loader.n == 0 and 'DPOS_ROLLOUT_OK' in r.text()


def test_go_and_dry_run_together_is_arg_error(tmp_path):
    r = Rig(tmp_path)
    assert r.run('--dry-run') == 4 and r.loader.n == 0


@pytest.mark.parametrize('port', ['auto', 'wifi', 'tcp:1.2.3.4:80', 'usb2', 'COM3', '/dev/ttyUSB9'])
def test_port_policy(tmp_path, port):
    r = Rig(tmp_path)
    assert r.run('--usb-port', port, ports_fn=lambda: ['/dev/ttyACM0']) == 1
    assert r.loader.n == 0 and r.factory_calls == 0


def test_port_explicit_ok(tmp_path):
    r = Rig(tmp_path)
    assert r.run('--usb-port', '/dev/ttyACM0', ports_fn=lambda: ['/dev/ttyACM0']) == 0
    r2 = Rig(tmp_path / 'b')
    assert r2.run('--usb-port', 'usb') == 0


def test_rollback_dir_must_be_absolute(tmp_path):
    r = Rig(tmp_path)
    a = r.argv()
    a[a.index('--rollback-dir') + 1] = 'rel'
    assert EI.main(a, link_factory=lambda: r.loader, out=r.out.append, err=r.err.append) == 4 and r.loader.n == 0


@pytest.mark.parametrize('how', ['no-record-arg', 'no-entry', 'other-sha', 'gate-fail', 'discrepancy', 'version', 'not-image', 'project', 'big-version'])
def test_pc_checks_refuse_before_device(tmp_path, how):
    r = Rig(tmp_path)
    a = r.argv()
    if how == 'no-record-arg':
        i = a.index('--gate-record')
        del a[i:i + 2]
    elif how == 'no-entry':
        write_gate(r.gate_path, b'other image')
    elif how == 'other-sha':
        write_gate(r.gate_path, r.data, sha256='0' * 64)
    elif how == 'gate-fail':
        write_gate(r.gate_path, r.data, pins_gate='fail')
    elif how == 'discrepancy':
        write_gate(r.gate_path, r.data, discrepancies=1)
    elif how == 'version':
        write_gate(r.gate_path, r.data, version='9.9.9')
    elif how == 'not-image':
        open(r.img_path, 'wb').write(b'x' * 1000)
    elif how == 'project':
        r.data = write_image(r.img_path, '0.14.3', project='other')
        write_gate(r.gate_path, r.data)
    elif how == 'big-version':
        r.data = write_image(r.img_path, 'v' * 32)
        write_gate(r.gate_path, r.data)
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    try:
        rc = EI.main(a, link_factory=lambda: r.loader, out=r.out.append, err=r.err.append, sleep=r.loader.advance, now=lambda: r.loader.t)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK')
    assert rc == 1 and r.loader.n == 0 and r.loader.nframes == 0


def test_gate_entry_without_model_flag_is_enough(tmp_path):
    r = Rig(tmp_path, gate_over={'exception_model_test': None})
    assert r.run() == 0


# ---------------------------------------------------------------- step 1: refusals without changes
@pytest.mark.parametrize('how', ['no-bit19', 'r7j', 'batt-low', 'batt-unread', 'on-trial', 'fpga-busy', 'key', 'outputs', 'reset-low', 'silent', 'same-image',
                                 'factory', 'busy', 'proto2'])
def test_step1_refusals_change_nothing(tmp_path, how):
    r = Rig(tmp_path)
    ld, m = r.loader, r.mod
    if how == 'no-bit19':
        ld.esp = False
    elif how == 'r7j':
        ld.build = 'launcher8'
    elif how == 'batt-low':
        ld.batt = 3
    elif how == 'batt-unread':
        ld.batt = None
    elif how == 'on-trial':
        m.pending = True
    elif how == 'fpga-busy':
        m.busy = True
    elif how == 'key':
        ld.key_pressed = True
    elif how == 'outputs':
        ld.line_outputs = 1 << 4
    elif how == 'reset-low':
        ld.line_levels = 0
    elif how == 'silent':
        ld.mute = True
    elif how == 'same-image':
        r.data = m.old_image
        open(r.img_path, 'wb').write(r.data)
        write_gate(r.gate_path, r.data, version='0.14.2')
    elif how == 'factory':
        ld.factory = True
    elif how == 'busy':
        ld.busy_other = True
    elif how == 'proto2':
        orig = ld._exec

        def ex(cmd, p):
            o = bytearray(orig(cmd, p))
            if cmd == L.GET_INFO:
                o[0] = 2
            return bytes(o)
        ld._exec = ex
    rc = r.run()
    assert rc == 1, r.text()
    assert 'apply:sent' not in ld.events and 'confirm' not in ld.events
    assert m.run['version'] == '0.14.2' and m.pending == (how == 'on-trial') and m.confirms == 0
    assert not any(c in (P.ESP_FW_DATA, P.ESP_FW_APPLY, P.ESP_FW_CONFIRM) for c in codes(r))
    only_allowed_commands(r)


# ---------------------------------------------------------------- question on the screen: refusal, silence, condition
def test_operator_declines(tmp_path):
    r = Rig(tmp_path, operator=FL.Operator('cancel', delay=1.0))
    assert r.run() == 3
    assert r.mod.run['version'] == '0.14.2' and not r.mod.pending and 'apply:sent' not in r.loader.events
    assert 'the operator refused' in r.text() and 'not replaced' in r.text()
    assert_safe_end(r)
    # the question is not repeated: the same image — loader refusal (detail 26), without a new question
    r.out.clear(), r.err.clear()
    assert r.run() == 1
    assert P.DETAIL[26] in r.text() and r.loader.q is None


def test_operator_silent_60s(tmp_path):
    r = Rig(tmp_path, operator=FL.Operator('none'))
    assert r.run() == 3
    assert 'did not answer within 60 s' in r.text() and r.mod.run['version'] == '0.14.2' and 'apply:sent' not in r.loader.events
    assert r.loader.t < 1000 + 140
    assert_safe_end(r)


def test_battery_drops_at_question(tmp_path):
    r = Rig(tmp_path, operator=FL.Operator('confirm', battery_at_ask=3))
    assert r.run() == 1
    assert 'the condition changed' in r.text() and 'apply:sent' not in r.loader.events
    assert_safe_end(r)
    assert r.loader.events.count('cancel') >= 1                       # the image left READY is discarded by the PC


def test_module_busy_fpga_refuses_apply_state6(tmp_path):
    r = Rig(tmp_path, operator=FL.Operator('confirm', delay=1.0))
    orig = r.loader._confirm
    r.loader._confirm = lambda: (setattr(r.mod, 'busy', True), orig())[1]
    assert r.run() == 1
    assert 'the ESP module did not accept "apply"' in r.text() and r.mod.run['version'] == '0.14.2'
    r.mod.busy = False
    assert_safe_end(r)


def test_apply_reply_lost_state8_module_returns_then_confirms(tmp_path):
    """The reply to "apply" is lost: state 8 ("sent, outcome not verified"). The ESP module applied and came back on trial — the installer waits for it,
    does the probe and confirms by the same rules; without coming back — self-rollback (see test_module_silent_after_apply...)."""
    r = Rig(tmp_path)
    ld = r.loader
    orig = ld._confirm

    def conf():
        ld.reply_drops = [ld.nframes + 2]            # frame 1 — op 0 check, frame 2 — "apply"
        orig()
        ld.reply_drops = []
    ld._confirm = conf
    assert r.run() == 0, r.text()
    assert 'outcome not verified' in r.text() and r.mod.run['version'] == '0.14.3' and r.mod.confirms == 1
    assert ld.fw['state'] == P.FW_SENT_UNKNOWN or ld.fw['state'] == P.FW_ACCEPTED


# ---------------------------------------------------------------- check before confirmation
def break_after_boot(r, how):
    m, ld = r.mod, r.loader

    def hook():
        if how == 'frames':
            m.run['broken'] = True
        elif how == 'kind9':
            ld.drop_kinds.add(9)
        elif how == 'outputs':
            ld.line_outputs = 1 << 4
        elif how == 'key':
            ld.key_pressed = True
        elif how == 'reset':
            ld.line_levels = 0
        elif how == 'rollback-soon':
            m.rollback_s = 15.0
        elif how == 'markvalid':
            m.confirm_fail = True
        elif how == 'fpga':
            m.busy = True
    m.hook_on_boot = hook


@pytest.mark.parametrize('how', ['frames', 'kind9', 'outputs', 'key', 'reset', 'rollback-soon', 'markvalid', 'fpga'])
def test_checks_fail_means_no_confirm_and_self_return(tmp_path, how):
    r = Rig(tmp_path)
    break_after_boot(r, how)
    rc = r.run()
    assert rc == 2, r.text()
    assert r.mod.confirms == 0 and 'confirm' not in r.loader.events or how == 'markvalid'
    assert 'self-rollback happened' in r.text() or how in ('frames',)
    m = r.settle()
    assert m.run['version'] == '0.14.2' and not m.pending
    if how == 'markvalid':
        assert r.loader.events.count('confirm') == EI.CONFIRM_TRIES      # three attempts; conditions re-checked in each


def test_probe_failure_text(tmp_path):
    r = Rig(tmp_path)
    break_after_boot(r, 'kind9')
    assert r.run() == 2
    assert '(b) probe of the frame 9 and 10 path failed' in r.text()
    assert 'confirm' not in r.loader.events


def test_module_silent_after_apply_waits_and_reports(tmp_path):
    r = Rig(tmp_path)
    break_after_boot(r, 'frames')
    assert r.run() == 2
    assert 'did not appear on trial' in r.text()
    m = r.settle()
    assert m.run['version'] == '0.14.2'


def test_state_polled_during_wait_even_when_state_refused(tmp_path):
    r = Rig(tmp_path)
    m = r.mod
    m.hook_on_boot = lambda: setattr(r.loader, 'busy_other', True)           # "busy" for a while — ESP_STATE refuses with E_BUSY
    orig = r.loader.advance
    calls = {'n': 0}

    def adv(dt):
        orig(dt)
        calls['n'] += 1
        if calls['n'] == 30:
            r.loader.busy_other = False
    r.loader.advance = adv
    rc = r.run()
    assert rc in (0, 2)
    assert_safe_end(r)


def test_confirm_never_before_all_checks_in_events(tmp_path):
    for how in (None, 'outputs'):
        r = Rig(tmp_path / str(how))
        if how:
            break_after_boot(r, how)
        r.run()
        ev = r.loader.events
        if 'confirm' in ev:
            assert ev.index('apply:sent') < ev.index('begin:probe') < ev.index('cancel') < ev.index('confirm')


def test_selfreturn_between_check_and_confirm_detail25(tmp_path):
    r = Rig(tmp_path, mod_kw={'boot_s': 0.5})
    ld = r.loader
    r.run(go=False)
    e = EI.EL.Esp(ld, L.get_info(ld))
    import zlib
    c = zlib.crc32(r.data) & 0xffffffff
    e.send_image(r.data, c, '0.14.3')
    e.fw_apply(len(r.data), c)
    ld.advance(20)
    ld.mod.confirm_fail = True
    ld.mod.pending_since = ld.mod.t - ld.mod.rollback_s + 0.05            # the self-rollback happens during confirmation
    with pytest.raises(L.DeviceError) as ei:
        e.fw_confirm()
    assert ei.value.detail == 25 and 'previous firmware' in P.explain(ei.value)


# ---------------------------------------------------------------- link drop at every step
def count_requests(tmp_path):
    r = Rig(tmp_path)
    assert r.run() == 0
    return r.loader.n


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_link_drop_at_every_request(tmp_path, mode, die):
    total = count_requests(tmp_path / 'z')
    assert total > 20
    seen = set()
    for k in range(1, total + 1):
        r = Rig(tmp_path / ('k%d' % k))
        r.loader.drops = [(k, mode)]
        r.loader.reconnect_fail = None if die else 0
        rc = r.run()
        seen.add(rc)
        assert rc in (0, 1, 2, 3), (k, rc)
        if rc == 0:
            assert r.mod.confirms == 1 and r.mod.run['version'] == '0.14.3', (k, mode, die)
            assert not die
        if die:
            assert rc != 0, k                                    # no link — nothing to confirm with
        ev = r.loader.events
        if 'confirm' in ev:                                      # confirmation — only after the probe
            assert 'begin:probe' in ev[:ev.index('confirm')] and 'apply:sent' in ev[:ev.index('confirm')], (k, mode, die, ev)
        assert_safe_end(r)
        only_allowed_commands(r)
        assert 'Traceback' not in r.text()
    assert 0 in seen or die


def test_unexpected_exception_is_code2_and_no_confirm(tmp_path):
    r = Rig(tmp_path)
    orig = r.loader._fw_begin

    def boom(*a):
        raise KeyError('x')
    r.loader._fw_begin = boom
    assert r.run() == 2
    assert 'UNEXPECTED ERROR' in r.text() and 'confirm' not in r.loader.events


def test_selfreturn_wait_reports_when_module_never_returns(tmp_path):
    r = Rig(tmp_path)
    break_after_boot(r, 'frames')
    m = r.mod
    m.rollback_s = 10 ** 9                                     # there will be no self-rollback
    assert r.run() == 2
    assert 'NOT observed' in r.text() and 'STATE UNKNOWN' in r.text() and 'esp_ctl.py state' in r.text() and 'device case' not in r.err[-1]


def test_return_to_0_13_11_refused_with_pointer(tmp_path):
    from mcpscope.tools.m0 import image as IM
    r = Rig(tmp_path)
    assert r.run('--target', 'return') == 1 and 'tools/m0/installer.py --target return' in r.text() and r.loader.n == 0
    r2 = Rig(tmp_path / 'b', version=IM.R8C_VERSION)
    assert r2.run() == 1 and 'tools/m0/installer.py --target return' in r2.text() and r2.loader.n == 0


def test_link_lost_before_apply_is_code1(tmp_path):
    """L2-S merge (review "update"): the link is lost forever during the image transfer (ESP_FW_BEGIN/DATA) — before the "apply" request
    nothing is replaced: code 1 (as in the exit code description), the text names the `fw-cancel` path."""
    r0 = Rig(tmp_path / 'z')
    seen = []
    real = r0.loader.request

    def rec(cmd, payload=b'', timeout=None):
        seen.append(cmd)
        return real(cmd, payload, timeout)
    r0.loader.request = rec
    assert r0.run() == 0
    data_k = [i + 1 for i, c in enumerate(seen) if c in (P.ESP_FW_BEGIN, P.ESP_FW_DATA)]
    first_apply = next(i + 1 for i, c in enumerate(seen) if c == P.ESP_FW_APPLY)
    data_k = [k for k in data_k if k < first_apply]
    assert data_k
    for k in data_k:
        r = Rig(tmp_path / ('k%d' % k))
        r.loader.drops = [(k, 'before')]
        r.loader.reconnect_fail = None
        assert r.run() == 1, (k, r.text())
        assert 'nothing replaced' in r.text() and r.mod.run['version'] == '0.14.2'
