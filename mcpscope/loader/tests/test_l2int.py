"""L2-C: end-to-end tests of stage L2 — the REAL loader code as a whole (channel src/ldr_esp.c, on-screen question
ldr_ask.c + ldr_espq.c + ldr_q.c, files and APP_DELETE ldr_files.c + ldr_appdel.c, loader update ldr_upd.c — along the same path
as loader.c proto_cmd / run_menu) against the REAL ESP module code 0.14.2 (mcpscope/esp/main/upd_logic.c, cfg_logic.c unchanged)
behind the L2-A reply window model (host/esp_mod.c). Model: host/intmodel.py (L0-B disk, host/files.c, host/esp_port.c).

In every test: S-7 — 0 violations (at every point where the loader could touch the NOR, the ESP module window is closed and will not
open); "apply" (frame 10 op 2) goes to the bus only after "update" is held for 2 s on the shown question."""
import os
import random
import struct
import sys
import zlib

import pytest
from conftest import M

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'host'))
import appmodel as A  # noqa: E402
import espmodel as EM  # noqa: E402
import intmodel as I  # noqa: E402

E = EM
IMG = EM.esp_image(20000, ver=b'0.14.3', seed=3)
IMG_CRC = zlib.crc32(IMG)
OLD = (EM.RUN_VER, EM.RUN_LEN, EM.RUN_CRC)


