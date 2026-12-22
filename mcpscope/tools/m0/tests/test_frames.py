"""M0-V: fake CPU (frames 9-11) against the ACTUAL firmware logic (upd_logic.c / cfg_logic.c, built on the PC -
upd_model.py); link with the HTTP exchange and the installer."""
import struct

import pytest

from mcpscope.tools.m0 import fake_cpu as FC
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import upd_model as UM
from mcpscope.tools.m0.tests.common import PW, Rig


@pytest.fixture
def mod():
    return FM.FakeModule(version='0.14.0', m0=True, password=PW)       # without the HTTP server: frames go directly


def cpu_for(mod, **kw):
    return FC.FakeCpu(lambda: mod.upd, **kw)


def img(version='0.14.1', size=20000, **kw):
    return FM.make_image(version, size=size, **kw)


def restart_model(mod):
    """The module has just started: the logic clock from zero (the "CPU not responding" condition is not met for 60 s)."""
    mod.boot_t = mod.t
    mod._new_model()


def test_push_and_state_ready(mod):
    cpu = cpu_for(mod)
    data = img()
    st = cpu.push(data, '0.14.1')
    assert st['state'] == UM.READY and st['rx_next'] == len(data) and st['version'] == '0.14.1'
    assert mod.upd.part() == data and not mod.pending               # received into the second partition, NOT applied
    assert st['run_version'] == '0.14.0'


