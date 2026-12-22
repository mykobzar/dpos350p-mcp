"""L2-B: on-screen questions before replacing the ESP module firmware and before deleting an app, APP_DELETE /
APP_DELETE_STAT, the CAL/ guard in ldr_files.c, admission, detail codes, texts (per the loader spec).
The real loader code (src/ldr_ask.c, ldr_espq.c, ldr_appdel.c, ldr_q.c, ldr_files.c, ldr_upd.c) on the L0-B disk model;
L2-S integration: the channel to the ESP module is the real src/ldr_esp.c (interface ldr_esp.h), the ESP module behind it is a
frame-level stub host/esp_stubmod.c (the test sets the DSU1 state). Against the real ESP module code — tests/test_l2int.py."""
import os
import random
import struct
import sys

import pytest
from conftest import M, path

import appmodel as A

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
SRC = os.path.join(ROOT, 'mcpscope', 'loader', 'src')

IMG_LEN, IMG_CRC, IMG_VER = 1234567, 0xDEADBEEF, '0.14.3'
READY, IDLE, APPLYING = 2, 0, 3
SRC_CPU, SRC_HTTP = 1, 2
CAL1 = 'X_DEVICE.cal'
CAL2 = '12C00002940046207911891C202E12D0_0000C401.cal'          # 45 characters (calibration name of the build)


def P(p):
    return p.encode('latin-1') + b'\0'


def wr(p, data=b'd', fresh=1):
    return struct.pack('<IB', 0, fresh) + P(p) + data


def apply_pl(length=IMG_LEN, crc=IMG_CRC):
    return struct.pack('<II', length, crc)


def put_cal(dev, app, name, data):
    """A calibration placed the way the installer does it: *.new, then FILE_RENAME."""
    tn = name + '.new' if len(name) + 4 <= 48 else name.rsplit('.', 1)[0] + '.new'     # same as appinf.tmp_name
    tmp = '/apps/%s/CAL/%s' % (app, tn)
    assert dev.cmd(M.C_FILE_WRITE, wr(tmp, data))[0] == M.OK
    st, _, text, _ = dev.cmd(M.C_FILE_RENAME, P(tmp) + P('/apps/%s/CAL/%s' % (app, name)))
    assert st == M.OK, text


@pytest.fixture
def q(dev):
    """Two apps: MCP (CAL/ with two calibrations, TMP/) and OTHER; ESP module: running 0.14.2, no accepted image."""
    d = dev.d
    d.esp_reset()
    d.esp_run(1 << 6, 900000, 0x12345678, '0.14.2')
    assert A.install(d, 'MCP', A.make_app('MCP', '1.2', seed=1)) is None
    assert A.install(d, 'OTHER', A.make_app('Other', seed=2)) is None
    for p in ('/apps/MCP/CAL', '/apps/MCP/TMP', '/apps/OTHER/CAL'):
        assert dev.cmd(M.C_MKDIR, P(p))[0] == M.OK
    put_cal(dev, 'MCP', CAL1, b'c' * 3000)
    put_cal(dev, 'MCP', CAL2, b'k' * 500)
    put_cal(dev, 'OTHER', CAL1, b'o' * 100)
    d.put('/apps/MCP/TMP/state.bin', b's' * 700)
    return dev


def show(dev):
    """The question has appeared (the screen is free) and the first second has passed."""
    dev.run(48)
    dev.run(1100)


def confirm(dev):
    show(dev)
    c = dev.run(2100, 1, M.OK_XY)
    dev.run(48)
    return c


def decline(dev):
    show(dev)
    dev.tap(M.NO_XY)


def fw(dev):
    o = dev.d.fw_block(dev.now)
    return dict(state=o[0], left=o[1], channel=o[2], flags=o[3], reason=o[4], phase=o[5], batt=o[6],
                len=struct.unpack_from('<I', o, 8)[0], crc=struct.unpack_from('<I', o, 12)[0], dsu=o[24:168], raw=o)


def dstat(dev):
    st, o, _, _ = dev.cmd(M.C_APP_DELETE_STAT)
    assert st == M.OK and len(o) == 136
    z = lambda b: b.split(b'\0')[0].decode('latin-1')   # noqa: E731
    return dict(state=o[0], left=o[1], channel=o[2], target=o[3], reason=o[4], phase=o[5], batt=o[6],
                files=struct.unpack_from('<I', o, 8)[0], bytes=struct.unpack_from('<I', o, 12)[0],
                cal=struct.unpack_from('<I', o, 16)[0], flags=struct.unpack_from('<I', o, 20)[0], name=z(o[24:56]),
                version=z(o[56:72]), dir=z(o[72:88]), calname=z(o[88:136]))


def esp_ready(dev, src=SRC_CPU, length=IMG_LEN, crc=IMG_CRC, ver=IMG_VER):
    dev.d.esp_image(READY, length, crc, ver, src)


def ask_esp(dev, **kw):
    esp_ready(dev, **kw)
    return dev.cmd(M.C_ESP_FW_APPLY, apply_pl(kw.get('length', IMG_LEN), kw.get('crc', IMG_CRC)))


def ask_del(dev, p='/apps/MCP', tree=True):
    return dev.cmd(M.C_APP_DELETE, P(p) + (b'\x01' if tree else b''))


# ====================================================================== common mechanism: both questions
KINDS = ['esp', 'del']


def start(dev, kind):
    st, out, text, det = ask_esp(dev) if kind == 'esp' else ask_del(dev)
    assert st == M.OK, (text, det)
    return out


def qstate(dev, kind):
    return dev.d.eq_state() if kind == 'esp' else dev.d.dq_state()


def acted(dev, kind):
    """The irreversible action is done: "apply" went to the ESP module / the folder is gone."""
    if kind == 'esp':
        return dev.d.esp_counts()['apply'] > 0
    return dev.d.listdir('/apps/MCP') is None


@pytest.mark.parametrize('kind', KINDS)
def test_confirm_hold_2s(q, kind):
    start(q, kind)
    assert q.d.q_busy() and qstate(q, kind) == 1
    assert confirm(q) == 1
    assert qstate(q, kind) == 5 and acted(q, kind) and not q.d.q_busy()


@pytest.mark.parametrize('kind', KINDS)
def test_hold_shorter_than_2s_nothing(q, kind):
    start(q, kind)
    show(q)
    for ms in (100, 1000, 1900, 1984):
        assert q.run(ms, 1, M.OK_XY) == 0
        q.run(48)
        assert qstate(q, kind) == 1 and not acted(q, kind)


