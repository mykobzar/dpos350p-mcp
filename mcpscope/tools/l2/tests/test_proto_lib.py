"""L2-V: layouts (esp_proto) and library (esp_lib) against the fake loader with the REAL ESP module logic: every command and every `detail`."""
import struct
import zlib

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1.installer import Ctx, Refused
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import upd_model as UM
from mcpscope.tools.l2.tests.common import PW

FW_NEW = FM.make_image('0.14.3', size=20000)


def crc(b):
    return zlib.crc32(b) & 0xffffffff


@pytest.fixture
def ld():
    return FL.FakeLoaderL2(operator=FL.Operator('confirm'))


@pytest.fixture
def esp(ld):
    e = EL.Esp(ld)
    e.info = L.get_info(ld)
    return e


def detail_of(fn, *a, **kw):
    with pytest.raises(L.DeviceError) as ei:
        fn(*a, **kw)
    return ei.value.detail, ei.value.status


# ---------------------------------------------------------------- layouts
def test_codes_and_caps():
    assert P.ESP_CMDS == tuple(range(0x530, 0x53A)) and (P.APP_DELETE, P.APP_DELETE_STAT) == (0x522, 0x523)
    assert (P.ESP_STATE, P.ESP_NET_SET, P.ESP_NET_FORGET, P.ESP_FW_BEGIN, P.ESP_FW_DATA, P.ESP_FW_APPLY, P.ESP_FW_CONFIRM, P.ESP_FW_STAT,
            P.ESP_RESTART, P.ESP_FW_CANCEL) == (0x530, 0x531, 0x532, 0x533, 0x534, 0x535, 0x536, 0x537, 0x538, 0x539)
    assert P.CAP_ESP == 1 << 19 and P.CAP_APP_DELETE == 1 << 20 and P.E_UNSUPPORTED == 5


def test_pack_net_set_layout_and_wipe():
    b = P.pack_net_set(1, b'HomeNet', b'12345678')
    assert len(b) == 108 and struct.unpack_from('<III', b) == (1, 7, 8) and b[12:19] == b'HomeNet' and b[44:52] == b'12345678' and b[52:108] == bytes(56)
    P.wipe(b)
    assert b == bytearray(108)
    b = P.pack_net_set(2, b'', b'apPassw0rd')
    assert struct.unpack_from('<III', b) == (2, 0, 10) and b[44:54] == b'apPassw0rd'
    assert P.pack_net_set(1, b'x', b'')[8:12] == bytes(4)                    # open network: the password is empty


@pytest.mark.parametrize('args', [(1, b'', b'12345678'), (1, b'x' * 33, b''), (1, b'a\0b', b''), (1, b'x', b'short'), (1, b'x', b'p' * 65),
                                  (1, b'x', b'12345\x01789'), (1, b'x', b'1234567\x7f8'), (2, b'x', b'12345678'), (2, b'', b'1234567'),
                                  (2, b'', b'p' * 64), (3, b'x', b'12345678')])
def test_pack_net_set_refuses_like_module(args):
    with pytest.raises(ValueError) as e:
        P.pack_net_set(*args)
    assert '12345678' not in str(e.value)


def test_pack_other():
    assert len(P.pack_fw_begin(10, 20, 1, '0.14.3')) == 44 and P.pack_fw_begin(1, 2, 0, '')[12:] == bytes(32)
    with pytest.raises(ValueError):
        P.pack_fw_begin(1, 2, 2, '')
    with pytest.raises(ValueError):
        P.pack_fw_begin(1, 2, 0, 'v' * 32)
    assert P.pack_fw_data(10, 4, 99, b'ab') == struct.pack('<III', 10, 4, 99) + b'ab'
    for bad in (b'', b'x' * 4065):
        with pytest.raises(ValueError):
            P.pack_fw_data(1, 0, 1, bad)
    assert P.pack_fw_apply(5, 6) == struct.pack('<II', 5, 6) and P.pack_app_delete('/apps/MCP') == b'/apps/MCP\0\x01'
    assert P.pack_app_delete('/apps/MCP', False) == b'/apps/MCP\0'


def test_explain_every_detail():
    class E:
        status, text = 8, 'x'
    for d in (1, 2, 3, 4, 5, 6, 7, 8, 16, 17, 18, 19, 21, 22, 23, 24, 25, 26):
        e = E()
        e.detail = d
        assert P.explain(e) == P.DETAIL[d] and P.DETAIL[d]
    e = E()
    e.detail = 0x100 | 3
    assert 'TRIAL' in P.explain(e)
    e.detail = 0x100 | 19
    assert 'BUSY_UPDATE' in P.explain(e)
    e.detail = 99
    assert 'status 8' in P.explain(e)