class Box:
    """Loader + ESP module; a single time — the loader l0_tick (channel waits advance it)."""

    def __init__(self, d):
        self.d = d
        self.seq = 0
        self.durations = {}

    @property
    def now(self):
        return self.d.now()

    def cmd(self, code, payload=b''):
        t0 = self.now
        st, out, text, det = self.d.ucmd(code, payload)
        dt = self.now - t0
        self.durations[code] = max(self.durations.get(code, 0), dt)
        return st, out, det, text

    def ok(self, code, payload=b''):
        st, out, det, text = self.cmd(code, payload)
        assert st == M.OK, (hex(code), st, det, text)
        return out

    def run(self, ms, down=0, xy=(0, 0)):
        """ms milliseconds in menu ticks of 16 ms (ESP module poll + question tick). → whether there was a confirmation."""
        end = self.now + ms
        c = 0
        while (self.now - end) & 0x80000000:
            c |= self.d.etick(self.now + 16, down, xy)
        return c

    def show(self):
        self.run(64)
        self.run(1100)

    def confirm(self):
        self.show()
        c = self.run(2100, 1, M.OK_XY)
        self.run(64)
        return c

    def decline(self):
        self.show()
        self.run(100, 1, M.NO_XY)
        self.run(64)

    def fw(self):
        return EM.Esp.fw(self.ok(EM.C_ESP_FW_STAT))

    def state(self):
        out = self.ok(EM.C_ESP_STATE)
        return EM.Esp.dsu(out[8:152])

    def send(self, img=IMG, flags=0, ver=b'0.14.3', piece=4064):
        out = self.ok(EM.C_ESP_FW_BEGIN, EM.Esp.begin(len(img), zlib.crc32(img), flags, ver))
        off = EM.Esp.fw(out)['dsu']['rx_next']
        for _ in range(4 * (len(img) // piece + 2)):
            if off >= len(img):
                break
            n = min(piece, len(img) - off)
            out = self.ok(EM.C_ESP_FW_DATA, EM.Esp.data_req(img, off, n))
            off = EM.Esp.fw(out)['dsu']['rx_next']
        return EM.Esp.fw(out)

    def try_send(self, img=IMG):
        """BEGIN + DATA without outcome checks (for random sequences)."""
        st, out, _, _ = self.cmd(EM.C_ESP_FW_BEGIN, EM.Esp.begin(len(img), zlib.crc32(img), 0, b'0.14.3'))
        for off in range(0, len(img), 4064):
            if st != M.OK:
                return
            st, out, _, _ = self.cmd(EM.C_ESP_FW_DATA, EM.Esp.data_req(img, off, min(4064, len(img) - off)))

    def apply_frames(self):
        return self.d.ep(I.EP_APPLY)


@pytest.fixture
def box(base_image):
    d = I.IntDisk()
    d.load_image(base_image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    d.set_self(0x02000000, 'mcpscope-ldr1')
    d.mod_reset(*OLD)
    d.set_now(1000)
    d.counts_reset()
    b = Box(d)
    yield b
    assert d.ep(I.EP_C7) == 0, 'S-7: ESP module window open at point %d' % d.ep(I.EP_C7_WHERE)


# ====================================================================== full USB path with a question
def test_full_usb_path_confirm_probe_and_confirm(box):
    """ESP module update over USB: BEGIN → DATA → READY → APPLY (question; nothing to the ESP module) → 2 s hold → "apply" → ESP module on trial with the new
    version → probe of the frame 9/10 path (BEGIN flag 1, DATA, PROBE_OK, CANCEL — flash is not written) → CONFIRM → new firmware."""
    b = box
    assert b.state()['run_ver'] == b'0.14.2'
    f = b.send()
    assert f['dsu']['state'] == EM.MS_READY and f['dsu']['src'] == 1
    f = EM.Esp.fw(b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC)))
    assert f['state'] == EM.EQ_WAIT and f['ch'] == EM.CH_USB and b.apply_frames() == 0
    assert b.d.q_busy()
    st, _, det, _ = b.cmd(EM.C_ESP_FW_BEGIN, EM.Esp.begin(len(IMG), IMG_CRC, 0, b'0.14.3'))
    assert (st, det) == (M.E_BUSY, 2)                       # question on screen: writes get "busy"
    assert b.d.ucmd(M.C_APP_DELETE, b'/apps/X\0\x01')[3] == 2
    assert b.fw()['state'] == EM.EQ_WAIT                    # reading is allowed
    assert b.apply_frames() == 0
    assert b.confirm() == 1
    assert b.apply_frames() == 1
    assert b.d.ep(I.EP_EQ_STATE) == EM.EQ_DONE
    n, note = b.d.screen(1)
    assert note[1].startswith('Module restarts into the new firmware')
    b.run(2000)                                             # the ESP module restarts no earlier than after 0.5 s
    s = b.state()
    assert s['flags'] & 1 and s['run_ver'] == b'0.14.3' and (s['run_len'], s['run_crc']) == (len(IMG), IMG_CRC)
    probe = bytes((i * 131 + 7) & 255 for i in range(8192))
    k9 = b.d.mod(EM.S_K9)
    f = b.send(probe, flags=1, ver=b'')
    assert f['dsu']['state'] == EM.MS_PROBE_OK and b.d.mod(EM.S_K9) > k9
    f = EM.Esp.fw(b.ok(EM.C_ESP_FW_CANCEL))
    assert f['dsu']['state'] == EM.MS_IDLE
    f = EM.Esp.fw(b.ok(EM.C_ESP_FW_CONFIRM))
    s = b.state()
    assert not s['flags'] & 1 and s['run_ver'] == b'0.14.3'
    assert b.apply_frames() == 1


@pytest.mark.parametrize('answer', ['decline', 'silent'])
def test_refused_drops_image_and_not_repeated(box, answer):
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    if answer == 'decline':
        b.decline()
    else:
        b.run(61000)
    f = b.fw()
    assert f['state'] == (EM.EQ_DECLINED if answer == 'decline' else EM.EQ_TIMEOUT)
    assert f['flags'] & EM.EQF_DROPPED and f['dsu']['state'] == EM.MS_IDLE     # the ESP module dropped the image (frame 10 op 4)
    assert b.apply_frames() == 0 and b.state()['run_ver'] == b'0.14.2'
    b.run(61000)
    b.send()                                                # the same image again — "not a new image"
    st, _, det, _ = b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    assert (st, det) == (M.E_STATE, 26)
    other = EM.esp_image(20000, ver=b'0.14.4', seed=5)
    b.send(other, ver=b'0.14.4')
    f = EM.Esp.fw(b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(other), zlib.crc32(other))))
    assert f['state'] == EM.EQ_WAIT
    b.decline()
    assert b.apply_frames() == 0


