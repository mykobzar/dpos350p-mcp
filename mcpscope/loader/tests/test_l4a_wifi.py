"""L4-A: the PC link over Wi-Fi in the loader (per the loader and ESP module specs; Ch-008) — end-to-end tests.

The REAL loader code: the channel src/ldr_wifi.c, both protocol parsers src/proto.c (USB) and src/ldr_wproto.c (Wi-Fi, the same
proto.c, a shared reply buffer), the model command dispatcher l1_cmd with the ldr_cur_ch channel, files, update, questions, the L2
channel src/ldr_esp.c — against the L2-A ESP module model (the REAL upd_logic.c, cfg_logic.c) with a TCP 5350 <-> kind 2, 3 frames
bridge following the ESP module 0.15.0 code (host/esp_tcp.c). The PC is host/wifimodel.py Pc: protocol frames over TCP and USB, menu ticks of 16 ms.

In every test (fixture): S-7 is 0 (at every point where the loader could touch NOR, the ESP module window is closed and will not
open); not a single reply dropped because of a busy buffer (n_busy_drops = 0, no race on the shared reply buffer); frames with a bad
checksum at the PC — 0."""
import os
import random
import struct
import sys
import zlib

import pytest
from conftest import M

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'host'))
import espmodel as EM  # noqa: E402
import wifimodel as W  # noqa: E402

OLD = (EM.RUN_VER, EM.RUN_LEN, EM.RUN_CRC)
MAX_REQ = 4096
DENIED = [EM.C_ESP_NET_SET, EM.C_ESP_NET_FORGET, EM.C_ESP_FW_BEGIN, EM.C_ESP_FW_DATA, EM.C_ESP_FW_APPLY,
          EM.C_ESP_FW_CONFIRM, EM.C_ESP_FW_STAT, EM.C_ESP_RESTART, EM.C_ESP_FW_CANCEL, W.C_USB_MODE,
          EM.C_ESP_FACTORY_RESET, EM.C_ESP_FACTORY_RESET_STAT]              # 3.1.0 (T8): the way back after a lost password - USB only
NEW = M.make_image(30000, version=0x02000001, build='mcpscope-ldr1b')


def P(p):
    return p.encode('latin-1') + b'\0'