def test_parse_errors():
    with pytest.raises(ValueError):
        P.parse_fw_block(b'\0' * 100)
    with pytest.raises(ValueError):
        P.parse_fw_block(bytes([9]) + bytes(167))
    with pytest.raises(ValueError):
        P.parse_app_delete_stat(bytes([9]) + bytes(135))
    with pytest.raises(ValueError):
        P.parse_esp_state(b'\0' * 100)
    bad = bytearray(292)
    bad[0] = 1                                                  # the DSU1 bit is set, the block is empty
    with pytest.raises(ValueError):
        P.parse_esp_state(bytes(bad))
    with pytest.raises(ValueError):
        P.parse_dsu1(b'\0' * 144)


# ---------------------------------------------------------------- capabilities (GET_INFO bits)
def test_no_cap_no_frames():
    ld = FL.FakeLoaderL2(esp=False, app_delete=False)
    e = EL.Esp(ld)
    for fn in (e.state, e.fw_stat, e.net_forget, e.restart, e.fw_cancel, e.fw_confirm):
        with pytest.raises(P.NoCapability):
            fn()
    with pytest.raises(P.NoCapability):
        e.net_set(b'x', b'12345678')
    with pytest.raises(P.NoCapability):
        e.app_delete('/apps/MCP')
    with pytest.raises(P.NoCapability):
        e.app_delete_stat()
    assert ld.cmd_log == [] and ld.frames == []
    assert L.get_info(ld).caps & (P.CAP_ESP | P.CAP_APP_DELETE) == 0
    info = L.get_info(FL.FakeLoaderL2())
    assert info.caps & P.CAP_ESP and info.caps & P.CAP_APP_DELETE and info.caps & (1 << 18)


def test_allowlink_refuses_other_commands(ld):
    a = EL.AllowLink(ld, EL.INSTALL_CMDS)
    for cmd in (P.ESP_NET_SET, P.ESP_NET_FORGET, P.ESP_RESTART, P.APP_DELETE, L.FILE_DELETE, L.FILE_WRITE, L.REBOOT, 0x0520):
        with pytest.raises(Refused):
            a.request(cmd, b'')
    assert ld.n == 0
    b = EL.AllowLink(ld, EL.CTL_CMDS)
    for cmd in (P.ESP_FW_BEGIN, P.ESP_FW_DATA, P.ESP_FW_APPLY, P.ESP_FW_CONFIRM, P.APP_DELETE, L.FILE_DELETE):   # L2-S: CANCEL — fw-cancel
        with pytest.raises(Refused):
            b.request(cmd, b'')
    assert ld.n == 0
    a.request(L.GET_INFO)


# ---------------------------------------------------------------- ESP_STATE
def test_state_content(esp, ld):
    st = esp.state()
    assert st['mask'] == 15
    d = st['dsu']
    assert d['run_version'] == '0.14.2' and d['run_crc_known'] and not d['on_trial'] and d['state'] == UM.IDLE
    assert (d['run_len'], d['run_crc']) == (len(ld.mod.old_image), crc(ld.mod.old_image))
    assert st['dsc']['home'] is False and st['dsc']['ssid'] == ''
    assert st['dln']['levels'] & 1 and st['dln']['outputs'] == 0 and st['dsf']['key_pressed'] is False
    ld.key_pressed, ld.line_outputs = True, 1 << 3
    st = esp.state()
    assert st['dsf']['key_pressed'] and st['dln']['outputs'] == 8


def test_state_partial_and_silent(esp, ld):
    ld.mod.run['broken'] = True
    with pytest.raises(L.DeviceError) as e:
        esp.state()
    assert e.value.detail == 16
    ld.mod.run.pop('broken')
    ld.mod.pending = False
    ld.mute = False
    # the ESP module did not answer all four exchanges: a mask without the lines block — the PC sees it
    orig = ld._synth
    ld._synth = lambda typ, seq: bytes(256) if typ == 5 else orig(typ, seq)
    st = esp.state()
    assert st['mask'] == 11 and st['dln'] is None