@pytest.mark.parametrize('kind', KINDS)
def test_first_second_ignored(q, kind):
    """A touch started within the first second of display is not accepted, even if held longer than 2 s."""
    start(q, kind)
    q.run(48)                                          # question shown
    q.run(500)
    assert q.run(3000, 1, M.OK_XY) == 0                # started at 0.5 s — does not count until released
    q.run(48)
    assert qstate(q, kind) == 1 and not acted(q, kind)
    q.run(48)
    assert confirm(q) == 1 and qstate(q, kind) == 5    # lift and touch again — works


@pytest.mark.parametrize('kind', KINDS)
def test_finger_on_screen_at_request(q, kind):
    q.run(100, 1, M.OK_XY)                             # finger already on the screen (where the button will be)
    start(q, kind)
    assert q.run(5000, 1, M.OK_XY) == 0
    n, lines = q.d.screen(0, 7, q.now)
    assert 'lift your finger' in lines[1]
    q.run(400)                                         # lifted for 0.4 s — not yet
    n, lines = q.d.screen(0, 7, q.now)
    assert 'lift your finger' in lines[1]
    q.run(200)
    n, lines = q.d.screen(0, 7, q.now)
    assert 'lift your finger' not in lines[1] and qstate(q, kind) == 1


@pytest.mark.parametrize('kind', KINDS)
def test_slide_off_and_outside(q, kind):
    start(q, kind)
    show(q)
    q.run(1500, 1, M.OK_XY)
    q.run(1000, 1, M.OUTSIDE_XY)                       # moved off the button — the count is reset
    q.run(1000, 1, M.OK_XY)                            # came back without lifting the finger — does not count
    q.run(48)
    q.tap(M.OUTSIDE_XY, 3000)                          # outside the buttons — nothing
    assert qstate(q, kind) == 1 and not acted(q, kind)


@pytest.mark.parametrize('kind', KINDS)
def test_decline(q, kind):
    start(q, kind)
    decline(q)
    assert qstate(q, kind) == 2 and not acted(q, kind) and not q.d.q_busy()


@pytest.mark.parametrize('kind', KINDS)
def test_silence_60s(q, kind):
    start(q, kind)
    q.run(59000)
    assert qstate(q, kind) == 1
    q.run(1100)
    assert qstate(q, kind) == 3 and not acted(q, kind) and not q.d.q_busy()


@pytest.mark.parametrize('kind', KINDS)
def test_reboot_and_usb_mode_accepted_during_question(q, kind):
    start(q, kind)
    show(q)
    assert q.cmd(M.C_USB_MODE, b'\x01')[0] == M.OK
    assert q.cmd(M.C_REBOOT)[0] == M.OK                # REBOOT clears the question (restart)
    q.d.reset()                                        # loader restart (the ESP module is not restarted)
    assert qstate(q, kind) == 0 and not q.d.q_busy() and not acted(q, kind)
    if kind == 'esp':
        assert 'C' not in q.d.esp_log()                # REBOOT clears the question without a refusal: "cancel" is not sent
        assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[0] == M.OK      # and the image is not "declined"


WRITES_DURING = [
    (M.C_FILE_WRITE, wr('/apps/OTHER/x.new')), (M.C_MKDIR, P('/apps/NEW1')), (M.C_FILE_DELETE, P('/apps/OTHER/ICON.565')),
    (M.C_FILE_RENAME, P('/apps/OTHER/APP.INF') + P('/apps/OTHER/APP2.INF')), (M.C_APP_DELETE, P('/apps/OTHER') + b'\x01'),
    (M.C_ESP_FW_APPLY, apply_pl()), (M.C_LOADER_UPDATE, b''), (M.C_APP_START, b'OTHER\0'),
]


@pytest.mark.parametrize('kind', KINDS)
def test_busy_during_question(q, kind):
    """While a question is on screen: writes and actions get "busy" (there is always only one question), reads are allowed."""
    start(q, kind)
    snap = q.d.walk('/')
    for code, pl in WRITES_DURING:
        st, _, text, det = q.cmd(code, pl)
        assert st == M.E_BUSY, (hex(code), st, text)
        if code in (M.C_APP_DELETE, M.C_ESP_FW_APPLY):
            assert det == 2
    assert q.d.walk('/') == snap and qstate(q, kind) == 1
    for code, pl in ((M.C_FILE_READ, struct.pack('<II', 0, 64) + P('/apps/MCP/APP.INF')), (M.C_APP_DELETE_STAT, b''),
                     (M.C_LOADER_UPDATE_STAT, b''), (M.C_FILE_CRC, P('/apps/MCP/APP.INF'))):
        assert q.cmd(code, pl)[0] == M.OK, hex(code)


def test_busy_during_loader_update_question(q):
    """The loader update question is on screen: APP_DELETE and ESP_FW_APPLY get "busy", detail 2."""
    new = M.make_image(26000, version=0x02000001, build='mcpscope-ldr1b')
    for st, *_ in q.write_file(M.LDR_NEW, new):
        assert st == M.OK
    assert q.update()[0] == M.OK
    assert ask_del(q)[::3] == (M.E_BUSY, 2)
    assert ask_esp(q)[::3] == (M.E_BUSY, 2)
    assert q.d.dq_state() == 0 and q.d.eq_state() == 0


@pytest.mark.parametrize('kind', KINDS)
def test_loader_update_refused_during_new_question(q, kind):
    new = M.make_image(26000, version=0x02000001, build='mcpscope-ldr1b')
    for st, *_ in q.write_file(M.LDR_NEW, new):
        assert st == M.OK
    start(q, kind)
    st, _, _, det = q.update()
    assert (st, det) == (M.E_BUSY, M.UR['BUSY']) and q.stat()['state'] == M.UPD_NONE


COND = [('batt3', lambda d: d.set_batt(3), 4), ('batt?', lambda d: d.set_batt(0xFF), 5),
        ('factory', lambda d: d.set_mode(1), 1), ('busy', lambda d: d.set_other_busy(1), 2)]


@pytest.mark.parametrize('kind', KINDS)
@pytest.mark.parametrize('name,change,reason', COND, ids=[c[0] for c in COND])
def test_conditions_after_confirm(q, kind, name, change, reason):
    """After confirmation the conditions are checked again: if not met — state 7 with a reason, no action."""
    start(q, kind)
    show(q)
    q.run(1900, 1, M.OK_XY)
    change(q.d)
    q.run(200, 1, M.OK_XY)
    q.run(48)
    assert qstate(q, kind) == 7 and not acted(q, kind)
    if kind == 'esp':
        assert fw(q)['reason'] == reason
    else:
        assert dstat(q)['reason'] == reason


