"""L4-A: end-to-end model of the loader Wi-Fi channel — the REAL loader code (src/ldr_wifi.c channel, src/proto.c as two
instances — USB and Wi-Fi via src/ldr_wproto.c with a shared reply buffer, the model command dispatcher l1_cmd with the channel ldr_cur_ch,
ldr_files.c, ldr_upd.c, ldr_esp.c, questions) on the L0-B disk model against the L2-A ESP module model (host/esp_mod.c: the REAL
upd_logic.c, cfg_logic.c of the ESP module) with a TCP ↔ frames of kinds 2, 3 bridge per the ESP module code 0.15.0 (host/esp_tcp.c, spilink.c:454-560).

    d = WifiDisk(); d.load_image(...); d.mount(); d.restart()
    d.mod_reset(); d.tcp_connect()
    pc = Pc(d)                                   # PC side: protocol version 1 frames over TCP and over USB
    st, out, det, text = pc.wifi(C_GET_INFO)     # request over TCP 5350, menu ticks until the reply
"""
import ctypes
import os
import struct
import subprocess
import zlib

import ldrmodel as LM
import intmodel as IM

SOURCES = IM.SOURCES + [os.path.join(LM.HERE, 'proto2_host.c')]
DEPENDS = IM.DEPENDS + [os.path.join(LM.HERE, f) for f in ('proto2_host.c', 'wifi_host.c', 'esp_tcp.c')] + \
    [os.path.join(LM.SRC, f) for f in ('ldr_wifi.c', 'ldr_wifi.h', 'ldr_wproto.c', 'proto.c')]
(WS_CONN, WS_TAKEN, WS_CREDIT, WS_DSEQ, WS_OUT, WS_FAILS, WS_XCHG, WS_BAD, WS_DATA, WS_CONNS, WS_DROPS, WS_STALLS, WS_DENIED,
 WS_BUSYDROPS, WS_FRAMES_OUT, WS_REBOOTS, WS_ACTIONS, WS_CMD_USB, WS_CMD_WIFI, WS_REPLY_NZ, WS_CUR_CH, WS_BIG, WS_UPD_CH,
 WS_DQ_CH, WS_EQ_CH, WS_LOST, WS_WIPES) = range(27)
TS_CONN, TS_ON, TS_REQS, TS_DFRAMES, TS_NOROOM, TS_SEQGAPS, TS_DSEQ, TS_P2D_PEND, TS_D2P_PEND = range(9)
DETAIL_DENY = 32
C_USB_MODE = 0x0513
C_PING, C_GET_LINK_STATS = 0x0001, 0x0004


def build_wifi(build_dir=None):
    build_dir = build_dir or LM.default_build()
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl4wifi.so')
    fl = [*LM.BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-DLDR_WIFI_HOST', '-I', LM.HERE, '-I', LM.SRC, '-I', os.path.join(LM.L0, 'fatfs_conf'), '-I', LM.FATFS,
          '-I', IM.ESP]
    return LM.BU.ensure(so, DEPENDS + LM._hdrs(), fl, lambda out: subprocess.run(['gcc', *fl, *SOURCES, '-o', out], check=True,
                                                                                capture_output=True, text=True))


_lib = None


def lib_wifi(build_dir=None):
    global _lib
    if _lib is None:
        so = build_wifi(build_dir)
        saved = IM._lib, IM.build_int
        try:
            IM._lib = None
            IM.build_int = lambda build_dir=None: so
            L = IM.lib_int()
        finally:
            IM._lib, IM.build_int = saved
        i64, u32, cp = ctypes.c_int64, ctypes.c_uint32, ctypes.c_char_p
        L.wh_tick.argtypes = [u32, u32, u32, u32]
        L.wh_get.restype = i64
        L.wh_get.argtypes = [ctypes.c_int]
        L.wh_set_area.argtypes = [u32, u32]
        L.wh_want_nor.argtypes = [u32]
        L.wh_set_cur_ch.argtypes = [u32]
        L.tcp_send.argtypes = [cp, u32]
        L.tcp_send.restype = u32
        L.tcp_recv.argtypes = [cp, u32]
        L.tcp_recv.restype = u32
        L.tcp_stat.restype = i64
        L.tcp_stat.argtypes = [ctypes.c_int]
        L.tcp_set_dseq.argtypes = [u32]
        L.tcp_hold.argtypes = [ctypes.c_int]
        L.usb_pc_send.argtypes = [cp, u32]
        L.usb_pc_send.restype = u32
        L.usb_pc_recv.argtypes = [cp, u32]
        L.usb_pc_recv.restype = u32
        L.hu_set_delay.argtypes = [u32]
        L.wh_wlin_has.argtypes = [cp, u32]
        L.wh_wlin_has.restype = u32
        _lib = L
    return _lib