# ---------------------------------------------------------------- admission rules
def test_admission_details(esp, ld):
    ld.factory = True
    for fn in (esp.state, esp.fw_stat, esp.net_forget, esp.restart, esp.fw_cancel, esp.fw_confirm):
        assert detail_of(fn) == (1, L.E_STATE)
    assert detail_of(esp.net_set, b'x', b'12345678') == (1, L.E_STATE)
    assert esp.app_delete_stat()['state'] == 0                         # reading APP_DELETE_STAT is allowed
    assert detail_of(esp.app_delete, '/apps/MCP') == (1, L.E_STATE)
    ld.factory, ld.busy_other = False, True
    for fn in (esp.state, esp.fw_stat, esp.net_forget):
        assert detail_of(fn) == (2, L.E_BUSY)
    ld.busy_other = False
    ld.batt = 3
    assert detail_of(esp.fw_begin, 10, 1, False, '') == (4, L.E_STATE)
    esp.fw_begin(10, 1, True, '')                                       # probe — without the battery
    assert detail_of(esp.fw_apply, 1, 2) == (4, L.E_STATE)
    ld.batt = None
    assert detail_of(esp.fw_begin, 10, 1, False, '') == (5, L.E_STATE)
    esp.net_forget()                                                    # network — without the battery


def test_question_on_screen_blocks_writes_not_reads(esp, ld):
    esp.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    esp.fw_apply(len(FW_NEW), crc(FW_NEW))
    assert ld.q is not None
    for fn, args in ((esp.net_forget, ()), (esp.restart, ()), (esp.fw_confirm, ()), (esp.fw_cancel, ()), (esp.fw_begin, (10, 1, False, '')),
                     (esp.fw_data, (10, 0, 1, b'x')), (esp.fw_apply, (len(FW_NEW), crc(FW_NEW))), (esp.net_set, (b'x', b'12345678')),
                     (esp.app_delete, ('/apps/MCP',))):
        assert detail_of(fn, *args) == (2, L.E_BUSY), fn
    assert esp.state()['mask'] == 15 and esp.fw_stat()['state'] == P.FW_WAITING and esp.app_delete_stat()['state'] == 0


# ---------------------------------------------------------------- ESP_FW_*: BEGIN / DATA / APPLY / STAT / CANCEL
def test_begin_details(esp, ld):
    e = esp
    assert detail_of(e.link.request, P.ESP_FW_BEGIN, b'\0' * 43) == (17, 2)      # length — E_BAD_LEN
    assert detail_of(e.link.request, P.ESP_FW_BEGIN, struct.pack('<III', 10, 1, 2) + bytes(32)) == (17, L.E_BAD_ARG)
    assert detail_of(e.fw_begin, 0, 1, False, '') == (0x100 | UM.SIZE, L.E_BAD_ARG)
    old = ld.mod.old_image
    assert detail_of(e.fw_begin, len(old), crc(old), False, '') == (0x100 | UM.SAME, L.E_STATE)
    b = e.fw_begin(len(FW_NEW), crc(FW_NEW), False, '0.14.3')
    assert b['state'] == P.FW_NONE and b['dsu']['state'] == UM.RX and b['dsu']['rx_next'] == 0
    b = e.fw_begin(len(FW_NEW), crc(FW_NEW), False, '0.14.3')                  # repeating the same fields does not reset
    assert b['dsu']['state'] == UM.RX
    ld.mod.pending = True                                                    # on trial: "begin" without the probe — TRIAL
    assert detail_of(e.fw_begin, len(FW_NEW), crc(FW_NEW), False, '') == (0x100 | UM.TRIAL, L.E_STATE)
    assert e.fw_begin(100, 5, True, '')['dsu']['state'] == UM.PROBE_RX
    ld.mod.pending, ld.mod.busy = False, True
    assert detail_of(e.fw_begin, len(FW_NEW), crc(FW_NEW), False, '') == (0x100 | UM.BUSY_FPGA, L.E_BUSY)