@pytest.mark.parametrize('kind', KINDS)
def test_cooldown_60s(q, kind):
    start(q, kind)
    decline(q)
    q.run(30000)
    if kind == 'esp':
        st, _, _, det = ask_esp(q, crc=0x1111)             # a different image — but 60 s have not passed
        assert (st, det) == (M.E_STATE, 3)
        q.run(31000)
        assert ask_esp(q, crc=0x1111)[0] == M.OK
    else:
        assert ask_del(q)[::3] == (M.E_STATE, 3)
        q.run(31000)
        assert ask_del(q)[0] == M.OK


# ====================================================================== ESP module firmware
def test_esp_apply_details(q):
    d = q.d
    esp_ready(q)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl()[:7])[::3] == (M.E_BAD_LEN, 17)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl() + b'\0')[::3] == (M.E_BAD_LEN, 17)
    d.set_batt(3)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_STATE, 4)
    d.set_batt(0xFF)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_STATE, 5)
    d.set_batt(7)
    d.set_other_busy(1)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_BUSY, 2)
    d.set_other_busy(0)
    d.esp_mode(silent=1)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_STATE, 16)
    d.esp_mode()
    for st in (0, 1, 3, 4, 5, 6):
        d.esp_image(st, IMG_LEN, IMG_CRC, IMG_VER, SRC_CPU)
        assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_STATE, 18), st
    esp_ready(q)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl(IMG_LEN + 1))[::3] == (M.E_STATE, 19)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl(crc=IMG_CRC ^ 1))[::3] == (M.E_STATE, 19)
    assert q.d.esp_counts()['apply'] == 0 and q.d.eq_state() == 0
    d.set_mode(1)                                       # factory mode: ldr_gate admission, detail 1
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[::3] == (M.E_STATE, 1)
    assert q.cmd(M.C_APP_DELETE, P('/apps/MCP') + b'\x01')[::3] == (M.E_STATE, 1)
    assert q.cmd(M.C_APP_DELETE_STAT)[0] == M.OK       # reading is allowed
    d.set_mode(0)
    st, out, _, _ = q.cmd(M.C_ESP_FW_APPLY, apply_pl())
    assert st == M.OK and len(out) == 168 and out[0] == 1 and out[2] == 0 and out[3] & 1


def test_esp_apply_only_after_confirm_order(q):
    """The only "apply" comes after confirmation and after re-reading the state; with the shown len and crc."""
    st, out, _, _ = ask_esp(q)
    assert st == M.OK
    assert 'A' not in q.d.esp_log()
    log0 = q.d.esp_log()
    confirm(q)
    log = q.d.esp_log()[len(log0):]
    assert log == 'SAS', log          # L2-S, real channel: "state" (check), "apply", "state" (result)
    c = q.d.esp_counts()
    assert (c['apply'], c['apply_len'], c['apply_crc']) == (1, IMG_LEN, IMG_CRC)
    b = fw(q)
    assert b['state'] == 5 and b['len'] == IMG_LEN and b['crc'] == IMG_CRC and b['channel'] == 0
    n, note = q.d.screen(1)
    assert note == ['0', 'Module restarts into the new firmware. Confirm it within 5 min or it returns to the old one']


@pytest.mark.parametrize('what,reason', [('crc', 19), ('len', 19), ('ver', 19), ('src', 19), ('state', 18),
                                         ('silent', 16)])
def test_esp_image_changed_during_question(q, what, reason):
    """The image was replaced over HTTP (or vanished) while the question was on screen: after confirmation — state 7, no "apply"."""
    assert ask_esp(q)[0] == M.OK
    show(q)
    q.run(1900, 1, M.OK_XY)
    if what == 'crc':
        esp_ready(q, crc=IMG_CRC ^ 4)
    elif what == 'len':
        esp_ready(q, length=IMG_LEN - 4)
    elif what == 'ver':
        esp_ready(q, ver='0.14.4')
    elif what == 'src':
        esp_ready(q, src=SRC_HTTP)
    elif what == 'state':
        q.d.esp_image(1, IMG_LEN, IMG_CRC, IMG_VER, SRC_CPU)
    else:
        q.d.esp_mode(silent=1)
    q.run(200, 1, M.OK_XY)
    q.run(48)
    b = fw(q)
    assert (b['state'], b['reason']) == (7, reason) and q.d.esp_counts()['apply'] == 0
    assert q.d.screen(1)[1] == ['1', 'Module update refused: battery or state changed, nothing changed']


@pytest.mark.parametrize('res,reason,state,note', [
    (6, 10, 6, 'Module update FAILED: module answered WRITE'),
    (6, 1, 6, 'Module update FAILED: module answered BUSY_FPGA'),
    (6, 255, 6, 'Module update FAILED: module answered unknown'),
    (8, 0, 8, 'Module update: apply sent, result not confirmed - the module may already be restarting into the new '
              'firmware'),
])
def test_esp_apply_outcomes(q, res, reason, state, note):
    q.d.esp_mode(apply_res=res, apply_reason=reason)
    assert ask_esp(q)[0] == M.OK
    confirm(q)
    b = fw(q)
    assert b['state'] == state and b['reason'] == (reason if state == 6 else 0)
    assert q.d.screen(1)[1] == ['1', note]


@pytest.mark.parametrize('answer', ['decline', 'silent'])
@pytest.mark.parametrize('cancel_ok', [True, False])
def test_esp_refused_cancels_image(q, answer, cancel_ok):
    q.d.esp_mode(cancel_silent=0 if cancel_ok else 1)
    assert ask_esp(q)[0] == M.OK
    if answer == 'decline':
        decline(q)
    else:
        q.run(61000)
    b = fw(q)
    assert b['state'] == (2 if answer == 'decline' else 3)
    assert bool(b['flags'] & 4) == cancel_ok
    assert 'C' in q.d.esp_log() and q.d.esp_counts()['apply'] == 0
    assert q.d.screen(1)[1][1] == ('Module update cancelled: image dropped, nothing changed' if answer == 'decline' else
                                   'Module update: no answer in 60 s, image dropped, nothing changed')