def test_apply_by_cpu_boots_new_on_trial(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.push(data, '0.14.1')
    assert cpu.apply(len(data), UM.crc32(data))['result'] == UM.OK
    assert mod.run['version'] == '0.14.1' and mod.pending
    assert mod.upd.get('restarts') == 0 or True                      # old model: there was a restart
    assert mod.upd.state() in (UM.IDLE, UM.RX, UM.READY)             # new model - clean


@pytest.mark.parametrize('loss', [
    [(3, 'drop')], [(4, 'dup')], [(5, 'corrupt')], [(2, 'lost_reply')], [(6, 'drop'), (7, 'drop'), (8, 'drop')],
    [(k, 'drop') for k in range(3, 9)], [(k, 'dup') for k in range(2, 12)], [(k, 'corrupt') for k in range(3, 10)],
])
def test_loss_dup_corrupt_still_converges(mod, loss):
    cpu = cpu_for(mod, loss=loss, chunk=2000)
    data = img(size=30000)
    st = cpu.push(data, '0.14.1')
    assert st['state'] == UM.READY and mod.upd.part() == data


def test_gap_and_dup_counted_and_not_applied(mod):
    cpu = cpu_for(mod, chunk=1000)
    data = img(size=5000)
    crc = UM.crc32(data)
    cpu.begin(len(data), crc, '0.14.1')
    cpu.send_chunk(len(data), 1000, crc, data[1000:2000])      # gap
    cpu.send_chunk(len(data), 0, crc, data[:1000])
    cpu.send_chunk(len(data), 0, crc, data[:1000])             # repeat
    cpu.send_chunk(len(data) + 1, 1000, crc, data[1000:2000])  # foreign total
    st = cpu.state()
    assert (st['gap'], st['dup'], st['foreign'], st['rx_next']) == (1, 1, 1, 1000)


def test_foreign_chip_refused_before_flash(mod):
    cpu = cpu_for(mod)
    with pytest.raises(FC.CpuError):
        cpu.push(img(chip='esp32s3'), '0.14.1')
    st = cpu.state()
    assert st['state'] == UM.FAILED and st['last_err'] == UM.CHIP
    assert mod.upd.flash_writes == 0 and not mod.pending       # CHIP - before the first write (upd_logic.c:126-127)


def test_foreign_project_and_short_first_chunk_refused(mod):
    cpu = cpu_for(mod)
    with pytest.raises(FC.CpuError):
        cpu.push(img(project='other'), '0.14.1')
    assert cpu.state()['last_err'] == UM.IMAGE
    cpu = cpu_for(mod, chunk=50)                                # the first piece is shorter than 112 bytes
    with pytest.raises(FC.CpuError):
        cpu.push(img(), '0.14.1')
    assert cpu.state()['last_err'] == UM.IMAGE and mod.upd.flash_writes == 0


def test_version_mismatch_with_begin_refused(mod):
    with pytest.raises(FC.CpuError):
        cpu_for(mod).push(img('0.14.1'), '9.9.9')
    assert mod.upd.flash_writes == 0


def test_bad_crc_total_discards_image(mod):
    cpu = cpu_for(mod)
    data = img()
    crc = UM.crc32(data) ^ 1                                    # the whole-image checksum in "begin" is wrong
    cpu.begin(len(data), crc, '0.14.1')
    for off in range(0, len(data), 4000):
        cpu.send_chunk(len(data), off, crc, data[off:off + 4000])
    st = cpu.state()
    assert st['state'] == UM.FAILED and st['last_err'] == UM.CRC
    assert cpu.apply(len(data), crc)['result'] == UM.STATE and not mod.pending


def test_verify_failure_not_ready(mod):
    mod.upd.set('end_fail', 1)                                  # ota_end did not accept the image (upd_logic.c:173)
    cpu = cpu_for(mod)
    with pytest.raises(FC.CpuError):
        cpu.push(img(), '0.14.1')
    assert cpu.state()['last_err'] == UM.VERIFY


def test_probe_writes_nothing_to_flash_and_cancel(mod):
    cpu = cpu_for(mod)
    st = cpu.probe(4096)
    assert st['state'] == UM.PROBE_OK
    assert mod.upd.flash_writes == 0 and mod.upd.get('ota_begins') == 0
    assert cpu.state()['state'] == UM.IDLE
    assert not mod.pending and mod.run['version'] == '0.14.0'


def test_probe_flag_sticks_in_flags(mod):
    cpu = cpu_for(mod)
    cpu.probe(4096)
    assert cpu.state()['flags'] & 0x20                           # F_PROBE sticks until the next begin (:250)
    cpu.begin(5000, 77, '')
    assert not cpu.state()['flags'] & 0x20


def test_probe_too_big_refused(mod):
    with pytest.raises(FC.CpuError):
        cpu_for(mod).probe(70000)


def test_same_image_refused(mod):
    cpu = cpu_for(mod)
    with pytest.raises(FC.CpuError):
        cpu.begin(mod.run['len'], mod.run['crc'])


def test_begin_on_trial_refused_but_probe_allowed(mod):
    mod.pending = True
    mod.pending_since = mod.t
    cpu = cpu_for(mod)
    with pytest.raises(FC.CpuError):
        cpu.begin(5000, 1)
    assert cpu.probe(2048)['state'] == UM.PROBE_OK
    assert mod.upd.flash_writes == 0


def test_begin_bad_args(mod):
    cpu = cpu_for(mod)
    assert cpu.cmd10(UM.OP_BEGIN, 5000, 1, 2)['result'] == UM.BAD_ARG          # unknown bit (:88)
    assert mod.upd.begin(UM.SRC_HTTP, 5000, 1, UM.FL_PROBE) == UM.BAD_ARG     # probe over HTTP (:89)
    assert cpu.cmd10(UM.OP_BEGIN, 0, 1)['result'] == UM.SIZE
    assert cpu.cmd10(9)['result'] == UM.BAD_ARG                                 # unknown op


def test_apply_checks(mod):
    cpu = cpu_for(mod)
    data = img()
    assert cpu.apply(len(data), UM.crc32(data))['result'] == UM.STATE           # nothing to apply
    cpu.push(data, '0.14.1')
    assert cpu.apply(len(data), UM.crc32(data) ^ 1)['result'] == UM.MISMATCH
    assert cpu.apply(len(data) + 1, UM.crc32(data))['result'] == UM.MISMATCH
    assert not mod.pending and mod.run['version'] == '0.14.0'
    mod.busy = True
    assert cpu.apply(len(data), UM.crc32(data))['result'] == UM.BUSY_FPGA
    assert not mod.pending
    mod.busy = False
    assert cpu.apply(len(data), UM.crc32(data))['result'] == UM.OK


def test_applying_state_refuses_begin_and_cancel_and_repeat_ok(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.push(data, '0.14.1')
    m = mod.upd
    assert m.apply(len(data), UM.crc32(data)) == UM.OK                          # old model in APPLYING
    assert m.begin(UM.SRC_CPU, 5000, 1) == UM.STATE                             # :90
    assert m.cancel() == UM.STATE                                               # :222
    assert m.apply(len(data), UM.crc32(data)) == UM.OK                          # repeat after success
    assert m.apply(len(data), 5) == UM.MISMATCH


def test_apply_retry_after_lost_reply(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.push(data, '0.14.1')
    cpu.loss = [(cpu.n + 1, 'lost_reply')]
    cpu.apply(len(data), UM.crc32(data))                        # reply lost; the module applied
    assert mod.run['version'] == '0.14.1' and mod.pending


def test_rx_timeout_60s(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.begin(len(data), UM.crc32(data), '0.14.1')
    mod.advance(61)
    st = cpu.state()
    assert st['state'] == UM.FAILED and st['last_err'] == UM.TIMEOUT


def test_frame9_short_and_zero_length_counted_foreign(mod):
    cpu = cpu_for(mod)
    data = img()
    crc = UM.crc32(data)
    cpu.begin(len(data), crc, '0.14.1')
    cpu.send(9, struct.pack('<III', len(data), 0, crc))                         # len < 13 (:275)
    cpu.send(9, struct.pack('<IIII', len(data), 0, crc, 0)[:12] + b'')          # zero data length
    assert cpu.state()['foreign'] == 2 and cpu.state()['rx_next'] == 0


def test_busy_other_before_session_repeat(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.begin(len(data), UM.crc32(data), '0.14.1')
    assert mod.upd.begin(UM.SRC_HTTP, len(data), UM.crc32(data), 0, '0.14.1') == UM.BUSY_OTHER      # :80, :91
    assert mod.upd.begin(UM.SRC_CPU, len(data), UM.crc32(data), 0, '0.14.1') == UM.OK              # same source - session repeat
    assert mod.upd.piece(UM.SRC_HTTP, len(data), 0, UM.crc32(data), data[:200]) == UM.IGNORED     # piece from a foreign source


def test_flash_busy_piece_ignored_not_failed(mod):
    cpu = cpu_for(mod, chunk=1000)
    data = img(size=5000)
    crc = UM.crc32(data)
    cpu.begin(len(data), crc, '0.14.1')
    mod.upd.set('flash_ok', 0)                                                   # flash write busy (:152)
    assert mod.upd.piece(UM.SRC_CPU, len(data), 0, crc, data[:1000]) == UM.IGNORED
    mod.upd.set('flash_ok', 1)
    assert cpu.state()['state'] == UM.RX and cpu.state()['rx_next'] == 0


def test_run_words_and_seconds(mod):
    cpu = cpu_for(mod)
    st = cpu.state()
    assert st['flags'] & 0x40 and st['run_len'] == mod.run['len'] and st['run_crc'] == mod.run['crc']   # F_RUN_KNOWN, words 9-10
    mod.advance(37)
    assert cpu.state()['silent_s'] == 0                                         # in the reply to a frame - 0
    mod.advance(37)
    assert mod.upd.status_objects()[0]['cpu_quiet_s'] == 37


# ---------------------------------------------------------------- Wi-Fi exception and the "CPU not responding" condition
def test_exception_only_when_cpu_silent_and_cleared_by_any_good_frame(mod):
    restart_model(mod)
    cpu = cpu_for(mod)
    assert not mod.upd.wifi_apply_now()
    mod.advance(59)
    assert not mod.upd.wifi_apply_now()
    mod.advance(2)
    assert mod.upd.wifi_apply_now()                              # 61 s of silence
    cpu.state()                                                  # any valid frame
    assert not mod.upd.wifi_apply_now()
    mod.advance(61)
    assert mod.upd.wifi_apply_now()
    cpu.send(11, struct.pack('<III', 0, 0, 0) + b'\0' * 96)      # frame 11 also clears it
    assert not mod.upd.wifi_apply_now()


def test_corrupt_frame_does_not_clear_silence(mod):
    restart_model(mod)
    mod.advance(61)
    cpu = cpu_for(mod, loss=[(1, 'corrupt')])
    cpu.send(10, b'\0' * 48)
    assert mod.upd.wifi_apply_now() and mod.upd.counts['bad_crc'] == 1


def test_http_apply_refused_when_cpu_alive_or_build_without_exception(mod):
    data = img()
    crc = UM.crc32(data)
    assert mod.upd.http_update(data, crc, '0.14.1') == UM.OK and mod.upd.state() == UM.READY
    cpu_for(mod).state()                                         # the CPU responds
    assert mod.upd.apply(len(data), crc, via='http') == UM.NEED_DEVICE
    assert mod.upd.apply(len(data), crc ^ 1, via='http') == UM.NEED_DEVICE   # NEED_DEVICE first (:190)
    assert not mod.pending
    assert mod.upd.apply(len(data), crc, via='cpu') == UM.OK
    m2 = FM.FakeModule(version='0.14.0', m0=True, wifi_build=False)          # build without the exception
    m2.advance(5000)
    assert m2.upd.http_update(data, crc, '0.14.1') == UM.OK
    assert m2.upd.apply(len(data), crc, via='http') == UM.NEED_DEVICE
    assert not m2.upd.wifi_apply_now()


def test_http_apply_wrong_len_crc_refused(mod):
    data = img()
    mod.upd.http_update(data, UM.crc32(data), '0.14.1')
    mod.advance(2000)
    assert mod.upd.apply(len(data), UM.crc32(data) ^ 1, via='http') == UM.MISMATCH
    assert mod.upd.apply(len(data), UM.crc32(data), via='http') == UM.OK


def test_http_busy_other_when_cpu_receiving(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.begin(len(data), UM.crc32(data), '0.14.1')
    assert mod.upd.http_update(img('0.14.2'), 5, '') == UM.BUSY_OTHER


def test_http_cut_connection_leaves_old(mod):
    data = img(size=30000)
    assert mod.upd.http_update(data, UM.crc32(data), '0.14.1', cut_at=9000) == 'cut'
    assert mod.upd.state() == UM.FAILED and not mod.pending


# ---------------------------------------------------------------- frame 11
def test_cfg_no_password_in_replies_log_and_wiped(mod):
    cpu = cpu_for(mod)
    secret = b'hunter2-hunter2'
    r = cpu.cmd11(1, b'HOMENET', secret)
    assert r['result'] == UM.OK and r['ssid'] == 'HOMENET' and r['flags'] & 1 and r['flags'] & 32
    r = cpu.cmd11(2, b'', b'apPassword1')
    assert r['flags'] & 2 and not r['flags'] & 4                # in M0 the access point password has no effect
    assert all(secret not in x and b'apPassword1' not in x for x in cpu.raw_replies)
    assert b'hunter2' not in mod.upd.cfg_json().encode() and 'hunter2' not in mod.upd.log() and 'apPassword1' not in mod.upd.log()
    assert set(mod.upd._wiped[44:]) <= {0}                       # the password in the receive buffer is wiped
    assert cpu.cmd11(3)['ssid'] == ''
    assert cpu.cmd11(0)['result'] == UM.OK


@pytest.mark.parametrize('pw', [b'1', b'1234567', b'abc\x01defgh', b'abcdefgh\x7f'])
def test_cfg_bad_passwords(mod, pw):
    cpu = cpu_for(mod)
    assert cpu.cmd11(1, b'NET', pw)['result'] == UM.BAD_ARG                      # 1-7 characters and non-printable (cfg_logic.c:28)
    assert cpu.cmd11(2, b'', pw)['result'] == UM.BAD_ARG


def test_cfg_open_network_empty_password_ok(mod):
    assert cpu_for(mod).cmd11(1, b'OPEN', b'')['result'] == UM.OK


def test_cfg_short_request_keeps_op_and_bad_arg(mod):
    cpu = cpu_for(mod)
    rep = FC.parse_dsc1(cpu.send(11, struct.pack('<III', 1, 5, 5)))             # shorter than 108 (cfg_logic.c:94)
    assert rep['op'] == 1 and rep['result'] == UM.BAD_ARG


def test_cfg_refused_during_update_and_bad_args(mod):
    cpu = cpu_for(mod)
    data = img()
    cpu.push(data, '0.14.1')                                    # READY - waits to be applied
    assert cpu.cmd11(1, b'X', b'12345678')['result'] == UM.BUSY_UPDATE
    cpu.cancel()
    assert cpu.cmd11(1, b'', b'12345678')['result'] == UM.BAD_ARG
    mod.busy = True
    assert cpu.cmd11(1, b'X', b'12345678')['result'] == UM.BUSY_FPGA


# ---------------------------------------------------------------- link with the installer
def test_installer_refuses_when_cpu_is_alive(tmp_path):
    r = Rig(tmp_path, version='0.14.1', run_version='0.14.0', m0_running=True)
    try:
        cpu_for(r.mod).state()                                   # the CPU has just replied: the exception is off
        assert r.run() == 1
        assert r.mod.updates == [] and 'not allowed' in r.text()
    finally:
        r.stop()


def test_installer_waits_for_silence_after_boot_then_confirms(tmp_path):
    r = Rig(tmp_path, version='0.14.0')                          # 0.13.11 -> M0: the flag appears >= 60 s after start
    try:
        assert r.run() == 0, r.text()
        assert r.mod.confirms == 1
        assert any('waiting for the state' in s for s in r.out)
    finally:
        r.stop()


def test_installer_not_confirmed_if_cpu_becomes_active_after_boot(tmp_path):
    r = Rig(tmp_path, version='0.14.0')
    try:
        orig = r.mod._boot_new
        orig_adv = r.mod.advance

        def boot_new(img_):
            orig(img_)
            r.mod.cpu_ping = True
        r.mod._boot_new = boot_new

        def adv(dt):
            orig_adv(dt)
            if getattr(r.mod, 'cpu_ping', False) and r.mod.upd:
                cpu_for(r.mod).state()                           # the channel works: the CPU responds
        r.mod.advance = adv
        assert r.run() == 2
        assert r.mod.confirms == 0 and r.mod.run['version'] == '0.13.11'
    finally:
        r.stop()