def test_data_details_and_resume(esp, ld):
    e = esp
    assert detail_of(e.fw_data, len(FW_NEW), 0, crc(FW_NEW), FW_NEW[:4000]) == (18, L.E_STATE)        # no reception
    assert detail_of(e.link.request, P.ESP_FW_DATA, b'x' * 12) == (17, 2)
    e.fw_begin(len(FW_NEW), crc(FW_NEW), False, '0.14.3')
    b = e.fw_data(len(FW_NEW), 0, crc(FW_NEW), FW_NEW[:4064])
    assert b['dsu']['rx_next'] == 4064
    b = e.fw_data(len(FW_NEW), 0, crc(FW_NEW), FW_NEW[:4064])                         # a repeat — the ESP module discards it, rx_next unchanged
    assert b['dsu']['rx_next'] == 4064
    b = e.fw_data(len(FW_NEW), 8128, crc(FW_NEW), FW_NEW[8128:9000])                  # a gap — likewise
    assert b['dsu']['rx_next'] == 4064
    # first chunk: a foreign chip → FAILED/CHIP
    bad = FM.make_image('0.14.3', chip='esp32s3', size=20000)
    e.fw_begin(len(bad), crc(bad), False, '0.14.3')
    assert detail_of(e.fw_data, len(bad), 0, crc(bad), bad[:4064]) == (0x100 | UM.CHIP, L.E_STATE)
    # the image CRC did not match on the last chunk
    img = FM.make_image('0.14.4', size=9000)
    e.fw_begin(len(img), crc(img) ^ 1, False, '0.14.4')
    e.fw_data(len(img), 0, crc(img) ^ 1, img[:4064])
    e.fw_data(len(img), 4064, crc(img) ^ 1, img[4064:8128])
    assert detail_of(e.fw_data, len(img), 8128, crc(img) ^ 1, img[8128:]) == (0x100 | UM.CRC, L.E_STATE)


def test_send_image_resume_after_lost_reply_and_progress(esp, ld):
    ld.drops = [(ld.n + 4, 'after')]                  # the reply to ESP_FW_DATA is lost together with the link (BEGIN — request no. 2 after GET_INFO)
    ld.reconnect_fail = 0
    b = esp.send_image(FW_NEW, crc(FW_NEW), '0.14.3', False)
    assert b['dsu']['state'] == UM.READY and ld.mod.upd.part() == FW_NEW


def test_send_image_gives_up_when_not_growing(esp, ld):
    ld.frame_drops = list(range(1, 400))              # frames 9 do not reach the ESP module: rx_next does not grow
    with pytest.raises(L.DeviceError):
        esp.send_image(FW_NEW, crc(FW_NEW), '0.14.3', False)


def test_apply_details_and_stat_states(esp, ld):
    e = esp
    assert detail_of(e.fw_apply, 10, 1) == (18, L.E_STATE)                           # no image
    e.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    assert detail_of(e.fw_apply, len(FW_NEW), crc(FW_NEW) ^ 1) == (19, L.E_STATE)
    assert detail_of(e.link.request, P.ESP_FW_APPLY, b'\0' * 7) == (17, 2)
    assert e.fw_stat()['state'] == P.FW_NONE
    b = e.fw_apply(len(FW_NEW), crc(FW_NEW))
    assert b['state'] == P.FW_WAITING and b['batt'] == 8 and (b['len'], b['crc']) == (len(FW_NEW), crc(FW_NEW))
    # the operator refuses: state 2, reason 4 (the ESP module confirmed that the image was discarded); the same image — not asked (detail 26)
    ld.op = FL.Operator('cancel', delay=1.0)
    ld.advance(5)
    s = e.fw_stat()
    assert s['state'] == P.FW_DECLINED and s['flags'] & 4 and s['dsu']['state'] == UM.IDLE
    e.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    assert detail_of(e.fw_apply, len(FW_NEW), crc(FW_NEW)) == (26, L.E_STATE)
    e2 = FM.make_image('0.14.5', size=12000)                                         # another image — a new question is possible
    e.send_image(e2, crc(e2), '0.14.5')
    assert e.fw_apply(len(e2), crc(e2))['state'] == P.FW_WAITING


def test_silence_60s_state3(esp, ld):
    ld.op = FL.Operator('none')
    esp.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    esp.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld.advance(30)
    s = esp.fw_stat()
    assert s['state'] == P.FW_WAITING and 0 < s['secs'] < 60 and s['phase'] == 1
    ld.advance(40)
    s = esp.fw_stat()
    assert s['state'] == P.FW_TIMEOUT and s['dsu']['state'] == UM.IDLE and s['flags'] & 4
    assert not ld.mod.pending and ld.mod.run['version'] == '0.14.2'