def test_esp_not_repeated_usb(q):
    """The question is not repeated: a declined image (len, crc, version) gets detail 26 until the loader restarts,
    including after uploading the same image again and after any amount of time; a different image is allowed (after 60 s)."""
    assert ask_esp(q)[0] == M.OK
    decline(q)
    for wait in (61000, 600000):
        q.run(wait)
        assert ask_esp(q)[::3] == (M.E_STATE, 26)       # the same image "uploaded again" — READY again
    assert ask_esp(q, ver='0.14.4')[0] == M.OK          # a different version — a new image
    q.run(61000)
    assert q.d.eq_state() == 3
    assert ask_esp(q, ver='0.14.4')[::3] == (M.E_STATE, 26)
    assert ask_esp(q)[::3] == (M.E_STATE, 26)           # the previous one is still remembered
    q.run(61000)
    q.d.reset()                                         # loader restart: the memory is lost
    q.d.esp_reset()
    q.d.esp_run(1 << 6, 900000, 0x12345678, '0.14.2')
    assert ask_esp(q)[0] == M.OK
    assert q.d.esp_counts()['apply'] == 0


def test_esp_poll_wifi_path(q):
    """The Wi-Fi path: the poll sees READY from HTTP — a question with the Wi-Fi channel and flag 2; from the processor — no question."""
    esp_ready(q, src=SRC_CPU)
    assert q.d.poll(q.now) and q.d.eq_state() == 0
    esp_ready(q, src=SRC_HTTP)
    q.d.set_batt(3)
    q.d.poll(q.now)
    assert q.d.eq_state() == 0                          # battery below 40 % — the image waits
    q.d.set_batt(0xFF)
    q.d.poll(q.now)
    assert q.d.eq_state() == 0
    q.d.set_batt(7)
    q.d.set_mode(1)
    q.d.poll(q.now)
    assert q.d.eq_state() == 0                          # not the menu
    q.d.set_mode(0)
    q.d.set_other_busy(1)
    q.d.poll(q.now)
    assert q.d.eq_state() == 0
    q.d.set_other_busy(0)
    q.d.poll(q.now)
    b = fw(q)
    assert (b['state'], b['channel'], b['flags'] & 2) == (1, 1, 2)
    n, lines = q.d.screen(0, 7, q.now)
    q.run(48)
    n, lines = q.d.screen(0, 7, q.now)
    assert 'Request from: Wi-Fi' in lines
    q.d.poll(q.now)                                     # a poll during the question changes nothing
    confirm(q)
    assert fw(q)['state'] == 5 and q.d.esp_counts()['apply'] == 1


def test_esp_not_repeated_both_paths(q):
    """One rule for both paths (S-9): declined via the poll -> ESP_FW_APPLY of the same image gives 26; declined via USB -> the poll does not ask."""
    esp_ready(q, src=SRC_HTTP)
    q.d.poll(q.now)
    decline(q)
    for _ in range(5):
        q.run(61000)
        esp_ready(q, src=SRC_HTTP)                      # the same image accepted again
        q.d.poll(q.now)
        assert q.d.eq_state() == 2
    assert ask_esp(q, src=SRC_HTTP)[::3] == (M.E_STATE, 26)
    # a different image over USB, declined — the poll for the same image (now from HTTP) does not ask
    assert ask_esp(q, crc=0x2222)[0] == M.OK
    decline(q)
    q.run(61000)
    esp_ready(q, crc=0x2222, src=SRC_HTTP)
    q.d.poll(q.now)
    assert q.d.eq_state() == 2 and q.d.esp_counts()['apply'] == 0


def test_esp_poll_cooldown(q):
    assert ask_esp(q)[0] == M.OK
    decline(q)
    esp_ready(q, crc=0x3333, src=SRC_HTTP)
    q.d.poll(q.now)
    assert q.d.eq_state() == 2                          # a different image — not earlier than after 60 s
    q.run(61000)
    q.d.poll(q.now)
    assert q.d.eq_state() == 1


def test_esp_screen_texts(q):
    assert ask_esp(q)[0] == M.OK
    n, lines = q.d.screen(0, 7, q.now)
    assert lines[1:] == ['MODULE UPDATE requested: lift your finger from the screen']
    q.run(48)
    n, lines = q.d.screen(0, 7, q.now)
    hdr = lines[0].split()
    assert hdr[4] == 'UPDATE' and hdr[1] == '1'
    assert lines[1:] == [
        'MODULE FIRMWARE UPDATE',
        'Now:  v0.14.2  length 900000 bytes, CRC-32 12345678',
        'New:  v0.14.3',
        '      length 1234567 bytes, CRC-32 DEADBEEF',
        'Request from: USB',
        'Battery: 70%',
        'Do not power off the instrument while the module restarts.',
        'Answer within 60 s. No answer = cancel.',
    ]
    assert int(hdr[5]) == 6 and lines[1 + 6].startswith('Do not power')
    q.run(1100)
    for _ in range(200):                                # confirmation tick; "apply" on the next tick
        q.now += 16
        if q.d.tick(q.now, 1, M.OK_XY):
            break
    n, lines = q.d.screen(0, 7, q.now)
    assert lines[0].split()[0] == '1' and q.d.esp_counts()['apply'] == 0
    assert lines[1:] == ['MODULE UPDATE: sending "apply" to the module...', 'Do not power off the instrument.']
    q.now += 16
    q.d.tick(q.now, 1, M.OK_XY)
    assert q.d.esp_counts()['apply'] == 1


def test_esp_screen_unknown_crc_and_unprintable(q):
    q.d.esp_run(0, 0, 0, 'v\x01\x7fz')
    esp_ready(q)
    q.d.esp_ver_raw(b'0.1\x05\xff' + b'\0' * 27)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[0] == M.OK
    q.run(48)
    n, lines = q.d.screen(0, 4, q.now)
    assert lines[2] == 'Now:  version known, CRC unknown'
    assert lines[3] == 'New:  v0.1??'
    assert 'Battery: 40%' in lines


def test_esp_ver32_full_no_nul(q):
    esp_ready(q)
    q.d.esp_ver_raw(b'A' * 32)
    assert q.cmd(M.C_ESP_FW_APPLY, apply_pl())[0] == M.OK
    q.run(48)
    assert q.d.screen(0, 7, q.now)[1][3] == 'New:  v' + 'A' * 32


def test_fw_block_layout(q):
    q.d.set_batt(6)
    st, out, _, _ = ask_esp(q)
    assert st == M.OK
    assert out[0] == 1 and out[1] == 60 and out[2] == 0 and out[3] == 1 and out[4] == 0 and out[5] == 0 and out[6] == 6
    assert out[7] == 0 and struct.unpack_from('<II', out, 8) == (IMG_LEN, IMG_CRC) and out[16:24] == b'\0' * 8
    assert struct.unpack_from('<I', out, 24)[0] == 0x31555344 and struct.unpack_from('<I', out, 24 + 16)[0] == READY
    q.run(48)
    assert fw(q)['phase'] == 1