def test_other_image_within_60s_detail3(box):
    """Rule (b): ESP_FW_APPLY for another image earlier than 60 s after a decline — detail 3."""
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.decline()
    other = EM.esp_image(20000, ver=b'0.14.4', seed=5)
    b.send(other, ver=b'0.14.4')
    st, _, det, _ = b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(other), zlib.crc32(other)))
    assert (st, det) == (M.E_STATE, 3)
    b.run(60500)
    assert b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(other), zlib.crc32(other)))[0] == EM.EQ_WAIT


def test_wifi_path_poll_question_and_not_repeated(box):
    """Wi-Fi path: image over HTTP (the real upd_logic, source 2) → menu poll → question with the Wi-Fi channel; decline → the same image,
    received again over HTTP, does not cause a question (one memory for both paths); ESP_FW_APPLY of the same one — 26."""
    b = box
    assert b.d.http_image(IMG) == 0
    b.run(1500)
    f = b.fw()
    assert (f['state'], f['ch'], f['flags'] & EM.EQF_POLL) == (EM.EQ_WAIT, EM.CH_WIFI, EM.EQF_POLL)
    n, lines = b.d.screen(0, 7, b.now)
    b.decline()
    assert b.fw()['state'] == EM.EQ_DECLINED and b.apply_frames() == 0
    b.run(61000)
    assert b.d.http_image(IMG) == 0                         # the same image received over HTTP again (READY, source 2)
    for _ in range(3):
        b.run(20000)                                        # polls once per 1 s see READY — no question
        assert b.fw()['state'] == EM.EQ_DECLINED
    st, _, det, _ = b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    assert (st, det) == (M.E_STATE, 26)
    assert b.apply_frames() == 0


def test_wifi_path_confirm(box):
    b = box
    assert b.d.http_image(IMG) == 0
    b.run(1500)
    assert b.fw()['state'] == EM.EQ_WAIT
    assert b.confirm() == 1 and b.apply_frames() == 1
    assert b.d.ep(I.EP_EQ_STATE) == EM.EQ_DONE
    b.run(2000)
    assert b.state()['run_ver'] == b'0.14.3'


def test_image_replaced_during_question(box):
    """The HTTP image is replaced while the question is on screen: after confirmation the channel sees another image — state 7 (reason 19),
    "apply" is not sent; the next menu poll sees the new HTTP image and raises a NEW question (Wi-Fi channel) — also without "apply"."""
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.show()
    b.run(1500, 1, M.OK_XY)
    other = EM.esp_image(20000, ver=b'0.14.4', seed=6)
    assert b.d.http_image(other, b'0.14.4') == 0
    seen = set()
    for _ in range(40):
        b.run(16, 1, M.OK_XY)
        seen.add(b.d.ep(I.EP_EQ_STATE))
        if EM.EQ_FAIL_COND in seen:
            assert b.d.ep(I.EP_EQ_REASON) == 19
            break
    assert EM.EQ_FAIL_COND in seen and b.apply_frames() == 0
    b.run(64)
    b.run(64)
    f = b.fw()
    assert (f['state'], f['ch'], f['len']) == (EM.EQ_WAIT, EM.CH_WIFI, len(other)) and b.apply_frames() == 0
    b.decline()
    assert b.apply_frames() == 0


@pytest.mark.parametrize('what', ['battery', 'factory', 'silent'])
def test_conditions_after_confirm(box, what):
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.show()
    b.run(1900, 1, M.OK_XY)
    if what == 'battery':
        b.d.set_batt(3)
    elif what == 'factory':
        b.d.set_mode(1)
    else:
        b.d.mod_cfg(EM.M_SILENT, 1)
    b.run(300, 1, M.OK_XY)
    b.run(64)
    assert b.d.ep(I.EP_EQ_STATE) == EM.EQ_FAIL_COND
    assert b.d.ep(I.EP_EQ_REASON) == {'battery': 4, 'factory': 1, 'silent': 16}[what]
    assert b.apply_frames() == 0