def test_apply_confirmed_states_5_6_7_8(esp, ld):
    e = esp
    e.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld.advance(6)
    assert e.fw_stat()['state'] == P.FW_ACCEPTED and ld.mod.pending and ld.mod.run['version'] == '0.14.3'
    # state 7: the battery dropped by the time of confirmation
    ld2 = FL.FakeLoaderL2(operator=FL.Operator('confirm', battery_at_ask=3))
    e2 = EL.Esp(ld2, L.get_info(ld2))
    e2.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e2.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld2.advance(6)
    s = e2.fw_stat()
    assert s['state'] == P.FW_COND and s['reason'] == 4 and not ld2.mod.pending and s['dsu']['state'] == UM.READY      # the image waits: the PC discards it (ESP_FW_CANCEL)
    # state 6: the ESP module is busy loading an FPGA design — did not accept "apply"
    ld3 = FL.FakeLoaderL2(operator=FL.Operator('confirm', delay=1.0))
    e3 = EL.Esp(ld3, L.get_info(ld3))
    e3.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e3.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld3.mod.busy = True
    ld3.advance(6)
    s = e3.fw_stat()
    assert s['state'] == P.FW_REFUSED and s['reason'] == 1
    # state 8: the reply to "apply" did not arrive, the ESP module is already restarting
    ld4 = FL.FakeLoaderL2(operator=FL.Operator('confirm', delay=1.0))
    e4 = EL.Esp(ld4, L.get_info(ld4))
    e4.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e4.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld4.reply_drops = [ld4.nframes + 3]                       # opening frames: op0 (check), then "apply"
    ld4.advance(0.6)
    ld4.reply_drops = []
    ld4.advance(6)
    s = e4.fw_stat()
    assert s['state'] in (P.FW_SENT_UNKNOWN, P.FW_ACCEPTED, P.FW_REFUSED, P.FW_COND)
    assert ld4.mod.pending and ld4.mod.run['version'] == '0.14.3'            # the ESP module applied in any case: the PC reads ESP_STATE


def test_confirm_details(esp, ld):
    e = esp
    assert detail_of(e.fw_confirm) == (0x100 | UM.NOTHING, L.E_STATE)
    e.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld.advance(8)
    ld.advance(12)                                             # the ESP module restarted (boot_s)
    assert e.state()['dsu']['on_trial']
    e.fw_confirm()
    assert not e.state()['dsu']['on_trial'] and ld.mod.confirms == 1


def test_confirm_after_selfreturn_detail_25(esp, ld):
    e = esp
    e.send_image(FW_NEW, crc(FW_NEW), '0.14.3')
    e.fw_apply(len(FW_NEW), crc(FW_NEW))
    ld.advance(20)
    ld.mod.confirm_fail = True
    assert detail_of(e.fw_confirm) == (24, L.E_STATE)                          # the ESP module did not write the confirmation: the flag is set — outcome not verified
    ld.mod.confirm_fail = False
    ld.advance(400)                                            # self-rollback after 300 s
    assert detail_of(e.fw_confirm) == (0x100 | UM.NOTHING, L.E_STATE)


def test_cancel_and_probe(esp, ld):
    e = esp
    p = bytes(range(256)) * 20
    b = e.send_image(p, crc(p), '', True)
    assert b['dsu']['state'] == UM.PROBE_OK
    assert ld.mod.upd.flash_writes == 0 and ld.mod.upd.get('ota_begins') == 0         # nothing to flash
    assert e.fw_cancel()['dsu']['state'] == UM.IDLE
    assert e.fw_cancel()['dsu']['state'] == UM.IDLE                                  # repeatable
    big = bytes(65537)
    assert detail_of(e.fw_begin, len(big), 1, True, '') == (0x100 | UM.SIZE, L.E_BAD_ARG)


# ---------------------------------------------------------------- network
def test_net_set_forget_and_details(esp, ld):
    e = esp
    c = e.net_set(b'HomeNet', PW.encode())
    assert c['home'] and c['ssid'] == 'HomeNet' and c['changed'] and not c['ap_pass_set']
    assert detail_of(e.net_set, b'HomeNet', PW.encode() + b'z') == (24, L.E_STATE)        # same name — only the password changes: outcome not verified
    c = e.net_set(b'', PW.encode(), ap=True)
    assert c['ap_pass_set']
    assert detail_of(e.net_set, b'', PW.encode(), True) == (24, L.E_STATE)               # access point password already set
    c = e.net_forget()
    assert not c['home']
    assert e.net_forget()['home'] is False                                               # repeatable
    assert PW.encode() in ld.seen_passwords