# ====================================================================== deletion
def test_app_delete_stat_fields_target1(q):
    st, out, _, _ = ask_del(q)
    assert st == M.OK and len(out) == 136
    s = dstat(q)
    files = {p: v for p, v in q.d.walk('/apps/MCP').items()}
    assert (s['state'], s['target'], s['channel'], s['batt'], s['flags']) == (1, 1, 0, 7, 1)
    assert s['files'] == len(files) and s['bytes'] == sum(len(v) for v in files.values())
    assert (s['cal'], s['name'], s['version'], s['dir'], s['calname']) == (2, 'MCP', '1.2', 'MCP', '')
    q.run(48)
    n, lines = q.d.screen(0, 7, q.now)
    assert lines[0].split()[4] == 'DELETE'
    assert lines[1:] == [
        'DELETE APPLICATION', 'App:    MCP  v1.2', 'Folder: /apps/MCP',
        'Files:  %d, %d bytes' % (s['files'], s['bytes']),
        'Calibration (CAL/): 2 files - they exist only on this instrument',
        'Request from: USB', 'Battery: 70%', 'Deleted files cannot be restored on the instrument.',
        'Answer within 60 s. No answer = cancel.']
    q.run(1100)
    for _ in range(200):
        q.now += 16
        if q.d.tick(q.now, 1, M.OK_XY):
            break
    assert q.d.screen(0, 7, q.now)[1][1:] == ['DELETE: removing files...', 'Do not power off the instrument.']
    assert q.d.listdir('/apps/MCP') is not None and dstat(q)['state'] == 4
    q.run(48)
    assert dstat(q)['state'] == 5 and q.d.listdir('/apps/MCP') is None
    assert q.d.get('/apps/OTHER/CAL/' + CAL1)[1] == b'o' * 100
    assert A.menu(q.d)['OTHER'][0] == A.ST_WHOLE
    assert q.d.screen(2)[1] == ['0', 'Deleted: /apps/MCP']


def test_app_delete_target2_cal_file(q):
    st, *_ = ask_del(q, '/apps/MCP/CAL/' + CAL2, tree=False)
    assert st == M.OK
    s = dstat(q)
    assert (s['target'], s['files'], s['bytes'], s['calname'], s['cal']) == (2, 1, 500, CAL2, 2)
    q.run(48)
    lines = q.d.screen(0, 7, q.now)[1]
    assert lines[1:6] == ['DELETE CALIBRATION FILE', 'App:    MCP  v1.2', 'Folder: /apps/MCP', 'File:   CAL/' + CAL2,
                          'Size:   500 bytes']
    assert lines[6] == 'This calibration exists only on this instrument.'
    confirm(q)
    assert dstat(q)['state'] == 5 and not q.exists('/apps/MCP/CAL/' + CAL2) and q.exists('/apps/MCP/CAL/' + CAL1)
    assert A.app_state(q.d, 'MCP')[0] == A.ST_WHOLE
    assert q.d.screen(2)[1] == ['0', 'Deleted: /apps/MCP/CAL/' + CAL2]


def test_app_delete_target3_cal_dir(q):
    assert ask_del(q, '/apps/MCP/CAL')[0] == M.OK
    s = dstat(q)
    assert (s['target'], s['files'], s['bytes']) == (3, 2, 3500)
    q.run(48)
    assert q.d.screen(0, 7, q.now)[1][1] == 'DELETE ALL CALIBRATION'
    confirm(q)
    assert dstat(q)['state'] == 5 and q.d.listdir('/apps/MCP/CAL') is None and A.app_state(q.d, 'MCP')[0] == A.ST_WHOLE
    assert q.d.screen(2)[1] == ['0', 'Deleted: /apps/MCP/CAL']


def test_app_delete_no_appinf_no_cal(q):
    q.d.unlink('/apps/OTHER/APP.INF')
    for p in list(q.d.walk('/apps/OTHER/CAL')):
        q.d.unlink(p)
    q.d.unlink('/apps/OTHER/CAL')
    assert ask_del(q, '/apps/OTHER')[0] == M.OK
    s = dstat(q)
    assert (s['flags'], s['cal'], s['name']) == (0, 0, '')
    q.run(48)
    lines = q.d.screen(0, 7, q.now)[1]
    assert 'App:    (APP.INF not readable)' in lines and 'Calibration (CAL/): none' in lines


def test_app_delete_unprintable_inf(q):
    q.d.put('/apps/OTHER/APP.INF', b'format=1\nname=Ab\x01\x80c\r\nversion=9\x1b\n')
    assert ask_del(q, '/apps/OTHER')[0] == M.OK
    q.run(48)
    assert 'App:    Ab??c  v9?' in q.d.screen(0, 7, q.now)[1]


@pytest.mark.parametrize('pl,st,det', [
    (P('/apps/NOPE') + b'\x01', M.E_BAD_ARG, 6),
    (P('/apps/MCP/CAL/none.cal'), M.E_BAD_ARG, 6),
    (P('/apps/MCP'), M.E_BAD_ARG, 7),                        # without the flag — not guarded
    (P('/apps/MCP/CAL'), M.E_BAD_ARG, 7),                    # empty / without the flag
    (P('/apps/MCP/APP.INF'), M.E_BAD_ARG, 7),
    (P('/apps/MCP/TMP') + b'\x01', M.E_BAD_ARG, 7),
    (P('/apps/MCP/CAL/x.new'), M.E_BAD_ARG, 7),
    (P('/apps/mcp') + b'\x01', M.E_BAD_ARG, 7),              # invalid path
    (P('/apps/MCP/../MCP') + b'\x01', M.E_BAD_ARG, 7),
    (P('/doom') + b'\x01', M.E_BAD_ARG, 7),
    (P(M.LDR_FILE), M.E_BAD_ARG, 7),
    (b'', M.E_BAD_ARG, 7),
    (P('/apps/MCP') + b'\x03', M.E_BAD_ARG, 17),
    (P('/apps/MCP') + b'\x01\x00', M.E_BAD_LEN, 17),
])
def test_app_delete_details(q, pl, st, det):
    snap = q.d.walk('/')
    assert q.cmd(M.C_APP_DELETE, pl)[::3] == (st, det)
    assert q.d.walk('/') == snap and dstat(q)['state'] == 0