def test_hold_short_or_first_second_never_applies(box):
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.run(64)
    b.run(3000, 1, M.OK_XY)                                 # a touch in the first second of display — not accepted until released
    b.run(64)
    for _ in range(20):
        b.run(1900, 1, M.OK_XY)                             # hold shorter than 2 s
        b.run(64)
    b.run(64000)
    assert b.d.ep(I.EP_EQ_STATE) == EM.EQ_TIMEOUT and b.apply_frames() == 0


def test_reboot_during_question_no_apply(box):
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.show()
    b.d.reset()                                             # REBOOT: the question is removed without "cancel"; the ESP module image stays READY
    b.run(5000)
    assert b.d.ep(I.EP_EQ_STATE) == EM.EQ_NONE and b.apply_frames() == 0
    assert b.state()['state'] == EM.MS_READY
    assert b.fw()['state'] == EM.EQ_NONE
    assert b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))[0] == EM.EQ_WAIT   # after REBOOT — allowed again
    assert b.confirm() == 1 and b.apply_frames() == 1


@pytest.mark.parametrize('delay_us', [600, 1500, 3000, 20000, 400000])
def test_menu_poll_late_answer_c7(box, delay_us):
    """Menu poll without a reply (the ESP module replies later than the 0.4 ms wait): in the same tick loader.c with the same now (taken before the poll) asks
    ldr_esp_nor_free before REBOOT / "Standard" / launch — the ESP module window may open at that moment (S-7)."""
    b = box
    b.d.mod_delay(10, 0, delay_us)
    b.run(5000)
    assert b.d.ep(I.EP_C7) == 0, b.d.ep(I.EP_C7_WHERE)


def test_restart_unsupported_on_0142(box):
    st, _, det, _ = box.cmd(EM.C_ESP_RESTART)
    assert (st, det) == (M.E_UNSUPPORTED, 21)


def test_net_set_password_not_left(box):
    pw = b'Pw-Secret-9876543'
    st, out, det, text = box.cmd(EM.C_ESP_NET_SET, EM.Esp.net(1, b'HomeNet', pw))
    assert st == M.OK, (det, text)
    assert box.d.scan(pw) == 0 and box.d.ep(I.EP_WIPES) >= 1


# ====================================================================== app deletion with a question
@pytest.fixture
def app(box):
    d = box.d
    assert A.install(d, 'MCP', A.make_app('MCP', '1.2', seed=1)) is None
    assert d.ucmd(M.C_MKDIR, b'/apps/MCP/CAL\0')[0] == M.OK
    st = d.ucmd(M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + b'/apps/MCP/CAL/X.cal.new\0' + b'c' * 300)[0]
    assert st == M.OK
    assert d.ucmd(M.C_FILE_RENAME, b'/apps/MCP/CAL/X.cal.new\0/apps/MCP/CAL/X.cal\0')[0] == M.OK
    return box


def test_app_delete_with_question(app):
    b = app
    assert b.d.ucmd(M.C_FILE_DELETE, b'/apps/MCP\0\x01')[3] == 22          # FILE_DELETE of a protected target — 22
    st, out, det, text = b.cmd(M.C_APP_DELETE, b'/apps/MCP\0\x01')
    assert st == M.OK and out[0] == 1
    st, _, det, _ = b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', 1, 1))
    assert (st, det) == (M.E_BUSY, 2)                                      # there is always only one question
    assert b.confirm() == 1
    b.run(64)
    s = b.ok(M.C_APP_DELETE_STAT)
    assert s[0] == 5 and b.d.listdir('/apps/MCP') is None


