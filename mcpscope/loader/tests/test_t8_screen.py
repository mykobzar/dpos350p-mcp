"""T8 (loader 3.1.0, change note Ч-050): ESP_FACTORY_RESET with the REAL screen part — the question of src/ldr_espq.c through
ldr_ask.c / ldr_q.c / ldr_text.c along the path of loader.c (host/files.c), against the real code of ESP module 0.16.0 behind the
reply window model (host/intmodel.py). Frame 11 op 5 reaches the bus only after "Reset" is held for 2 s on the shown question;
S-7 — 0 violations (fixture `box`). The picture of the question is compared with the picture images/loader-module-reset.png of the instructions."""
import ctypes
import os
import struct
import sys

import pytest
from conftest import M

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'host'))
import espmodel as EM  # noqa: E402
import fnui_shot as F  # noqa: E402
import intmodel as I  # noqa: E402
from test_l2int import box  # noqa: E402,F401

HOME, AP = b'HomeNet-5G', b'own access point 55'
PICTURE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'images', 'loader-module-reset.png')
STRIDE = 0x7fc


def set_up(b, **kw):
    b.d.module(EM.AUTH_SET_UP, home=HOME, ap=AP, **kw)


def stored(d):
    return [d.nv(b'wifi', b'ssid'), d.nv(b'espcfg', b'admin_pass'), d.nv(b'espcfg', b'ap_pass')]


def ask(b):
    return EM.Esp.rst(b.ok(EM.C_ESP_FACTORY_RESET))


def stat(b):
    return EM.Esp.rst(b.ok(EM.C_ESP_FACTORY_RESET_STAT))


def op5(b):
    return b.d.mod(EM.S_OP11X + 5)


def test_question_texts_hold_and_done(box):
    b, d = box, box.d
    set_up(b)
    assert ask(b)['state'] == EM.RQ_WAIT
    assert d.q_busy() and op5(b) == 0
    b.show()
    s = d.ui(b.now)
    assert s['title'] == 'Reset the module?'
    assert s['body'] == 'Asked from the PC over USB. The module forgets the home network and both passwords.'
    assert s['warn'] == ('After its restart the module opens a setup network with a public password. Anyone nearby can then '
                         'set it up.') and s['warnkind'] == 1
    assert (s['left'], s['right']) == ('Cancel', 'Reset: hold 2 s') and 55 <= s['secs'] <= 60
    assert b.cmd(EM.C_ESP_NET_FORGET)[:3:2] == (M.E_BUSY, 2)          # one question: writes are "busy"
    assert b.run(1900, 1, M.OK_XY) == 0 and op5(b) == 0               # 1.9 s is not a hold
    b.run(64)
    assert b.run(2100, 1, M.OK_XY) == 1
    b.run(64)
    assert op5(b) == 1 and stored(d) == [None] * 3
    assert stat(b)['state'] == EM.RQ_DONE and not d.q_busy()
    assert d.ui(b.now)['msg'] == 'The module settings are erased. Restart the module from the PC to open its setup network.'


def test_work_panel_between_confirmation_and_frame(box):
    b, d = box, box.d
    set_up(b)
    ask(b)
    b.show()
    end = b.now + 2200
    c = 0
    while not c and b.now < end:
        c = d.etick(b.now + 16, 1, M.OK_XY)                           # stops in the tick of the confirmation
    assert c == 1 and op5(b) == 0 and stat(b)['state'] == EM.RQ_SENDING
    s = d.ui(b.now)
    assert s['title'] == 'Resetting the module' and s['warn'] == 'Do not power off.' and 'left' not in s
    b.run(32)
    assert op5(b) == 1


@pytest.mark.parametrize('how', ['cancel', 'silence', 'short', 'early', 'outside'])
def test_nothing_is_sent_without_the_hold(box, how):
    """Cancel, 60 s of silence, a short touch, a touch in the first second, a touch outside the keys: no frame 11 op 5."""
    b, d = box, box.d
    set_up(b)
    ask(b)
    if how == 'early':
        b.run(64)                                                     # the question has just appeared
        assert b.run(900, 1, M.OK_XY) == 0
        assert b.run(1500, 1, M.OK_XY) == 0                           # the same touch goes on: still not accepted
        b.run(64)
    else:
        b.show()
    if how == 'cancel':
        b.run(100, 1, M.NO_XY)
        b.run(64)
        assert stat(b)['state'] == EM.RQ_DECLINED
        assert d.ui(b.now)['msg'] == 'Module reset cancelled. Nothing changed.'
    elif how == 'silence':
        b.run(61000)
        assert stat(b)['state'] == EM.RQ_TIMEOUT
        assert d.ui(b.now)['msg'] == 'Module reset: no answer in 60 s. Nothing changed.'
    elif how == 'short':
        assert b.run(1000, 1, M.OK_XY) == 0
        b.run(64)
        assert stat(b)['state'] == EM.RQ_WAIT
    elif how == 'outside':
        assert b.run(3000, 1, (400, 100)) == 0
        b.run(64)
        assert stat(b)['state'] == EM.RQ_WAIT
    assert op5(b) == 0 and None not in stored(d)
    if how in ('cancel', 'silence'):
        assert not d.q_busy()
        assert b.cmd(EM.C_ESP_FACTORY_RESET)[:3:2] == (M.E_STATE, 3)  # not again for 60 s