class WifiDisk(IM.IntDisk):
    def __init__(self, build_dir=None):
        self.L = lib_wifi(build_dir)

    def restart(self):
        """Loader restarted (loader memory — fresh; the ESP module and the TCP client — not)."""
        self.L.wh_restart()

    def wtick(self, now, down=0, xy=(0, 0)):
        return self.L.wh_tick(now & 0xffffffff, 1 if down else 0, xy[0], xy[1])

    def w(self, what):
        return self.L.wh_get(what)

    def tcp_connect(self):
        self.L.tcp_connect()

    def tcp_close(self):
        self.L.tcp_close()

    def tcp(self, what):
        return self.L.tcp_stat(what)


# ---------------------------------------------------------------- protocol version 1 (src/proto.c, PC side)
def crc16(b):
    c = 0xffff
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xffff if c & 0x8000 else (c << 1) & 0xffff
    return c


def frame(cmd, seq, payload=b'', ver=1):
    h = struct.pack('<BBBBHHHI', 0xa5, 0x35, ver, 0, cmd, seq, 0, len(payload))
    h += struct.pack('<H', crc16(h))
    return h + payload + (struct.pack('<I', zlib.crc32(payload)) if payload else b'')


class Parser:
    """Reply byte stream → frames (cmd, seq, status, flags, payload); both checksums verified."""

    def __init__(self):
        self.buf = b''
        self.bad = 0

    def feed(self, b):
        self.buf += b
        out = []
        while True:
            i = self.buf.find(b'\xa5\x35')
            if i < 0:
                self.buf = self.buf[-1:] if self.buf.endswith(b'\xa5') else b''
                return out
            self.buf = self.buf[i:]
            if len(self.buf) < 16:
                return out
            if crc16(self.buf[:14]) != struct.unpack_from('<H', self.buf, 14)[0]:
                self.bad += 1
                self.buf = self.buf[1:]
                continue
            _, _, ver, flags, cmd, seq, st, n = struct.unpack_from('<BBBBHHHI', self.buf, 0)
            need = 16 + n + (4 if n else 0)
            if len(self.buf) < need:
                return out
            pl = self.buf[16:16 + n]
            if n and zlib.crc32(pl) != struct.unpack_from('<I', self.buf, 16 + n)[0]:
                self.bad += 1
                self.buf = self.buf[1:]
                continue
            self.buf = self.buf[need:]
            out.append((cmd, seq, st, flags, pl))


def err(pl):
    """Refusal reply: u16 detail + text."""
    if len(pl) < 2:
        return 0, ''
    return struct.unpack_from('<H', pl)[0], pl[2:].decode('latin-1')


class Pc:
    """PC with two channels to the loader: TCP 5350 through the ESP module model, and USB. Time — menu ticks of 16 ms."""

    def __init__(self, d):
        self.d = d
        self.seq = {'wifi': 0, 'usb': 0}
        self.par = {'wifi': Parser(), 'usb': Parser()}
        self.got = {'wifi': [], 'usb': []}

    @property
    def now(self):
        return self.d.now()

    def tick(self, n=1, down=0, xy=(0, 0)):
        c = 0
        for _ in range(n):
            c |= self.d.wtick(self.now + 16, down, xy)
            self.pull()
        return c

    def pull(self):
        b = ctypes.create_string_buffer(1 << 20)
        n = self.d.L.tcp_recv(b, len(b))
        if n:
            self.got['wifi'] += self.par['wifi'].feed(b.raw[:n])
        n = self.d.L.usb_pc_recv(b, len(b))
        if n:
            self.got['usb'] += self.par['usb'].feed(b.raw[:n])

    def send(self, ch, cmd, payload=b'', seq=None, raw=None):
        if seq is None:
            self.seq[ch] = (self.seq[ch] + 1) & 0xffff
            seq = self.seq[ch]
        b = raw if raw is not None else frame(cmd, seq, payload)
        put = self.d.L.tcp_send if ch == 'wifi' else self.d.L.usb_pc_send
        off = 0
        while off < len(b):
            k = put(b[off:], len(b) - off)
            off += k
            if off < len(b):
                self.tick()
        return seq

    def wait(self, ch, seq, max_ticks=2000):
        for _ in range(max_ticks):
            for i, f in enumerate(self.got[ch]):
                if f[1] == seq:
                    del self.got[ch][i]
                    return f
            self.tick()
        return None

    def cmd(self, ch, code, payload=b'', max_ticks=2000):
        seq = self.send(ch, code, payload)
        f = self.wait(ch, seq, max_ticks)
        assert f is not None, ('no answer', ch, hex(code))
        cmd, _, st, _, pl = f
        assert cmd == code
        if st:
            det, text = err(pl)
            return st, b'', det, text
        return st, pl, 0, ''

    def wifi(self, code, payload=b'', max_ticks=2000):
        return self.cmd('wifi', code, payload, max_ticks)

    def usb(self, code, payload=b'', max_ticks=2000):
        return self.cmd('usb', code, payload, max_ticks)