def test_net_set_loader_refusals(esp, ld):
    e = esp
    # requests bypassing the PC checks: the loader refuses by itself (detail 17)
    bad = bytearray(108)
    struct.pack_into('<III', bad, 0, 9, 1, 8)
    assert detail_of(e.link.request, P.ESP_NET_SET, bytes(bad)) == (17, L.E_BAD_ARG)
    struct.pack_into('<III', bad, 0, 1, 1, 5)
    assert detail_of(e.link.request, P.ESP_NET_SET, bytes(bad)) == (17, L.E_BAD_ARG)
    assert detail_of(e.link.request, P.ESP_NET_SET, bytes(50)) == (17, 2)
    assert ld.seen_passwords == []                            # did not reach the ESP module
    ld.mod.upd.set('flash_ok_nvs', 1)                         # NVS does not write: the frame arrived, the field did not change
    assert detail_of(e.net_set, b'HomeNet', PW.encode()) == (23, L.E_STATE)
    ld.mod.upd.set('flash_ok_nvs', 0)
    ld.mod.busy = True
    assert detail_of(e.net_set, b'HomeNet', PW.encode()) == (0x100 | UM.BUSY_FPGA, L.E_BUSY)
    ld.mod.busy = False
    e.fw_begin(len(FW_NEW), crc(FW_NEW), False, '0.14.3')
    assert detail_of(e.net_set, b'HomeNet', PW.encode()) == (0x100 | UM.BUSY_UPDATE, L.E_BUSY)
    assert detail_of(e.net_forget) == (0x100 | UM.BUSY_UPDATE, L.E_BUSY)


def test_net_lost_reply_is_unsure_not_retried(esp, ld):
    ld.drops = [(ld.n + 1, 'after')]
    with pytest.raises(EL.Unsure):
        esp.net_set(b'HomeNet', PW.encode())
    ld.reconnect()
    assert esp.state()['dsc']['ssid'] == 'HomeNet'            # arrived; the PC reads the state instead of repeating blindly
    assert sum(1 for c in ld.cmd_log if c[0] == P.ESP_NET_SET) == 1


# ---------------------------------------------------------------- ESP_RESTART
def test_restart_unsupported_and_supported(esp, ld):
    assert detail_of(esp.restart) == (21, P.E_UNSUPPORTED)
    ld.restart_ok = True
    esp.restart()
    assert ld.restarted == 1
    esp.fw_begin(len(FW_NEW), crc(FW_NEW), False, '')
    assert detail_of(esp.restart) == (0x100 | UM.BUSY_UPDATE, L.E_BUSY)


# ---------------------------------------------------------------- APP_DELETE and file guarding
def put_app(ld, cal=2):
    ld.disk.mkdirs('/apps/MCP')
    ld.disk.put('/apps/MCP/APP.INF', b'inf')
    ld.disk.put('/apps/MCP/APP.BIN', b'x' * 100)
    for i in range(cal):
        ld.disk.put('/apps/MCP/CAL/c%d.cal' % i, b'cal%d' % i)


def test_app_delete_stat_and_details(esp, ld):
    put_app(ld)
    assert detail_of(esp.app_delete, '/apps/MCP/APP.BIN') == (7, L.E_BAD_ARG)         # not guarded: FILE_DELETE
    assert detail_of(esp.app_delete, '/apps/MCP', False) == (7, L.E_BAD_ARG)
    assert detail_of(esp.app_delete, '/apps/NONE/CAL/x.cal') == (6, L.E_BAD_ARG)
    assert detail_of(esp.link.request, P.APP_DELETE, b'/apps/MCP\0\x03') == (17, L.E_BAD_ARG)
    assert esp.app_delete_stat()['state'] == P.DEL_NONE
    s = esp.app_delete('/apps/MCP')
    assert s['state'] == P.DEL_WAITING and s['target'] == 1 and s['files'] == 4 and s['cal_files'] == 2 and s['folder'] == 'MCP' and s['batt'] == 8
    ld.advance(10)
    assert esp.app_delete_stat()['state'] == P.DEL_DONE and not ld.disk.isdir('/apps/MCP')


def test_app_delete_disk_read_error_detail8(esp, ld):
    put_app(ld)
    ld.read_error = True
    assert detail_of(esp.app_delete, '/apps/MCP') == (8, L.E_STATE) and ld.q is None