class Box:
    def __init__(self, d):
        self.d = d
        self.pc = W.Pc(d)

    def run(self, ms, down=0, xy=(0, 0)):
        return self.pc.tick(max(1, ms // 16), down, xy)

    def confirm(self):
        """The question appeared (the screen is free), the first second, holding "update" for 2 s."""
        self.run(64)
        self.run(1100)
        c = self.run(2100, 1, M.OK_XY)
        self.run(64)
        return c

    def decline(self):
        self.run(64)
        self.run(1200)
        self.run(100, 1, M.NO_XY)
        self.run(64)

    def write(self, ch, path, data):
        for pl in M.fsmodel.file_write_payloads(path, data, MAX_REQ):
            st, _, det, text = self.pc.cmd(ch, M.C_FILE_WRITE, pl)
            assert st == M.OK, (ch, path, st, det, text)

    def stat(self, ch='usb'):
        st, out, _, _ = self.pc.cmd(ch, M.C_LOADER_UPDATE_STAT)
        assert st == M.OK
        return M.parse_stat(out)


def make_box(base_image, connect=True):
    d = W.WifiDisk()
    d.load_image(base_image)
    assert d.mount() == 0
    d.restart()
    d.reset()
    d.set_batt(7)
    d.set_self(0x02000000, 'mcpscope-ldr1')
    d.mod_reset(*OLD)
    d.set_now(1000)
    d.counts_reset()
    b = Box(d)
    if connect:
        d.tcp_connect()
    return b


def check_box(b):
    d = b.d
    assert d.ep(0) == 0, 'S-7: ESP module window open at point %d' % d.ep(1)
    assert d.w(W.WS_BUSYDROPS) == 0
    assert b.pc.par['wifi'].bad == 0 and b.pc.par['usb'].bad == 0


@pytest.fixture
def box(base_image):
    b = make_box(base_image)
    yield b
    check_box(b)


# ====================================================================== polling and load (Ch-008; following the loader spec)
def test_poll_periods_and_load(box):
    """No client: one kind 2 exchange every 250 ms, a 256-byte read. A client, no bytes: one exchange per menu tick (16 ms).
    The L2 poll (frame 10 op 0) is still once per 1000 ms, the exchanges do not spoil each other (not a single invalid reply)."""
    b, d = box, box.d
    d.tcp_close()
    b.run(200)
    x0, k0, t0 = d.w(W.WS_XCHG), d.mod(EM.S_OP10 + 0), d.now()
    n = 625                                             # 10 s in 16 ms ticks
    b.pc.tick(n)
    idle_x, idle_k, idle_dt = d.w(W.WS_XCHG) - x0, d.mod(EM.S_OP10 + 0) - k0, d.now() - t0
    assert 39 <= idle_x <= 41, idle_x                   # 10 s / 250 ms
    assert 9 <= idle_k <= 11, idle_k                    # L2 poll — 1 s
    over_idle = idle_dt - 16 * n                        # time in exchanges beyond the ticks, ms
    d.tcp_connect()
    b.run(100)
    x0, k0, t0 = d.w(W.WS_XCHG), d.mod(EM.S_OP10 + 0), d.now()
    b.pc.tick(n)
    link_x, link_k, link_dt = d.w(W.WS_XCHG) - x0, d.mod(EM.S_OP10 + 0) - k0, d.now() - t0
    over_link = link_dt - 16 * n
    assert n * 0.9 <= link_x <= n, link_x               # every tick — one exchange (quiet period)
    assert 8 <= link_k <= 11, link_k
    assert d.w(W.WS_BAD) == 0 and d.w(W.WS_BIG) == 0     # without PC bytes — a 256-byte read
    # load (for the report): share of time spent in exchanges; 0.86 ms per exchange by calculation
    print('LOAD idle: %d exchanges/10 s, +%d ms (%.2f %%); client: %d exchanges/%d ms, +%d ms (%.2f %%)' %
          (idle_x, over_idle, 100.0 * over_idle / idle_dt, link_x, link_dt, over_link, 100.0 * over_link / link_dt))
    assert over_idle <= 0.01 * idle_dt and over_link <= 0.08 * link_dt


# ====================================================================== every command over Wi-Fi and over USB
ALLOWED_SAME = [
    ('PING', W.C_PING, b'abc'),
    ('GET_INFO', M.C_GET_INFO, b''),
    ('GET_STATUS', M.C_GET_STATUS, b''),
    ('APP_LIST', M.C_APP_LIST, b''),
    ('APP_START bad', M.C_APP_START, b'NOPE\0'),
    ('BATTERY', M.C_BATTERY, b''),
    ('FILE_LIST', M.C_FILE_LIST, P('/')),
    ('FILE_READ', M.C_FILE_READ, struct.pack('<II', 0, 512) + P(M.LDR_FILE)),
    ('FILE_CRC', M.C_FILE_CRC, P(M.LDR_FILE)),
    ('FILE_WRITE apps', M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P('/apps/MCP/A.DAT') + b'x' * 100),
    ('FILE_WRITE .new', M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P(M.LDR_NEW) + b'x' * 100),
    ('FILE_WRITE loader', M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P(M.LDR_FILE) + b'x' * 100),
    ('FILE_WRITE root', M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P('/x.iso') + b'x'),
    ('MKDIR apps', M.C_MKDIR, P('/apps/MCP')),
    ('MKDIR root', M.C_MKDIR, P('/zzz')),
    ('FILE_DELETE loader', M.C_FILE_DELETE, P(M.LDR_FILE)),
    ('FILE_RENAME loader', M.C_FILE_RENAME, P(M.LDR_NEW) + P(M.LDR_FILE)),
    ('LOADER_UPDATE no file', M.C_LOADER_UPDATE, b''),
    ('LOADER_UPDATE_STAT', M.C_LOADER_UPDATE_STAT, b''),
    ('APP_DELETE no target', M.C_APP_DELETE, P('/apps/NONE') + b'\x01'),
    ('APP_DELETE_STAT', M.C_APP_DELETE_STAT, b''),
    ('ESP_STATE', EM.C_ESP_STATE, b''),
    ('0x053D free', 0x053D, b''),                      # 3.1.0: 0x053B, 0x053C are ESP_FACTORY_RESET and its STAT
    ('unknown', 0x0777, b''),
]


@pytest.mark.parametrize('name,code,pl', ALLOWED_SAME, ids=[a[0] for a in ALLOWED_SAME])
def test_command_same_as_usb(base_image, name, code, pl):
    """Every command except those forbidden over Wi-Fi answers over Wi-Fi the same as over USB (status, detail, data), on identical
    devices; /apps/MCP is created beforehand (writing into it is allowed on both channels)."""
    res = {}
    for ch in ('usb', 'wifi'):
        b = make_box(base_image)
        assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] in (M.OK, M.E_STATE)
        st, out, det, text = b.pc.cmd(ch, code, pl)
        res[ch] = (st, det, out)
        check_box(b)
    if code == M.C_LOADER_UPDATE_STAT:                  # [2] is the request channel: no request — 0 in both
        assert res['usb'] == res['wifi']
    elif code == EM.C_ESP_STATE:                        # frame numbers and ESP module time differ — status and length
        assert res['usb'][:2] == res['wifi'][:2] == (M.OK, 0) and len(res['usb'][2]) == len(res['wifi'][2]) == 292
    else:
        assert res['usb'] == res['wifi'], (name, res)


def test_link_stats_per_channel(box):
    """GET_LINK_STATS — each channel has its own counters (its own parser)."""
    b = box
    w0 = struct.unpack_from('<I', b.pc.wifi(W.C_GET_LINK_STATS)[1], 16)[0]     # the counters live since the model library started
    u0 = struct.unpack_from('<I', b.pc.usb(W.C_GET_LINK_STATS)[1], 16)[0]
    for _ in range(3):
        assert b.pc.wifi(M.C_GET_INFO)[0] == M.OK
    st, out, _, _ = b.pc.wifi(W.C_GET_LINK_STATS)
    su, outu, _, _ = b.pc.usb(W.C_GET_LINK_STATS)
    assert st == su == M.OK
    frames_w, frames_u = struct.unpack_from('<I', out, 16)[0], struct.unpack_from('<I', outu, 16)[0]
    assert frames_w - w0 == 4 and frames_u - u0 == 1      # three GET_INFO and LINK_STATS itself — only on Wi-Fi


@pytest.mark.parametrize('code', DENIED, ids=[hex(c) for c in DENIED])
def test_denied_over_wifi(box, code):
    """ESP_NET_SET, ESP_NET_FORGET, ESP_FW_*, ESP_RESTART, USB_MODE over Wi-Fi are refused with E_STATE, detail 32; not a single frame
    goes to the ESP module (except kind 2 and 10 op 0 polls); over USB the same command reaches its handling."""
    b, d = box, box.d
    pl = {EM.C_ESP_NET_SET: struct.pack('<III', 1, 4, 8) + b'home'.ljust(32, b'\0') + b'SECRETPW'.ljust(64, b'\0'),
          EM.C_ESP_FW_BEGIN: EM.Esp.begin(20000, 1, 0, b'0.14.3'), EM.C_ESP_FW_APPLY: struct.pack('<II', 1, 2),
          W.C_USB_MODE: b'\x00'}.get(code, b'')
    k11, k9, ops = d.mod(EM.S_K11), d.mod(EM.S_K9), [d.mod(EM.S_OP10 + i) for i in range(1, 8)]
    st, out, det, text = b.pc.wifi(code, pl)
    assert (st, det) == (M.E_STATE, W.DETAIL_DENY), (st, det, text)
    assert d.mod(EM.S_K11) == k11 and d.mod(EM.S_K9) == k9 and [d.mod(EM.S_OP10 + i) for i in range(1, 8)] == ops
    assert d.w(W.WS_DENIED) == 1
    if code != W.C_USB_MODE:                            # over USB — its own handling (frames to the ESP module or its refusal), not detail 32
        su, _, du, _ = b.pc.usb(code, pl)
        assert du != W.DETAIL_DENY
    if code == EM.C_ESP_NET_SET:                        # the password does not stay in the Wi-Fi channel buffers
        b.run(100)
        assert not d.L.wh_wlin_has(b'SECRETPW', 8)
        assert d.w(W.WS_REPLY_NZ) == 0


def test_admin_password_and_reset_denied_over_wifi(box):
    """3.1.0 (T8): ESP_NET_SET op 4 (admin password) and ESP_FACTORY_RESET never work by radio, also with a module 0.16.0: no frame 11
    goes out, no question is posted, the password does not stay in the Wi-Fi buffers."""
    b, d = box, box.d
    d.mod_cfg(EM.M_V0160, 1)
    k11 = d.mod(EM.S_K11)
    pl = struct.pack('<III', 4, 0, 12) + bytes(32) + b'ADMINSECRET9'.ljust(64, b'\0')
    for code, p in ((EM.C_ESP_NET_SET, pl), (EM.C_ESP_FACTORY_RESET, b''), (EM.C_ESP_FACTORY_RESET_STAT, b'')):
        st, out, det, text = b.pc.wifi(code, p)
        assert (st, det) == (M.E_STATE, W.DETAIL_DENY), (hex(code), st, det, text)
    b.run(100)
    assert d.mod(EM.S_K11) == k11 and d.mod(EM.S_OP11X + 4) == 0 and d.mod(EM.S_OP11X + 5) == 0
    assert not d.q_busy() and d.w(W.WS_DENIED) == 3
    assert not d.L.wh_wlin_has(b'ADMINSECRET9', 12) and d.w(W.WS_REPLY_NZ) == 0


@pytest.mark.parametrize('v0150,expect', [(1, (M.OK, 0)), (0, (5, 27))], ids=['module-0.15.0', 'module-older'])
def test_key_release_passes_over_wifi(box, v0150, expect):
    """L4-S (integration of A and B): ESP_KEY_RELEASE 0x053A is not forbidden over Wi-Fi (Ch-008) — it reaches its handling (frame 10 op 6
    to the ESP module): ESP module 0.15.0 — OK, 192 bytes (L4-B layout, flag 2 — DSF1 read); older — E_UNSUPPORTED, detail 27. Over USB —
    the same result. The key is not held — the device does not turn off. The channel exchanges do not interleave (check_box: S-7 = 0, invalid 0)."""
    b, d = box, box.d
    d.mod_cfg(16, v0150)                                # M_V0150 (host/esp_mod.c, L4-B)
    for ch in ('wifi', 'usb'):
        n6, den = d.mod(EM.S_OP10 + 6), d.w(W.WS_DENIED)
        st, out, det, text = getattr(b.pc, ch)(0x053A)
        assert (st, det) == expect, (ch, st, det, text)
        assert d.mod(EM.S_OP10 + 6) > n6 and d.w(W.WS_DENIED) == den, ch
        if st == M.OK:
            assert len(out) == 192 and struct.unpack_from('<I', out)[0] & 2 and out[8:12] == b'DSU1', ch
        b.run(200)


def test_mem_read_wifi_only_named_area(box):
    """MEM_READ over Wi-Fi — only [__load_start, __load_end) (model: 0x43100000…0x4310fcf4); outside — E_RANGE, detail 32."""
    b = box
    lo, hi = 0x43100000, 0x4310fcf4
    for a, n, ok in [(lo, 64, 1), (lo, hi - lo, 1), (hi - 16, 16, 1), (hi, 0, 1), (hi - 16, 17, 0), (lo - 4, 8, 0),
                     (0x43400000, 16, 0), (0x40000000, 4, 0), (hi + 4, 4, 0), (lo, 0xffffffff, 0), (0xfffffff0, 0x20, 0)]:
        st, _, det, _ = b.pc.wifi(M.C_MEM_READ, struct.pack('<II', a, n))
        assert (st == M.OK) == bool(ok) and (ok or (st, det) == (M.E_RANGE, W.DETAIL_DENY)), (hex(a), n, st, det)
        su, _, du, _ = b.pc.usb(M.C_MEM_READ, struct.pack('<II', a, n))
        assert su == M.OK                               # USB model: read without its own admission check (on the device — es_memread_ok)


def test_ascii_probe_and_repeat_cache_per_channel(box):
    """#VER over Wi-Fi — a text line; a repeat (cmd, seq) over Wi-Fi gets the reply from its own memory and is not executed again,
    while the same number over USB is executed (the channels have their own parsers)."""
    b, d = box, box.d
    import ctypes
    d.L.tcp_send(b'#VER\r\n', 6)
    raw = b''
    for _ in range(10):
        d.wtick(d.now() + 16)
        buf = ctypes.create_string_buffer(4096)
        n = d.L.tcp_recv(buf, 4096)
        raw += buf.raw[:n]
    assert raw.startswith(b'#OK,DPOS350P-MCP') and raw.endswith(b'\r\n'), raw
    pl = struct.pack('<IB', 0, 1) + P('/apps/MCP/R.DAT') + b'1'
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    b.pc.send('wifi', M.C_FILE_WRITE, pl, seq=77)
    assert b.pc.wait('wifi', 77)[2] == M.OK
    n0 = d.w(W.WS_CMD_WIFI)
    b.pc.send('wifi', M.C_FILE_WRITE, pl, seq=77)
    f = b.pc.wait('wifi', 77)
    assert f[2] == M.OK and f[3] & 4 and d.w(W.WS_CMD_WIFI) == n0    # F_CACHED, the command was not executed
    u0 = d.w(W.WS_CMD_USB)
    b.pc.send('usb', M.C_FILE_WRITE, pl, seq=77)
    f = b.pc.wait('usb', 77)
    assert f[2] == M.OK and not f[3] & 4 and d.w(W.WS_CMD_USB) == u0 + 1


# ====================================================================== "busy" from any channel
WRITES = [(M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P('/apps/MCP/B.DAT') + b'z'),
          (M.C_MKDIR, P('/apps/MCP/FPGA')),
          (M.C_FILE_DELETE, P('/apps/MCP/A.DAT')),
          (M.C_FILE_RENAME, P('/apps/MCP/A.DAT') + P('/apps/MCP/C.DAT')),
          (M.C_LOADER_UPDATE, b''),
          (M.C_APP_DELETE, P('/apps/MCP') + b'\x01')]


def prep_app(b):
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    b.write('usb', '/apps/MCP/A.DAT', b'a' * 3000)


def all_busy(b, why):
    for ch in ('usb', 'wifi'):
        for code, pl in WRITES:
            st, _, det, text = b.pc.cmd(ch, code, pl)
            assert st == M.E_BUSY, (why, ch, hex(code), st, det, text)
        assert b.pc.cmd(ch, M.C_FILE_LIST, P('/apps/MCP'))[0] == M.OK          # reading is allowed
        assert b.pc.cmd(ch, M.C_LOADER_UPDATE_STAT)[0] == M.OK


def test_busy_during_loader_update_question_from_wifi(box):
    """LOADER_UPDATE over Wi-Fi: a question on screen, STAT [2] = 1; write commands from both channels get "busy"; REBOOT is
    accepted and clears the question."""
    b, d = box, box.d
    prep_app(b)
    b.write('wifi', M.LDR_NEW, NEW)
    st, out, det, text = b.pc.wifi(M.C_LOADER_UPDATE)
    assert st == M.OK, (det, text)
    s = M.parse_stat(out)
    assert s['state'] == M.UPD_WAIT and s['channel'] == 1 and d.w(W.WS_UPD_CH) == 1
    b.run(64)
    assert d.phase() == 1
    all_busy(b, 'loader update question')
    assert b.stat('usb')['channel'] == 1
    assert b.pc.wifi(M.C_REBOOT)[0] == M.OK
    b.run(100)
    assert d.w(W.WS_REBOOTS) == 1


def test_busy_during_app_start_or_fpga_load(box):
    """An app start or an FPGA design load is in progress (ldr_other_busy, Usl-5) — writes from both channels get "busy"."""
    b, d = box, box.d
    prep_app(b)
    b.write('wifi', M.LDR_NEW, NEW)
    d.set_other_busy(1)
    for ch in ('usb', 'wifi'):
        for code, pl in WRITES[:5]:
            assert b.pc.cmd(ch, code, pl)[0] == M.E_BUSY, (ch, hex(code))
    d.set_other_busy(0)
    assert b.pc.wifi(*WRITES[0])[0] == M.OK


def test_busy_during_delete_question_from_wifi(box):
    """APP_DELETE over Wi-Fi — a question, APP_DELETE_STAT [2] = 1; writes from both channels get "busy"; declined — nothing deleted."""
    b, d = box, box.d
    prep_app(b)
    st, out, det, text = b.pc.wifi(M.C_APP_DELETE, P('/apps/MCP') + b'\x01')
    assert st == M.OK, (det, text)
    assert out[0] == 1 and out[2] == 1 and d.w(W.WS_DQ_CH) == 1
    b.run(64)
    all_busy(b, 'deletion question')
    b.decline()
    assert b.pc.usb(M.C_APP_DELETE_STAT)[1][0] == 2
    assert b.pc.usb(M.C_FILE_LIST, P('/apps/MCP'))[0] == M.OK


def test_busy_during_module_question_from_usb(box):
    """The ESP module firmware question (USB path): writing over Wi-Fi gets "busy"; the Wi-Fi channel keeps working meanwhile (reads)."""
    b, d = box, box.d
    prep_app(b)
    img = EM.esp_image(20000, ver=b'0.14.3', seed=3)
    st, out, _, _ = b.pc.usb(EM.C_ESP_FW_BEGIN, EM.Esp.begin(len(img), zlib.crc32(img), 0, b'0.14.3'))
    assert st == M.OK
    for off in range(0, len(img), 4064):
        assert b.pc.usb(EM.C_ESP_FW_DATA, EM.Esp.data_req(img, off, min(4064, len(img) - off)))[0] == M.OK
    st, out, det, _ = b.pc.usb(EM.C_ESP_FW_APPLY, struct.pack('<II', len(img), zlib.crc32(img)))
    assert st == M.OK and out[0] == EM.EQ_WAIT
    b.run(64)
    assert d.q_busy()
    for code, pl in WRITES:
        assert b.pc.wifi(code, pl)[0] == M.E_BUSY, hex(code)
    assert b.pc.wifi(EM.C_ESP_STATE)[0] == M.OK
    b.decline()
    assert d.ep(6) == EM.EQ_DECLINED


# ====================================================================== loader update over Wi-Fi
def test_loader_update_over_wifi_confirmed(box):
    """Loader update over Wi-Fi: temporary file, checksum check, LOADER_UPDATE (question, Wi-Fi channel), 2 s hold — replaced and verified;
    the temporary file is deleted; the PC sees the result over Wi-Fi."""
    b, d = box, box.d
    b.write('wifi', M.LDR_NEW, NEW)
    st, out, _, _ = b.pc.wifi(M.C_FILE_CRC, P(M.LDR_NEW))
    assert st == M.OK and struct.unpack_from('<I', out, 4)[0] == zlib.crc32(NEW)
    assert b.pc.wifi(M.C_LOADER_UPDATE)[0] == M.OK
    assert b.confirm() == 1
    s = b.stat('wifi')
    assert s['state'] == M.UPD_DONE and s['channel'] == 1
    assert d.get(M.LDR_FILE)[1] == NEW and d.get(M.LDR_NEW)[0] != 0


def test_loader_update_over_wifi_declined(box):
    b, d = box, box.d
    old = d.get(M.LDR_FILE)[1]
    b.write('wifi', M.LDR_NEW, NEW)
    assert b.pc.wifi(M.C_LOADER_UPDATE)[0] == M.OK
    b.decline()
    s = b.stat('wifi')
    assert s['state'] == M.UPD_DECLINED and s['channel'] == 1
    assert d.get(M.LDR_FILE)[1] == old
    st, _, det, _ = b.pc.wifi(M.C_LOADER_UPDATE)
    assert (st, det) == (M.E_STATE, M.UR['COOLDOWN'])


def test_no_loader_replacement_over_wifi_without_question(box):
    """M-1 over Wi-Fi: FILE_WRITE / FILE_RENAME / FILE_DELETE / MKDIR of the loader file are refused; /doom, /decoders — not over Wi-Fi."""
    b, d = box, box.d
    old = d.get(M.LDR_FILE)[1]
    b.write('wifi', M.LDR_NEW, NEW)
    for code, pl in [(M.C_FILE_RENAME, P(M.LDR_NEW) + P(M.LDR_FILE)),
                     (M.C_FILE_WRITE, struct.pack('<IB', 0, 1) + P(M.LDR_FILE) + NEW[:1000]),
                     (M.C_FILE_DELETE, P(M.LDR_FILE)), (M.C_MKDIR, P(M.LDR_FILE)),
                     (M.C_FILE_DELETE, P('/doom/doom1.wad'))]:
        st = b.pc.wifi(code, pl)[0]
        assert st != M.OK, hex(code)
    assert d.get(M.LDR_FILE)[1] == old
    assert d.get('/doom/doom1.wad')[0] == 0             # not deleted over Wi-Fi
    assert b.pc.usb(M.C_FILE_DELETE, P('/doom/doom1.wad'))[0] == M.OK   # over USB — yes (Zap-3, one-off)


# ====================================================================== link cut at every step
def install_steps(b, data):
    """Steps of installing a file over Wi-Fi (steps 3–6 of the install procedure): .new chunks, check, rename. -> list of (cmd, payload)."""
    steps = [(M.C_FILE_WRITE, pl) for pl in M.fsmodel.file_write_payloads('/apps/MCP/DATA.DAT.new', data, MAX_REQ)]
    steps.append((M.C_FILE_CRC, P('/apps/MCP/DATA.DAT.new')))
    steps.append((M.C_FILE_RENAME, P('/apps/MCP/DATA.DAT.new') + P('/apps/MCP/DATA.DAT')))
    return steps


@pytest.mark.parametrize('cut', ['partial_request', 'before_answer', 'after_answer'])
def test_tcp_drop_each_install_step(base_image, cut):
    """A TCP cut at every step of installing a file over Wi-Fi: (a) in the middle of a request, (b) the request arrived, the reply has not
    gone yet, (c) after the reply. After the cut: the USB channel works, a new Wi-Fi client is served from a clean parse, the working file
    is either the old one intact or the new one intact; repeating the installation from the start completes it with the new one."""
    old, new = b'O' * 9000, bytes(random.Random(5).randrange(256) for _ in range(9000))
    n_steps = len(install_steps(None, new))
    for k in range(n_steps):
        b = make_box(base_image)
        d = b.d
        assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
        b.write('usb', '/apps/MCP/DATA.DAT', old)
        steps = install_steps(b, new)
        for code, pl in steps[:k]:
            st = b.pc.wifi(code, pl)[0]
            assert st == M.OK, (cut, k, hex(code), st)
        code, pl = steps[k]
        fr = W.frame(code, 900 + k, pl)
        if cut == 'partial_request':
            d.L.tcp_send(fr[:len(fr) // 2], len(fr) // 2)
            b.run(48)
        elif cut == 'before_answer':
            d.L.tcp_hold(1)                             # the ESP module does not forward the reply to the PC
            d.L.tcp_send(fr, len(fr))
            b.run(48)
        else:
            d.L.tcp_send(fr, len(fr))
            b.run(200)
        d.tcp_close()
        d.L.tcp_hold(0)
        b.pc.par['wifi'] = W.Parser()
        b.pc.got['wifi'] = []
        b.run(200)
        assert d.w(W.WS_CONN) == 0 and not d.w(W.WS_OUT)
        assert b.pc.usb(M.C_GET_INFO)[0] == M.OK        # USB works
        cur = d.get('/apps/MCP/DATA.DAT')[1]
        assert cur in (old, new), (cut, k)
        d.tcp_connect()
        for code, pl in install_steps(b, new):          # repeat from the start
            st, _, det, text = b.pc.wifi(code, pl)
            assert st == M.OK, (cut, k, hex(code), st, det, text)
        assert d.get('/apps/MCP/DATA.DAT')[1] == new
        check_box(b)


@pytest.mark.parametrize('k', range(7))
def test_tcp_drop_each_update_step(base_image, k):
    """A TCP cut at every step of the loader update over Wi-Fi: after steps 0…k-1 the link breaks, the question and the replacement
    proceed on the device by themselves; a new client sees the outcome via STAT; the loader is intact (old or new), never replaced without confirmation."""
    b = make_box(base_image)
    d = b.d
    old = d.get(M.LDR_FILE)[1]
    pls = M.fsmodel.file_write_payloads(M.LDR_NEW, NEW, MAX_REQ)
    steps = [('w', i) for i in range(len(pls))] + [('crc', 0), ('upd', 0), ('stat', 0), ('confirm', 0), ('stat', 1)]
    steps = steps[:max(0, len(steps) - 7)] + steps[-7:]
    cut_at = len(steps) - 7 + k
    confirmed = False
    for i, (what, a) in enumerate(steps):
        if i == cut_at:
            d.tcp_close()
            b.run(100)
            b.pc.par['wifi'] = W.Parser()
            b.pc.got['wifi'] = []
        if what == 'w':
            if i >= cut_at:
                break
            assert b.pc.wifi(M.C_FILE_WRITE, pls[a])[0] == M.OK
        elif what == 'crc':
            if i >= cut_at:
                break
            assert b.pc.wifi(M.C_FILE_CRC, P(M.LDR_NEW))[0] == M.OK
        elif what == 'upd':
            if i >= cut_at:
                break
            assert b.pc.wifi(M.C_LOADER_UPDATE)[0] == M.OK
        elif what == 'stat':
            if i < cut_at:
                assert b.pc.wifi(M.C_LOADER_UPDATE_STAT)[0] == M.OK
        elif what == 'confirm':
            if d.busy():
                confirmed = b.confirm() == 1
    b.run(200)
    cur = d.get(M.LDR_FILE)[1]
    assert cur == (NEW if confirmed else old)
    d.tcp_connect()
    s = b.stat('wifi')
    if confirmed:
        assert s['state'] == M.UPD_DONE and s['channel'] == 1
    check_box(b)


def test_new_client_resets_parser_and_drops_answer(box):
    """Half a request from client A, then a new client B (ESP module: the new one evicts the previous): B is served from a clean parse,
    A's half is not executed; the reply that did not reach A is dropped."""
    b, d = box, box.d
    fr = W.frame(M.C_FILE_WRITE, 5, struct.pack('<IB', 0, 1) + P('/apps/MCP/X.DAT') + b'q' * 3000)
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    d.L.tcp_send(fr[:1000], 1000)
    b.run(64)
    d.tcp_connect()                                     # client B
    b.pc.par['wifi'] = W.Parser()
    st = b.pc.wifi(M.C_FILE_LIST, P('/apps/MCP'))
    assert st[0] == M.OK and b'X.DAT' not in st[1]
    assert d.w(W.WS_CONNS) >= 2
    d.L.tcp_hold(1)
    seq = b.pc.send('wifi', M.C_FILE_READ, struct.pack('<II', 0, 60000) + P(M.LDR_FILE))
    b.run(48)
    d.tcp_connect()
    d.L.tcp_hold(0)
    b.pc.par['wifi'] = W.Parser()
    b.pc.got['wifi'] = []
    b.run(64)
    assert not d.w(W.WS_OUT)
    assert b.pc.wait('wifi', seq, 10) is None           # A's reply does not reach the new client
    assert b.pc.wifi(M.C_GET_INFO)[0] == M.OK


# ====================================================================== two channels at once
def test_two_channels_interleaved_writes(box):
    """USB and Wi-Fi each write their own file in interleaved chunks, in the same menu ticks; the USB PC is slow (the reply takes 5
    ticks): the reply of one channel holds the shared buffer, the other waits, nothing is lost or mixed up."""
    b, d = box, box.d
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    du = bytes(random.Random(1).randrange(256) for _ in range(40000))
    dw = bytes(random.Random(2).randrange(256) for _ in range(40000))
    pu = M.fsmodel.file_write_payloads('/apps/MCP/U.DAT', du, MAX_REQ)
    pw = M.fsmodel.file_write_payloads('/apps/MCP/W.DAT', dw, MAX_REQ)
    d.L.hu_set_delay(5)
    iu = iw = 0
    su = sw = None
    for _ in range(4000):
        if su is None and iu < len(pu):
            su = b.pc.send('usb', M.C_FILE_WRITE, pu[iu])
        if sw is None and iw < len(pw):
            sw = b.pc.send('wifi', M.C_FILE_WRITE, pw[iw])
        b.pc.tick()
        for ch in ('usb', 'wifi'):
            for f in list(b.pc.got[ch]):
                b.pc.got[ch].remove(f)
                assert f[2] == M.OK, (ch, f)
                if ch == 'usb':
                    assert f[1] == su
                    su, iu = None, iu + 1
                else:
                    assert f[1] == sw
                    sw, iw = None, iw + 1
        if iu == len(pu) and iw == len(pw):
            break
    assert iu == len(pu) and iw == len(pw)
    assert d.get('/apps/MCP/U.DAT')[1] == du and d.get('/apps/MCP/W.DAT')[1] == dw
    assert d.w(W.WS_DROPS) == 0 and d.w(W.WS_STALLS) == 0


def test_big_answer_over_wifi_in_pieces_with_credit(box):
    """A reply longer than a kind 3 frame (FILE_READ of 60000 bytes) goes out in chunks <= 8140 bytes acknowledged by number; the PC gets it
    whole (frame checksum correct)."""
    b, d = box, box.d
    data = bytes(random.Random(9).randrange(256) for _ in range(60000))
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    b.write('usb', '/apps/MCP/BIG.DAT', data)
    st, out, _, _ = b.pc.wifi(M.C_FILE_READ, struct.pack('<II', 0, 60000) + P('/apps/MCP/BIG.DAT'))
    assert st == M.OK and out == data
    assert d.w(W.WS_DATA) >= 8 and d.tcp(W.TS_SEQGAPS) == 0


def test_wifi_client_not_reading_frees_shared_buffer(box):
    """The Wi-Fi client does not read (the ESP module ring to the PC is full): the reply is dropped after 5 s, the shared reply buffer is freed —
    USB answers again (otherwise one channel would hold the other forever)."""
    b, d = box, box.d
    data = bytes(60000)
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    b.write('usb', '/apps/MCP/Z.DAT', data)
    d.L.tcp_hold(1)
    for i in range(6):                                  # 6 × 60 000 > 256 KB of the ESP module ring
        b.pc.send('wifi', M.C_FILE_READ, struct.pack('<II', 0, 60000) + P('/apps/MCP/Z.DAT'))
        b.run(200)
    assert d.w(W.WS_OUT)
    seq = b.pc.send('usb', M.C_GET_INFO)
    b.run(1000)
    assert b.pc.wait('usb', seq, 1) is None             # USB waits: the shared buffer is held by the Wi-Fi reply
    b.run(5000)
    assert d.w(W.WS_STALLS) >= 1                        # the first one is dropped; the client's next requests from the ESP module ring — too
    assert b.pc.wait('usb', seq, 50)[2] == M.OK


# ====================================================================== REBOOT and NOR actions
def test_reboot_over_wifi_answer_delivered_first(box):
    """REBOOT over Wi-Fi: the OK reply reaches the ESP module (acknowledged by number) before the reboot; after the loader restarts the same
    TCP client is served, the first reply is not lost (the data frame number continues from the one the ESP module remembered)."""
    b, d = box, box.d
    seq = b.pc.send('wifi', M.C_REBOOT)
    got = None
    for _ in range(100):
        b.pc.tick()
        if d.w(W.WS_REBOOTS):
            got = b.pc.wait('wifi', seq, 1)
            break
    assert got is not None and got[2] == M.OK
    dseq = d.tcp(W.TS_DSEQ)
    assert dseq >= 1
    d.restart()                                         # loader restart; the ESP module and the TCP client are the same
    d.reset()
    d.set_batt(7)
    st = b.pc.wifi(M.C_GET_INFO)
    assert st[0] == M.OK and d.tcp(W.TS_SEQGAPS) == 0


@pytest.mark.parametrize('remembered', [1, 2, 5, 0xffffffff])
def test_data_frame_number_not_swallowed(box, remembered):
    """The ESP module remembers the last data frame number (from the previous loader session): the first reply of a new session is not a "repeat"."""
    b, d = box, box.d
    d.restart()
    d.reset()
    d.L.tcp_set_dseq(remembered)
    for _ in range(3):
        assert b.pc.wifi(M.C_GET_INFO)[0] == M.OK
    assert d.tcp(W.TS_SEQGAPS) == 0


def test_hold_finishes_answer_then_action(box):
    """A NOR action is waiting ("Standard", start): the channel takes nothing new but finishes the reply that is already going out; the action
    comes after the ESP module acknowledges the reply and with the window closed."""
    b, d = box, box.d
    data = bytes(60000)
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    b.write('usb', '/apps/MCP/H.DAT', data)
    d.L.tcp_hold(1)                                     # the PC does not read: the ESP module ring to the PC (256 KB) fills up, the credit runs out
    seqs = [b.pc.send('wifi', M.C_FILE_READ, struct.pack('<II', 0, 60000) + P('/apps/MCP/H.DAT')) for _ in range(5)]
    for _ in range(200):
        b.pc.tick()
        if d.w(W.WS_OUT) and d.w(W.WS_CREDIT) < 60000 and d.L.tcp_stat(W.TS_P2D_PEND) == 0:
            break
    assert d.w(W.WS_OUT)                                # the fifth reply is being sent, not enough credit
    d.L.wh_want_nor(1)
    seq2 = b.pc.send('wifi', M.C_GET_INFO)
    b.run(160)
    assert d.w(W.WS_ACTIONS) == 0                       # the reply has not gone — the action waits
    d.L.tcp_hold(0)
    for _ in range(100):
        b.pc.tick()
        if d.w(W.WS_ACTIONS):
            break
    assert d.w(W.WS_ACTIONS) == 1
    for s_ in seqs:
        assert b.pc.wait('wifi', s_, 1)[2] == M.OK       # all five replies went out before the action
    assert b.pc.wait('wifi', seq2, 1) is None           # nothing new was taken during this time
    assert b.pc.wait('wifi', seq2)[2] == M.OK           # taken afterwards


# ====================================================================== the L2 poll and the Wi-Fi channel together
def test_l2_poll_and_wifi_together_question_from_poll(box):
    """The ESP module accepted an image over HTTP (READY, source 2): the L2 poll posts a question (Wi-Fi channel, "poll" flag) while PC
    requests go over Wi-Fi; the exchanges do not interleave (no invalid reply either for the poll or for the channel); writes over Wi-Fi
    during the question get "busy"; an operator decline is frame 10 op 4."""
    b, d = box, box.d
    assert b.pc.usb(M.C_MKDIR, P('/apps/MCP'))[0] == M.OK
    img = EM.esp_image(20000, ver=b'0.14.3', seed=4)
    assert d.http_image(img) == 0
    k0 = d.mod(EM.S_OP10 + 0)
    for i in range(40):
        assert b.pc.wifi(M.C_FILE_LIST, P('/apps/MCP'))[0] == M.OK
        if d.q_busy():
            break
    assert d.q_busy() and d.ep(6) == EM.EQ_WAIT and d.w(W.WS_EQ_CH) == EM.CH_WIFI
    assert d.mod(EM.S_OP10 + 0) > k0
    assert b.pc.wifi(*WRITES[0])[0] == M.E_BUSY
    b.decline()
    assert d.ep(6) == EM.EQ_DECLINED and d.mod(EM.S_OP10 + 4) >= 1
    assert d.w(W.WS_BAD) == 0


def test_long_traffic_with_l2_poll_no_bad_exchange(box):
    """60 s of continuous requests over Wi-Fi and USB: the L2 poll runs once per 1 s (≈ 60), the channels answer, not a single invalid exchange."""
    b, d = box, box.d
    k0, t0 = d.mod(EM.S_OP10 + 0), d.now()
    n = 0
    while d.now() - t0 < 60000:
        assert b.pc.wifi(M.C_FILE_LIST, P('/'))[0] == M.OK
        if n % 5 == 0:
            assert b.pc.usb(M.C_FILE_LIST, P('/'))[0] == M.OK
        n += 1
    k = d.mod(EM.S_OP10 + 0) - k0
    assert 50 <= k <= 61, k
    assert d.w(W.WS_BAD) == 0 and n > 300


def test_esp_state_over_wifi_while_l2_poll(box):
    """ESP_STATE over Wi-Fi (frames 10, 11, 5, 8 inside the handling of a Wi-Fi request) — between channel exchanges, without interleaving."""
    b, d = box, box.d
    for _ in range(5):
        st, out, _, _ = b.pc.wifi(EM.C_ESP_STATE)
        assert st == M.OK and struct.unpack_from('<I', out)[0] == 0xf
        b.run(700)
    assert d.w(W.WS_BAD) == 0


# ====================================================================== ESP module silent, factory mode
def test_module_silent_backoff_and_c7(box):
    """The ESP module is silent: after an unanswered exchange the next one is not earlier than the window closes (3025 ms); after 8 in a
    row — 10 s; USB works; the ESP module is back — the client is served."""
    b, d = box, box.d
    d.tcp_close()
    b.run(300)
    d.mod_cfg(EM.M_SILENT, 1)
    x0, t0 = d.w(W.WS_XCHG), d.now()
    b.run(20000)
    x1 = d.w(W.WS_XCHG) - x0
    assert x1 <= 20000 // 3025 + 1, x1
    assert b.pc.usb(M.C_FILE_LIST, P('/'))[0] == M.OK
    b.run(40000)
    assert d.w(W.WS_FAILS) >= 8
    x2 = d.w(W.WS_XCHG)
    b.run(12000)
    assert d.w(W.WS_XCHG) - x2 <= 2
    d.mod_cfg(EM.M_SILENT, 0)
    d.tcp_connect()
    assert b.pc.wifi(M.C_GET_INFO, max_ticks=3000)[0] == M.OK


def test_factory_mode_no_wifi_exchange(box):
    """Factory mode: there is no Wi-Fi channel (not a single kind 2 frame), like the L2 poll."""
    b, d = box, box.d
    d.set_mode(EM.LDR_FACTORY)
    x0, r0 = d.w(W.WS_XCHG), d.tcp(W.TS_REQS)
    b.run(3000)
    assert d.w(W.WS_XCHG) == x0 and d.tcp(W.TS_REQS) == r0


def test_half_request_dropped_after_silence(box):
    """Half a request and 8 × 250 ms of silence — parsing starts over (proto.c proto_tick); the next request is answered."""
    b, d = box, box.d
    fr = W.frame(M.C_GET_INFO, 3, b'')
    d.L.tcp_send(fr[:8], 8)
    b.run(2500)
    assert b.pc.wifi(M.C_GET_INFO)[0] == M.OK


def test_client_switch_without_gap_no_stale_ack(box):
    """Client A made requests (N bytes taken), client B replaces it without a pause (ESP module: the new one evicts the previous, the ring
    from 0) and immediately sends a request: B is answered in full — A's stale "taken" does not go to the ESP module (only the new one is acknowledged)."""
    b, d = box, box.d
    for _ in range(5):
        assert b.pc.wifi(M.C_FILE_LIST, P('/'))[0] == M.OK
    assert d.w(W.WS_TAKEN) > 16
    d.tcp_connect()                                     # B, without closing A
    b.pc.par['wifi'] = W.Parser()
    b.pc.got['wifi'] = []
    st = b.pc.wifi(M.C_GET_INFO)
    assert st[0] == M.OK and d.w(W.WS_LOST) == 0