def test_app_delete_declined_and_esp_question_blocks_delete(app):
    b = app
    b.ok(M.C_APP_DELETE, b'/apps/MCP\0\x01')
    b.decline()
    assert b.ok(M.C_APP_DELETE_STAT)[0] == 2 and b.d.listdir('/apps/MCP') is not None
    b.send()                                                               # questions have their own 60 s: one about the ESP module may come right away
    assert b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))[0] == EM.EQ_WAIT
    st, _, det, _ = b.cmd(M.C_APP_DELETE, b'/apps/MCP\0\x01')
    assert (st, det) == (M.E_BUSY, 2)
    b.decline()
    assert b.apply_frames() == 0 and b.d.listdir('/apps/MCP') is not None


# ====================================================================== interruption at every step
def _steps(b):
    """Steps of the USB path (like the PC installer); each is a function without outcome checks (an interruption may change them)."""
    req = struct.pack('<II', len(IMG), IMG_CRC)
    st = [lambda: b.cmd(EM.C_ESP_STATE),
          lambda: b.cmd(EM.C_ESP_FW_BEGIN, EM.Esp.begin(len(IMG), IMG_CRC, 0, b'0.14.3'))]
    for off in range(0, len(IMG), 4064):
        st.append(lambda off=off: b.cmd(EM.C_ESP_FW_DATA, EM.Esp.data_req(IMG, off, min(4064, len(IMG) - off))))
    st += [lambda: b.cmd(EM.C_ESP_FW_APPLY, req),
           lambda: b.show(),
           lambda: b.run(2100, 1, M.OK_XY),
           lambda: b.run(64),
           lambda: b.run(2000),
           lambda: b.cmd(EM.C_ESP_STATE),
           lambda: b.cmd(EM.C_ESP_FW_CONFIRM)]
    return st


N_STEPS = 14


@pytest.mark.parametrize('k', range(N_STEPS))
@pytest.mark.parametrize('fault', ['pc_gone', 'loader_reboot', 'module_silent', 'module_deaf_once'])
def test_break_on_every_step(box, k, fault):
    """Interruption at step k: the PC vanished (then only the menu for 70 s) / loader restart / the ESP module went silent / the ESP module is deaf to one transfer.
    Invariants: "apply" — at most once and only after a 2 s hold; without confirmation the ESP module is not on the new firmware;
    S-7 — 0 (fixture check); the window is closed when the loader returns control; after an interruption the path can be gone through again."""
    b = box
    steps = _steps(b)
    assert len(steps) == N_STEPS
    confirmed_at = 9                                        # the step of holding "update" for 2 s
    for i, s in enumerate(steps):
        if i == k:
            if fault == 'pc_gone':
                b.run(70000)
                break
            if fault == 'loader_reboot':
                b.d.reset()
            elif fault == 'module_silent':
                b.d.mod_cfg(EM.M_SILENT, 1)
            else:
                tx = b.d.mod(EM.S_TX)
                b.d.L.mod_deaf_range(tx, tx + 1)
        r = s()
        if fault == 'module_silent' and i == k:
            b.d.mod_cfg(EM.M_SILENT, 0)
        if isinstance(r, tuple):
            assert b.d.ep(I.EP_OPEN) == 0                   # a PC command returns only with the window closed (S-7)
        if i < confirmed_at or (fault == 'loader_reboot' and k == confirmed_at):
            assert b.apply_frames() == 0, (i, k, fault)
    assert b.apply_frames() <= 1
    if b.apply_frames() == 0:
        b.run(3000)
        assert b.d.run_ver() == b'0.14.2'
    # after an interruption: again along the same path (the PC reads the state and starts over) — reaches the confirmed new firmware
    b.run(61000)
    s = b.state()
    if s['run_ver'] == b'0.14.3' and s['flags'] & 1:
        b.ok(EM.C_ESP_FW_CONFIRM)
    elif s['run_ver'] != b'0.14.3':
        if s['state'] in (EM.MS_RX, EM.MS_READY, EM.MS_FAILED):
            b.cmd(EM.C_ESP_FW_CANCEL)
        f = b.send()
        assert f['dsu']['state'] == EM.MS_READY, f
        st, out, det, text = b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
        if (st, det) == (M.E_STATE, 26):
            return                                          # a declined image is not asked about again until REBOOT — correct
        assert st == M.OK, (det, text)
        n0 = b.apply_frames()
        assert b.confirm() == 1 and b.apply_frames() == n0 + 1
        b.run(2000)
        b.ok(EM.C_ESP_FW_CONFIRM)
    s = b.state()
    assert s['run_ver'] == b'0.14.3' and not s['flags'] & 1