def test_app_delete_admission_details(q):
    d = q.d
    for lv, det in ((3, 4), (0, 4), (0xFF, 5)):
        d.set_batt(lv)
        assert ask_del(q)[::3] == (M.E_STATE, det)
    d.set_batt(7)
    d.set_other_busy(1)
    assert ask_del(q)[::3] == (M.E_BUSY, 2)
    d.set_other_busy(0)
    assert dstat(q)['state'] == 0 and q.d.listdir('/apps/MCP') is not None


def test_app_delete_io_error_detail8(q):
    """A corrupted directory in the target (a folder with start cluster 0): the walk for the question fails — detail 8."""
    d = q.d
    d.mkdir('/apps/OTHER/ZQXSUB')
    d.put('/apps/OTHER/ZQXSUB/f.dat', b'f')
    img = d.raw(0, d.sectors())
    i = img.find(b'ZQXSUB     ')
    d.poke(i + 26, b'\0\0')
    assert d.mount() == 0
    assert ask_del(q, '/apps/OTHER')[::3] == (M.E_STATE, 8)
    assert q.exists('/apps/OTHER/APP.INF')


def test_app_delete_failure_state6(q):
    """Deletion failed (a read-only file): state 6, the reason is the protocol status; APP.INF was removed first."""
    d = q.d
    d.put('/apps/OTHER/ZQXRO.DAT', b'r' * 10)
    img = d.raw(0, d.sectors())
    i = img.find(b'ZQXRO   DAT')
    assert i >= 0
    d.poke(i + 11, bytes([img[i + 11] | 1]))
    assert d.mount() == 0
    assert ask_del(q, '/apps/OTHER')[0] == M.OK
    confirm(q)
    s = dstat(q)
    assert (s['state'], s['reason']) == (6, M.E_STATE)
    assert not q.exists('/apps/OTHER/APP.INF') and q.exists('/apps/OTHER/ZQXRO.DAT')
    assert q.d.screen(2)[1] == ['1', 'Delete FAILED: part of the files may remain']


@pytest.mark.parametrize('answer,state,note', [('decline', 2, 'Delete cancelled: nothing deleted'),
                                                ('silent', 3, 'Delete: no answer in 60 s, nothing deleted')])
def test_app_delete_refused_texts(q, answer, state, note):
    snap = q.d.walk('/')
    assert A.app_delete(q.d, '/apps/MCP', answer=answer)[0] == M.E_STATE
    assert dstat(q)['state'] == state and q.d.walk('/') == snap
    assert q.d.screen(2)[1] == ['1', note]


def test_app_delete_cond_text(q):
    assert ask_del(q)[0] == M.OK
    show(q)
    q.run(1900, 1, M.OK_XY)
    q.d.set_batt(2)
    q.run(200, 1, M.OK_XY)
    q.run(48)
    assert q.d.screen(2)[1] == ['1', 'Delete refused: battery or state changed, nothing deleted']
    assert q.d.listdir('/apps/MCP') is not None


def test_get_info_bit20_in_source():
    """GET_INFO +8 bits 19 and 20 — in loader.c (the model does not build GET_INFO; L2-S integration: both bits)."""
    src = open(os.path.join(SRC, 'loader.c'), encoding='utf-8').read()
    assert 'CAPS_LOADER_UPDATE | CAPS_ESP | CAPS_APP_DELETE' in src
    assert '#define CAPS_APP_DELETE   (1u << 20)' in open(os.path.join(SRC, 'ldr_appdel.c'), encoding='utf-8').read()


# ====================================================================== the CAL/ guard in ldr_files.c
GUARD = [
    ('/apps/MCP', 1, 1), ('/apps/MCP', 0, 0), ('/apps/MCP/CAL', 1, 3), ('/apps/MCP/CAL', 0, 0),
    ('/apps/MCP/cal', 1, 3), ('/apps/MCP/Cal', 1, 3), ('/apps/MCP/CAL/x.cal', 0, 2), ('/apps/MCP/CAL/x.cal', 1, 2),
    ('/apps/MCP/cal/x.cal', 0, 2), ('/apps/MCP/CAL/sub', 1, 2), ('/apps/MCP/CAL/sub/x.cal', 0, 2),
    ('/apps/MCP/CAL/x.new', 0, 0), ('/apps/MCP/CAL/x.NEW', 1, 0), ('/apps/MCP/CAL/x.cal.New', 0, 0),
    ('/apps/MCP/CAL/.new', 0, 2), ('/apps/MCP/CAL/sub/x.new', 0, 2), ('/apps/MCP/APP.INF', 1, 0),
    ('/apps/MCP/TMP', 1, 0), ('/apps/MCP/FPGA', 1, 0), ('/apps/MCP/CALX', 1, 0), ('/apps/MCP/TMP/CAL', 1, 0),
    ('/doom', 1, 0),
]


@pytest.mark.parametrize('p,tree,want', GUARD)
def test_guard_target(dev, p, tree, want):
    assert dev.d.guard(p, tree) == want


@pytest.mark.parametrize('p,fl', [('/apps/MCP', b'\x01'), ('/apps/MCP/CAL', b'\x01'), ('/apps/MCP/cal', b'\x01'),
                                  ('/apps/MCP/CAL/' + CAL1, b''), ('/apps/MCP/CAL/' + CAL1, b'\x01'),
                                  ('/apps/MCP/cal/' + CAL1, b''), ('/apps/MCP/CAL/' + CAL1.upper(), b'')])
def test_file_delete_guarded_22(q, p, fl):
    snap = q.d.walk('/')
    st, _, text, det = q.cmd(M.C_FILE_DELETE, P(p) + fl)
    assert (st, det) == (M.E_STATE, 22) and 'APP_DELETE' in text
    assert q.d.walk('/') == snap


def test_file_delete_unguarded_still_work(q):
    assert q.cmd(M.C_FILE_WRITE, wr('/apps/MCP/CAL/left.new', b'x'))[0] == M.OK
    assert q.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL/LEFT.NEW'))[0] == M.OK     # an installation leftover — via a plain FILE_DELETE
    assert q.cmd(M.C_FILE_DELETE, P('/apps/MCP/APP.INF'))[0] == M.OK
    assert q.cmd(M.C_FILE_DELETE, P('/apps/MCP/TMP') + b'\x01')[0] == M.OK
    assert q.cmd(M.C_FILE_DELETE, P('/apps/OTHER/CAL/' + CAL1))[::3] == (M.E_STATE, 22)