def test_app_delete_decline_pause_and_cond(esp, ld):
    put_app(ld)
    ld.op = FL.Operator('cancel', delay=1.0)
    esp.app_delete('/apps/MCP')
    ld.advance(5)
    assert esp.app_delete_stat()['state'] == P.DEL_DECLINED and ld.disk.isdir('/apps/MCP')
    assert detail_of(esp.app_delete, '/apps/MCP') == (3, L.E_STATE)                  # less than 60 s ago
    ld.advance(61)
    ld.op = FL.Operator('none')
    esp.app_delete('/apps/MCP')
    ld.advance(75)
    assert esp.app_delete_stat()['state'] == P.DEL_TIMEOUT and ld.disk.isdir('/apps/MCP')
    ld.advance(61)
    ld.batt = 3
    assert detail_of(esp.app_delete, '/apps/MCP') == (4, L.E_STATE)
    ld.batt = 8
    ld.op = FL.Operator('confirm', battery_at_ask=2)
    esp.app_delete('/apps/MCP')
    ld.advance(8)
    s = esp.app_delete_stat()
    assert s['state'] == P.DEL_COND and s['reason'] == 4 and ld.disk.isdir('/apps/MCP')


def test_file_ops_on_protected_targets_refused_detail_22(ld):
    put_app(ld)
    r = lambda cmd, payload: detail_of(ld.request, cmd, payload)           # noqa: E731
    pf = lambda p, fl=None: p.encode() + b'\0' + (bytes([fl]) if fl is not None else b'')    # noqa: E731
    assert r(L.FILE_DELETE, pf('/apps/MCP', 1)) == (22, L.E_STATE)
    assert r(L.FILE_DELETE, pf('/apps/MCP/CAL/c0.cal')) == (22, L.E_STATE)
    assert r(L.FILE_DELETE, pf('/apps/MCP/cal/c0.cal')) == (22, L.E_STATE)             # case-insensitive
    assert r(L.FILE_DELETE, pf('/apps/MCP/CaL/c0.cal')) == (22, L.E_STATE)
    assert r(L.FILE_DELETE, pf('/apps/MCP/CAL', 1)) == (22, L.E_STATE)
    assert r(L.FILE_WRITE, struct.pack('<IB', 0, 1) + pf('/apps/MCP/CAL/c0.cal') + b'zz') == (22, L.E_STATE)
    assert r(L.FILE_WRITE, struct.pack('<IB', 0, 1) + pf('/apps/MCP/CAL/new.cal') + b'zz') == (22, L.E_STATE)
    assert r(L.FILE_RENAME, pf('/apps/MCP/CAL/c0.cal') + pf('/apps/MCP/CAL/c9.cal')) == (22, L.E_STATE)
    assert r(L.FILE_RENAME, pf('/apps/MCP/APP.BIN') + pf('/apps/MCP/CAL/c9.cal')) == (22, L.E_STATE)
    assert ld.disk.data('/apps/MCP/CAL/c0.cal') == b'cal0'
    # not guarded: calibration installation via .new, APP.INF, TMP
    ld.request(L.FILE_WRITE, struct.pack('<IB', 0, 1) + pf('/apps/MCP/CAL/c5.cal.new') + b'zz')
    ld.request(L.FILE_RENAME, pf('/apps/MCP/CAL/c5.cal.new') + pf('/apps/MCP/CAL/c5.cal'))
    assert ld.disk.data('/apps/MCP/CAL/c5.cal') == b'zz'
    ld.request(L.FILE_DELETE, pf('/apps/MCP/APP.INF'))
    assert ld.disk.data('/apps/MCP/APP.INF') is None


def test_old_loader_without_bit20_does_not_guard(tmp_path):
    ld = FL.FakeLoaderL2(app_delete=False)
    put_app(ld)
    ld.request(L.FILE_DELETE, b'/apps/MCP/CAL/c0.cal\0')
    assert ld.disk.data('/apps/MCP/CAL/c0.cal') is None


def test_ctx_poll_terminal_reconnect_failure_propagates(ld):
    ctx = Ctx(ld, '/', log=lambda s: None, sleep=ld.advance, now=lambda: ld.t)
    ld.drops = [(ld.n + 1, 'before')]
    ld.reconnect_fail = None
    with pytest.raises(L.LinkLost):
        EL.poll_terminal(ctx, lambda: P.parse_app_delete_stat(ld.request(P.APP_DELETE_STAT)), P.DEL_TERMINAL, 10)