# ====================================================================== bypassing the question is impossible
@pytest.mark.parametrize('seed', range(4))
@pytest.mark.parametrize('control', [False, True])
def test_no_apply_without_confirmation_fuzz(app, seed, control):
    """Random sequences of ESP_*, FILE_*, APP_DELETE, REBOOT, touches without a 2 s hold, HTTP images and ESP module silence —
    the "apply" frame never goes to the bus; the calibration in CAL/ does not disappear."""
    b = app
    r = random.Random(seed)
    other = EM.esp_image(12000, ver=b'0.14.5', seed=9)
    acts = [
        lambda: b.cmd(EM.C_ESP_STATE),
        lambda: b.cmd(EM.C_ESP_FW_STAT),
        lambda: b.try_send(),
        lambda: b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC)),
        lambda: b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', r.getrandbits(32), r.getrandbits(32))),
        lambda: b.cmd(EM.C_ESP_FW_CONFIRM),
        lambda: b.cmd(EM.C_ESP_FW_CANCEL),
        lambda: b.cmd(EM.C_ESP_RESTART),
        lambda: b.cmd(r.choice(EM.ESP_CMDS), bytes(r.getrandbits(8) for _ in range(r.choice((0, 8, 16, 44, 108))))),
        lambda: b.cmd(M.C_APP_DELETE, b'/apps/MCP\0\x01'),
        lambda: b.cmd(M.C_FILE_DELETE, b'/apps/MCP/CAL/X.cal\0'),
        lambda: b.cmd(M.C_FILE_RENAME, b'/apps/MCP/CAL/X.cal\0/apps/MCP/X.cal\0'),
        lambda: b.d.http_image(other, b'0.14.5'),
        lambda: b.run(r.choice((16, 500, 1500))),
        lambda: b.run(r.choice((100, 1000, 1900)), 1, r.choice((M.OK_XY, M.NO_XY, M.OUTSIDE_XY))),
        lambda: b.run(61000),
        lambda: b.d.mod_cfg(EM.M_SILENT, r.getrandbits(1)),
        lambda: b.d.set_batt(r.choice((2, 5, 7, 0xFF))),
        lambda: b.d.reset(),
    ]
    if control:                                             # control: with a 2 s hold "apply" is sent — the check is not blind
        acts += [lambda: (b.try_send(), b.cmd(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC)), b.confirm())] * 6
    for _ in range(150):
        r.choice(acts)()
        if not control:
            assert b.apply_frames() == 0
    b.d.mod_cfg(EM.M_SILENT, 0)
    if control:
        assert b.apply_frames() > 0
    else:
        assert b.d.get('/apps/MCP/CAL/X.cal')[0] == 0