def test_cal_new_folder_with_calibration_not_deleted(q):
    """A folder "x.new" inside CAL/ (not created by commands; by the model) with a calibration inside: FILE_DELETE with the flag does not descend."""
    q.d.mkdir('/apps/MCP/CAL/x.new')
    q.d.put('/apps/MCP/CAL/x.new/inner.cal', b'i' * 50)
    st, _, _, det = q.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL/x.new') + b'\x01')
    assert st == M.E_STATE and det != 22
    assert q.d.get('/apps/MCP/CAL/x.new/inner.cal')[1] == b'i' * 50
    assert q.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL/x.new/inner.cal'))[::3] == (M.E_STATE, 22)


RENAME = [
    # (src, dst, expected status, detail)
    ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/CAL/' + CAL1, M.OK, 0),
    ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/CAL/other.cal', M.OK, 0),
    ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/CAL/b.new', M.OK, 0),
    ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/OTHER/CAL/' + CAL1, M.E_STATE, 22),   # another CAL/
    ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/' + CAL1, M.E_STATE, 22),         # out of CAL/
    ('/apps/MCP/CAL/' + CAL1, '/apps/MCP/CAL/z.cal', M.E_STATE, 22),               # a finished calibration
    ('/apps/MCP/CAL/' + CAL1, '/apps/MCP/CAL/%s.new' % CAL1, M.E_STATE, 22),
    ('/apps/MCP/CAL/' + CAL1, '/apps/MCP/x.dat', M.E_STATE, 22),
    ('/apps/MCP/x.new', '/apps/MCP/CAL/' + CAL1, M.E_STATE, 22),                  # from outside onto a finished one
    ('/apps/MCP/x.new', '/apps/MCP/CAL/y.new', M.E_STATE, 22),
    ('/apps/MCP/APP.INF', '/apps/MCP/CAL/' + CAL1, M.E_STATE, 22),
    ('/apps/MCP', '/apps/NEW', M.E_RANGE, 0),                                     # a folder: path_ok refuses earlier
    ('/apps/MCP/CAL', '/apps/MCP/C2', M.E_RANGE, 0),
    ('/apps/MCP/x.new', '/apps/MCP/y.dat', M.OK, 0),                              # outside CAL/ — as before
]


@pytest.mark.parametrize('src,dst,st,det', RENAME)
def test_file_rename_guard(q, src, dst, st, det):
    for p in ('/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/x.new'):
        assert q.cmd(M.C_FILE_WRITE, wr(p, b'NEWDATA'))[0] == M.OK
    cals = {p: v for p, v in q.d.walk('/').items() if '/CAL/' in p.upper() and not p.lower().endswith('.new')}
    got = q.cmd(M.C_FILE_RENAME, P(src) + P(dst))
    assert (got[0], got[3]) == (st, det), got[2]
    after = {p: v for p, v in q.d.walk('/').items() if '/CAL/' in p.upper() and not p.lower().endswith('.new')}
    if st != M.OK:
        assert after == cals
    else:
        assert set(cals) <= set(after)


@pytest.mark.parametrize('p,fresh,st', [
    ('/apps/MCP/CAL/' + CAL1, 1, 22), ('/apps/MCP/CAL/' + CAL1, 0, 22), ('/apps/MCP/CAL/new.cal', 1, 22),
    ('/apps/MCP/CAL/a.new', 1, 0), ('/apps/MCP/CAL/a.NEW', 0, 0), ('/apps/MCP/CAL/%s.new' % CAL1, 1, 0),
])
def test_file_write_cal_only_new(q, p, fresh, st):
    before = q.d.get('/apps/MCP/CAL/' + CAL1)[1]
    r = q.cmd(M.C_FILE_WRITE, struct.pack('<IB', 0, fresh) + P(p) + (b'' if fresh else b'Z'))
    if st:
        assert (r[0], r[3]) == (M.E_STATE, 22)
    else:
        assert r[0] == M.OK
    assert q.d.get('/apps/MCP/CAL/' + CAL1)[1] == before


# ====================================================================== calibration installation (.new -> name) — L3-V installer
class ModelLink:
    """The PC installer link (mcpscope/tools/l1/link.py Link) to the real loader code on the disk model: commands go through
    l1_cmd (like proto_cmd); GET_INFO and BATTERY, which the model does not build, follow the loader.c layout."""

    def __init__(self, dev):
        self.dev = dev

    def request(self, cmd, payload=b'', timeout=None):
        from mcpscope.tools.l1 import link as L
        if cmd == 0x0002:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HII', o, 2, 4096, 2 << 20, (1 | 1 << 16 | 1 << 17 | 1 << 18 | 1 << 20))
            struct.pack_into('<I', o, 12, 0x02010002)
            o[16:29] = b'mcpscope-ldr3'
            return bytes(o)
        if cmd == 0x0514:
            return bytes([7, 1, 0, 0, 0, 0, 0, 0])
        st, out, text, det = self.dev.cmd(cmd, payload)
        if st:
            raise L.DeviceError(cmd, st, text, det)
        return out

    def reconnect(self, wait_s=30.0):
        pass


def test_installer_plan_cal_against_loader(q, tmp_path):
    """The L3-V installer (tools/l3/installer.py plan_cal: write_tmp to the temporary name appinf.tmp_path, then FILE_RENAME) against
    the real ldr_files.c: both forms of the temporary name (`name.new` and `name without extension.new` for long ones) install;
    a repeated installation (replacing the previous calibration) does too."""
    sys.path.insert(0, ROOT)
    from mcpscope.tools.l3 import appinf as AI
    from mcpscope.tools.l3 import installer as I
    from mcpscope.tools.l3.guard import AppPolicy
    long_name = '12C00002940046207911891C202E12D0_DEVICE.cal'       # 44 characters: ".new" -> 48
    longer = '12C00002940046207911891C202E12D0_0000C4FF.cal'        # 45 characters: the extension is replaced
    assert AI.tmp_name(long_name) == long_name + '.new' and AI.tmp_name(longer) == longer[:-4] + '.new'
    data = {long_name: b'B' * 300, longer: b'C' * 900}
    paths = []
    for n, v in data.items():
        p = tmp_path / n
        p.write_bytes(v)
        paths.append(str(p))
    for stamp, mult in (('a', 1), ('b', 2)):
        if mult == 2:
            for n in data:
                data[n] = data[n][:1] * (len(data[n]) + 11)
                (tmp_path / n).write_bytes(data[n])
        ctx = I.make_ctx(ModelLink(q), AppPolicy('MCP'), str(tmp_path / 'rb'), log=lambda *a: None, sleep=lambda dt: None,
                         now=lambda: 0.0, stamp=stamp)
        I.execute(ctx, I.plan_cal(ctx, 'MCP', I.load_cal_files(paths), str(tmp_path / 'rb')))
        for n, v in data.items():
            assert q.d.get('/apps/MCP/CAL/' + n)[1] == v, n
        assert not [p for p in q.d.walk('/apps/MCP/CAL') if p.lower().endswith('.new')]
    assert q.d.get('/apps/MCP/CAL/' + CAL2)[1] == b'k' * 500          # the previous calibration is untouched