def test_reset_frame_goes_out_once_also_when_unverified(box):
    """Return 1 of A5 (N-3): the module goes silent right after the frame — state 8. The following menu ticks send no second reset."""
    b, d = box, box.d
    set_up(b)
    ask(b)
    b.show()
    end = b.now + 2200
    c = 0
    while not c and b.now < end:
        c = d.etick(b.now + 16, 1, M.OK_XY)
    assert c == 1 and d.ep(I.EP_RST) == 0
    d.mod_cfg(EM.M_SILENT_FROM_TX, d.mod(EM.S_TX) + 7)             # DSU1, DSC1 (2 x 3 transmissions), the frame; then silence
    b.run(64)
    assert stat_quiet(b) == EM.RQ_UNVERIFIED and d.ep(I.EP_RST) == 1 and op5(b) == 1
    b.run(10000)
    assert d.ep(I.EP_RST) == 1 and stat_quiet(b) == EM.RQ_UNVERIFIED
    assert d.ui(b.now)['msg'] == 'Module reset sent, but the module has not answered yet. Check it from the PC.'
    d.mod_cfg(EM.M_SILENT_FROM_TX, -1)
    b.run(3000)
    assert d.ep(I.EP_RST) == 1 and op5(b) == 1 and stored(d) == [None] * 3


def stat_quiet(b):
    return EM.Esp.rst(b.ok(EM.C_ESP_FACTORY_RESET_STAT))['state']


def test_old_module_message(box):
    b, d = box, box.d
    set_up(b, v0160=0)
    ask(b)
    assert b.confirm() == 1
    b.run(64)
    s = stat(b)
    assert (s['state'], s['reason']) == (EM.RQ_FAIL_MODULE, 15) and None not in stored(d)
    assert d.ui(b.now)['msg'] == 'The module was not reset: its version is too old. Nothing changed.'


def test_busy_module_message(box):
    b, d = box, box.d
    set_up(b)
    ask(b)
    d.mod_cfg(EM.M_CFG_LOCK, 1)
    assert b.confirm() == 1
    b.run(64)
    assert stat(b)['reason'] == 2 and None not in stored(d)
    assert d.ui(b.now)['msg'].startswith('The module was not reset: the instrument was busy')


def test_other_questions_and_the_reset_question_exclude_each_other(box):
    b, d = box, box.d
    set_up(b)
    ask(b)
    assert b.cmd(M.C_APP_DELETE, b'/apps/X\0\x01')[2] == 2            # delete question: busy
    assert b.cmd(M.C_LOADER_UPDATE)[0] != M.OK
    b.decline()
    b.run(61000)
    img = EM.esp_image(9000, seed=4)
    d.http_image(img)                                                 # an image over Wi-Fi: the module-update question takes the screen
    b.run(3000)
    assert d.ep(6) == EM.EQ_WAIT                                      # EP_EQ_STATE
    assert b.cmd(EM.C_ESP_FACTORY_RESET)[:3:2] == (M.E_BUSY, 2) and stat(b)['state'] == EM.RQ_DECLINED


def frame(b):
    fb = ctypes.string_at(b.d.L.hq_draw(b.now & 0xffffffff), F.H * STRIDE)
    out = bytearray()
    for y in range(F.H):
        for x in range(F.W):
            v = struct.unpack_from('<H', fb, y * STRIDE + 2 * x)[0]
            r, g, bl = v >> 11, v >> 5 & 63, v & 31
            out += bytes((r << 3 | r >> 2, g << 2 | g >> 4, bl << 3 | bl >> 2))
    return bytes(out)


def shown_at_47_s(b):
    set_up(b)
    t0 = b.now
    ask(b)
    b.run(13000 - (b.now - t0))
    assert b.d.ui(b.now)['secs'] == 47
    return frame(b)


def test_picture_of_the_question(box):
    """The panel as the loader draws it, against the stored picture. LDR_T8_WRITE_PICTURE=1 writes the picture instead."""
    got = shown_at_47_s(box)
    if os.environ.get('LDR_T8_WRITE_PICTURE') == '1':
        F.write_png(PICTURE, got)
    if not os.path.isfile(PICTURE):
        pytest.skip('no picture ask_module_reset.png')
    w, h, raw = F.read_png(PICTURE)
    x0, y0, x1, y1 = box.d.key_box(box.now, M.K_LEFT)
    top, bottom = 300 - (y1 + 16 - 300), y1 + 16                      # the panel is centred at row 300
    bad = sum(got[3 * (y * w + x):3 * (y * w + x) + 3] != raw[3 * (y * w + x):3 * (y * w + x) + 3]
              for y in range(top, bottom) for x in range(200, 822))
    assert (w, h) == (F.W, F.H) and bad == 0, bad