# ====================================================================== PC reply deadline (rule (a))
def test_command_duration_bound_vs_pc_timeout(box):
    """How long the loader holds an ESP_* command (loader time from receive to reply) with a silent and a "late replying" ESP module;
    the PC wait deadline (tools/l2 esp_lib.ESP_TIMEOUT_S) must exceed the sum of the worst menu tick and the worst command."""
    sys.path.insert(0, os.path.join(M.ROOT))
    from mcpscope.tools.l2 import esp_lib as EL
    b = box
    b.d.mod_cfg(EM.M_SILENT, 1)
    for c in EM.ESP_CMDS:
        pl = {EM.C_ESP_FW_BEGIN: EM.Esp.begin(len(IMG), IMG_CRC, 0, b'0.14.3'), EM.C_ESP_FW_APPLY: struct.pack('<II', 1, 1),
              EM.C_ESP_NET_SET: EM.Esp.net(1, b'Net', b'password1'), EM.C_ESP_FW_DATA: EM.Esp.data_req(IMG, 0, 200)}.get(c, b'')
        b.cmd(c, pl)
    silent = max(b.durations.values())
    assert silent <= 6300, b.durations                                       # ≈ 6.2 s
    assert EL.ESP_TIMEOUT_S * 1000 >= 7000
    assert EL.ESP_TIMEOUT_S * 1000 > 2 * silent + 3200                      # worst menu tick + worst command


# ====================================================================== question texts fit (rule (d))
# The loader font is the current stock firmware font (the loader does not call gfx_set_font, like r7j launcher.c); its look on the device —
# from an r7j screenshot of the launcher start (same context, same gfx_draw_text / gfx_text_width): glyph advance in columns
# 3…12 pixels (M — 11, "w" — 12, space — 8, lowercase — 8…9), lowercase height ≈ 11 pixels. Upper bound — 13 pixels for ANY glyph.
CHAR_MAX = 13
ASK_X, ASK_XMAX, ROW = 40, 1000, 36                         # loader.c draw_ask: text_wrap(40, y, 1000, …), line step 36
NOTE_X, NOTE_XMAX = 7 + 16, 7 + 16 * 63 - 8                 # draw_menu: text_wrap(M_X + 16, …, M_X + M_W − 8, …), two bands


def wrap_rows(s, x, xmax, w=CHAR_MAX):
    """Like loader.c text_wrap (greedy on spaces, gfx_text_width ≤ w · number of glyphs). → lines."""
    rows, ln = [], ''
    for word in s.split(' '):
        if not word:
            continue
        cand = ln + ' ' + word if ln else word
        if ln and x + w * len(cand) > xmax:
            rows.append(ln)
            ln = word
        else:
            ln = cand
    if ln or not rows:
        rows.append(ln)
    for r in rows:
        assert x + w * len(r) <= xmax or ' ' not in r, r   # only a word longer than the line does not fit
    return rows


def ask_layout(lines, w=CHAR_MAX):
    """Like draw_ask: title y = 30, then +50, each line takes as many rows as wrapping produced; a row starting no lower than
    UB_Y − 30 is drawn, otherwise it (and all after it) is not. → (y of the last row, whether all lines were drawn)."""
    y = 30 + 50
    for i, s in enumerate(lines[1:]):
        if y >= M.UB_Y - 30:
            return y, False
        y += ROW * len(wrap_rows(s, ASK_X, ASK_XMAX, w))
    return y, True


def worst_esp_lines():
    v = 'W' * 31
    return ['MODULE FIRMWARE UPDATE', 'Now:  v%s  length 4294967295 bytes, CRC-32 FFFFFFFF' % (v + 'W'),
            'New:  v%s' % (v + 'W'), '      length 4294967295 bytes, CRC-32 FFFFFFFF', 'Request from: Wi-Fi', 'Battery: 100%',
            'Do not power off the instrument while the module restarts.', 'Answer within 60 s. No answer = cancel.']


def worst_del_lines(target):
    hdr = {1: 'DELETE APPLICATION', 2: 'DELETE CALIBRATION FILE', 3: 'DELETE ALL CALIBRATION'}[target]
    ls = [hdr, 'App:    %s  v%s' % ('W' * 32, 'W' * 16), 'Folder: /apps/%s' % ('W' * 16)]
    if target == 2:
        ls += ['File:   CAL/%s' % ('W' * 48), 'Size:   4294967295 bytes', 'This calibration exists only on this instrument.']
    else:
        ls += ['Files:  4294967295, 4294967295 bytes',
               'Calibration (CAL/): 4294967295 files - they exist only on this instrument' if target == 1 else
               'This calibration exists only on this instrument.']
    return ls + ['Request from: Wi-Fi', 'Battery: 100%', 'Deleted files cannot be restored on the instrument.',
                 'Answer within 60 s. No answer = cancel.']