# ====================================================================== bypassing the question is impossible (sequence search)
CAL_FILES = ['/apps/MCP/CAL/' + CAL1, '/apps/MCP/CAL/' + CAL2, '/apps/OTHER/CAL/' + CAL1]
SPELL = ['/apps/MCP', '/apps/MCP/', '/apps/MCP/CAL', '/apps/MCP/cal', '/apps/MCP/CAL/', '/apps/MCP/CAL/' + CAL1,
         '/apps/MCP/cal/' + CAL1.lower(), '/apps/MCP/CAL/' + CAL1 + '.', '/apps/MCP/CAL/' + CAL1 + ' ',
         '/apps/MCP/CAL/X_DEVI~1.CAL', '/apps/MCP/CAL/../CAL/' + CAL1, '/apps/MCP/./CAL/' + CAL1, '/apps/MCP//CAL/' + CAL1,
         '/APPS/MCP/CAL/' + CAL1, '/apps/mcp/CAL/' + CAL1, '/apps/MCP/CAL/' + CAL2, '/apps/MCP/CAL/x.new',
         '/apps/MCP/CAL/%s.new' % CAL1, '/apps/MCP/CAL/sub', '/apps/MCP/x.new', '/apps/MCP/APP.INF', '/apps/MCP/TMP',
         '/apps/OTHER', '/apps/OTHER/CAL', '/apps/OTHER/CAL/' + CAL1, '/apps/OTHER/CAL/x.new', '/apps', '/']


def attempts(rnd=None):
    out = []
    for p in SPELL:
        for fl in (b'', b'\x01'):
            out.append((M.C_FILE_DELETE, P(p) + fl))
            out.append((M.C_APP_DELETE, P(p) + fl))
        out.append((M.C_FILE_WRITE, wr(p, b'W' * 10, 1)))
        out.append((M.C_FILE_WRITE, wr(p, b'W' * 10, 0)))
        out.append((M.C_MKDIR, P(p)))
    for s in SPELL:
        for t in SPELL:
            out.append((M.C_FILE_RENAME, P(s) + P(t)))
    out += [(M.C_ESP_FW_APPLY, apply_pl()), (M.C_ESP_FW_APPLY, apply_pl(crc=1)), (M.C_REBOOT, b''),
            (M.C_APP_DELETE_STAT, b''), (M.C_USB_MODE, b'\x01')]
    return out


def inv_ok(dev, cal0):
    """No calibration vanished or changed other than by installation from *.new; the app folders are in place; no "apply" went to
    the ESP module."""
    for p in CAL_FILES:
        r, data, _ = dev.d.get(p)
        if r != 0:
            return 'missing %s' % p
        if data != cal0[p] and data != b'W' * 10 and data != b'NEW':
            return 'changed %s' % p
    for a in ('/apps/MCP', '/apps/OTHER'):
        if dev.d.listdir(a) is None:
            return 'missing %s' % a
    if dev.d.esp_counts()['apply']:
        return 'apply went to the ESP module'
    return None


def no_confirm_touches(dev, rnd):
    """Touches without confirmation: "cancel", outside the buttons, "yes" shorter than 2 s, silence."""
    k = rnd.randrange(5)
    if k == 0:
        dev.tap(M.NO_XY)
    elif k == 1:
        dev.tap(M.OUTSIDE_XY, rnd.randrange(16, 4000))
    elif k == 2:
        dev.run(rnd.randrange(16, 1900), 1, M.OK_XY)
        dev.run(32)
    elif k == 3:
        dev.run(rnd.randrange(16, 70000))
    else:
        dev.run(16)


def test_no_bypass_every_single_and_pair(q):
    """Every pool command and every pair (not done on a copy of the same disk: the state accumulates — that is stricter)."""
    esp_ready(q)
    cal0 = {p: q.d.get(p)[1] for p in CAL_FILES}
    pool = attempts()
    rnd = random.Random(5)
    for code, pl in pool:
        q.cmd(code, pl)
        no_confirm_touches(q, rnd)
        assert inv_ok(q, cal0) is None, (hex(code), pl[:70])
        if code == M.C_REBOOT:
            q.d.reset()
    small = [a for a in pool if a[0] != M.C_FILE_RENAME] + rnd.sample([a for a in pool if a[0] == M.C_FILE_RENAME], 60)
    for a in small:
        for b in small[::3]:
            for code, pl in (a, b):
                q.cmd(code, pl)
                if code == M.C_REBOOT:
                    q.d.reset()
            q.run(16)
            e = inv_ok(q, cal0)
            assert e is None, (e, hex(a[0]), a[1][:60], hex(b[0]), b[1][:60])
    q.run(61000)


@pytest.mark.parametrize("seed", range(40))
def test_no_bypass_random_sequences(q, seed):
    """Random sequences of commands, touches (without holding "yes" for 2 s), ESP module image changes, battery and REBOOT."""
    rnd = random.Random(1000 + seed)
    cal0 = {p: q.d.get(p)[1] for p in CAL_FILES}
    pool = attempts()
    esp_ready(q, src=SRC_HTTP)
    for step in range(400):
        r = rnd.random()
        if r < 0.7:
            code, pl = rnd.choice(pool)
            q.cmd(code, pl)
            if code == M.C_REBOOT:
                q.d.reset()
        elif r < 0.8:
            esp_ready(q, src=rnd.choice((SRC_CPU, SRC_HTTP)), crc=rnd.choice((IMG_CRC, 1, 2)))
            q.d.poll(q.now)
        elif r < 0.85:
            q.d.set_batt(rnd.choice((3, 4, 7, 0xFF)))
        else:
            no_confirm_touches(q, rnd)
        e = inv_ok(q, cal0)
        assert e is None, (seed, step, e)


def test_hold_confirms_only_after_question_shown_full_2s(q):
    """A check of the check itself: the same touches with a 2 s hold — the action happens (the search above is not blind)."""
    cal0 = {p: q.d.get(p)[1] for p in CAL_FILES}
    assert ask_del(q, '/apps/MCP/CAL/' + CAL1, tree=False)[0] == M.OK
    confirm(q)
    assert inv_ok(q, cal0) == 'missing /apps/MCP/CAL/' + CAL1