NOTES = ['Module update cancelled: image dropped, nothing changed',
         'Module update: no answer in 60 s, image dropped, nothing changed',
         'Module update refused: battery or state changed, nothing changed',
         'Module update FAILED: module answered BUSY_UPDATE',
         'Module update: apply sent, result not confirmed - the module may already be restarting into the new firmware',
         'Module restarts into the new firmware. Confirm it within 5 min or it returns to the old one',
         'Delete cancelled: nothing deleted', 'Delete: no answer in 60 s, nothing deleted',
         'Delete refused: battery or state changed, nothing deleted', 'Deleted: /apps/%s/CAL/%s' % ('W' * 16, 'W' * 48),
         'Delete FAILED: part of the files may remain']


@pytest.mark.parametrize('w', [8, 9, CHAR_MAX])
def test_texts_fit_screen_worst_fields(w):
    """Worst-case fields (versions of 32 chars, numbers of 10 digits, names of 16/48 chars) at glyph widths 8, 9 and 13 pixels: every question line
    fits in width with wrapping on spaces, all question lines are above the buttons; the result above the menu is at most two bands."""
    for lines in [worst_esp_lines()] + [worst_del_lines(t) for t in (1, 2, 3)]:
        y, all_drawn = ask_layout(lines, w)
        assert all_drawn and y <= M.UB_Y - 30 + ROW, (lines[0], y)
    for n in NOTES:
        assert len(wrap_rows(n, NOTE_X, NOTE_XMAX, w)) <= 2, n
    for s in ('MODULE UPDATE requested: lift your finger from the screen', 'DELETE requested: lift your finger from the screen',
              'MODULE UPDATE: sending "apply" to the module...', 'DELETE: removing files...'):
        assert len(wrap_rows(s, 40, 1000, w)) == 1
    for s in ('UPDATE', 'DELETE', 'CANCEL', 'hold 2 seconds'):
        assert 20 + w * len(s) <= M.UB_W - 10                        # button labels are inside the button


def test_texts_fit_screen_real_strings(box):
    """Lines built by the real loader (ldr_espq.c via ldr_q_view) — by the same rules, glyph width 13 pixels."""
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.run(64)
    n, lines = b.d.screen(0, 10, b.now)
    assert lines[1] == 'MODULE FIRMWARE UPDATE' and n >= 8
    y, ok = ask_layout(lines[1:])
    assert ok
    assert all(len(wrap_rows(s, ASK_X, ASK_XMAX)) == 1 for s in lines[1:])


def test_long_esp_command_breaks_hold(box):
    """Rework 1 ("update" review): "UPDATE" held for 1.2 s, then a PC command holds the tick for ≈ 6 s (the ESP module is silent) — the release
    is not seen during that time; two presses do not add up to a 2 s hold: after the delay a new touch and a full 2 s are needed."""
    b = box
    b.send()
    b.ok(EM.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC))
    b.show()
    assert b.run(1200, 1, M.OK_XY) == 0
    b.d.mod_cfg(EM.M_SILENT, 1)
    t0 = b.now
    b.cmd(EM.C_ESP_FW_STAT)
    assert b.now - t0 > 2000
    b.d.mod_cfg(EM.M_SILENT, 0)
    assert b.run(3000, 1, M.OK_XY) == 0                    # the "same" finger — the touch is reset, the hold does not count
    assert b.apply_frames() == 0 and b.d.ep(I.EP_EQ_STATE) == EM.EQ_WAIT
    b.run(64)                                              # released
    assert b.run(1900, 1, M.OK_XY) == 0
    b.run(64)
    assert b.confirm() == 1 and b.apply_frames() == 1      # a new touch and a full 2 s — confirmed
