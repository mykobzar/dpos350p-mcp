"""L2-A: the loader (src/proto.c + src/ldr_esp.c) against the ESP module (mcpscope/esp/main/upd_logic.c, cfg_logic.c — unchanged)
behind the reply window model (host/esp_mod.c). ctypes wrapper for the tests tests/test_esp*.py.

    e = Esp()                       # own library in the build folder of the working copy
    st, data, detail, text = e.cmd(C_ESP_STATE)          # a whole loader protocol frame through proto_feed
    e.menu(3000)                    # menu ticks of 16 ms (ESP module polling)
    e.mod_cfg(M_SILENT, 1)          # ESP module failures
"""
import ctypes
import hashlib
import os
import struct
import subprocess
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.abspath(os.path.join(HERE, '..'))
ROOT = os.path.abspath(os.path.join(LOADER, '..', '..'))
SRC = os.path.join(LOADER, 'src')
ESP = os.path.join(ROOT, 'mcpscope', 'esp', 'main')
SOURCES = [os.path.join(HERE, 'esp_host.c'), os.path.join(HERE, 'esp_mod.c'), os.path.join(ESP, 'upd_logic.c'),
           os.path.join(ESP, 'cfg_logic.c'), os.path.join(ESP, 'auth_logic.c')]   # T8: cfg_logic.c of 0.16.0 needs auth_logic.c
DEPENDS = SOURCES + [os.path.join(SRC, f) for f in ('proto.c', 'proto.h', 'ldr.h', 'ldr_esp.h', 'ldr_esp.c')] + \
    [os.path.join(ESP, f) for f in ('upd_logic.h', 'cfg_logic.h', 'auth_logic.h')]
DEFAULT_BUILD = os.environ.get('LDR_BUILD') or os.path.expanduser(
    '~/dpos-data/scratch/mcpscope/ldr-build-' + hashlib.sha1(ROOT.encode()).hexdigest()[:10])

C_ESP_STATE, C_ESP_NET_SET, C_ESP_NET_FORGET, C_ESP_FW_BEGIN, C_ESP_FW_DATA, C_ESP_FW_APPLY, C_ESP_FW_CONFIRM, \
    C_ESP_FW_STAT, C_ESP_RESTART, C_ESP_FW_CANCEL = range(0x0530, 0x053A)
C_ESP_KEY_RELEASE, C_ESP_FACTORY_RESET, C_ESP_FACTORY_RESET_STAT = 0x053A, 0x053B, 0x053C   # 3.1.0: the last two
ESP_CMDS = list(range(0x0530, 0x053A))
OK, E_BAD_CRC, E_BAD_LEN, E_UNKNOWN_CMD, E_BAD_ARG, E_UNSUPPORTED, E_BUSY, E_STATE = 0, 1, 2, 3, 4, 5, 7, 8
LDR_MENU, LDR_FACTORY = 0, 1
EQ_NONE, EQ_WAIT, EQ_DECLINED, EQ_TIMEOUT, EQ_APPLYING, EQ_DONE, EQ_FAIL_MODULE, EQ_FAIL_COND, EQ_UNVERIFIED = range(9)
EQF_DSU1, EQF_POLL, EQF_DROPPED = 1, 2, 4
RQ_NONE, RQ_WAIT, RQ_DECLINED, RQ_TIMEOUT, RQ_SENDING, RQ_DONE, RQ_FAIL_MODULE, RQ_FAIL_COND, RQ_UNVERIFIED = range(9)   # 3.1.0
RQF_DSC1, RQF_AFTER = 1, 2
CF_HOME, CF_AP_SET, CF_CHANGED, CF_ADMIN, CF_NEVER, CF_LOCKED = 1, 2, 1 << 5, 1 << 7, 1 << 8, 1 << 9
E_UNSUPPORTED_ = 5
CH_USB, CH_WIFI = 0, 1
# ESP module
MS_IDLE, MS_RX, MS_READY, MS_APPLYING, MS_FAILED, MS_PROBE_RX, MS_PROBE_OK = range(7)
(M_SILENT, M_V0143, M_Q, M_FPGA, M_NVS_FAIL, M_VERIFY_FAIL, M_SETBOOT_FAIL, M_DROP_FRAME, M_NOWIN_FRAME, M_CORRUPT_READ,
 M_SILENT_FROM_TX, M_ROLLBACK_IN_US, M_MARKVALID_FAIL, M_PENDING, M_STALE_READ) = range(1, 16)
M_V0160, M_CFG_LOCK = 22, 23              # T8 (host/esp_mod.c): frame 11 as 0.16.0 answers it; settings lock held by an HTTP request
M_PASS_REFUSE = 24                        # the module answers BAD_ARG to a password write (op 2, 4) and stores nothing
M_ERASE_FAIL_AP_NONE = 25                 # the erase of the stored choice "open access point" fails (the last key a reset erases)
S_OP11X, S_NVS_FORMATS, S_AUTH_STATE = 40, 48, 49
AUTH_LOCKED, AUTH_NEVER_SET_UP, AUTH_SET_UP = 0, 1, 2
MODEL_ADMIN = b'model-admin-0160'         # the admin password the model module starts with (SET UP)
S_TX, S_FRAMES, S_READS, S_LOST, S_STATE, S_RXNEXT, S_PENDING, S_RESTARTS, S_K9, S_K11 = range(10)
S_OP10, S_OP11, S_WIN, S_QN, S_K5, S_K8, S_MISO = 16, 24, 28, 29, 30, 31, 32
(H_C7, H_C7_WHERE, H_WIPES, H_BUS_ON, H_BUS_OFF, H_Q_POSTS, H_Q_CH, H_Q_ACTIVE, H_OPEN, H_POLL_FAILS, H_EQ_STATE, H_EQ_CH,
 H_EQ_FLAGS, H_EQ_REASON, H_EQ_LEN, H_EQ_CRC, H_EQ_SRC, H_EQ_BATT, H_DECL, H_TXMAX, H_NOW) = range(21)
RUN_VER, RUN_LEN, RUN_CRC = b'0.14.2', 1234567, 0x0BADF00D


def build(build_dir=None):
    build_dir = build_dir or os.environ.get('LDR_BUILD') or DEFAULT_BUILD
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl2esp.so')
    import buildutil as BU
    fl = [*BU.cflags(), '-O1', '-g', '-fPIC', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter']

    def make(out):
        objs = []
        for s, inc in ((SOURCES[0], SRC), (SOURCES[1], ESP), (SOURCES[2], ESP), (SOURCES[3], ESP), (SOURCES[4], ESP)):
            o = '%s.%s.%d.o' % (out, os.path.basename(s), os.getpid())
            subprocess.run(['gcc', *fl, '-I', inc, '-c', s, '-o', o], check=True, capture_output=True, text=True)
            objs.append(o)
        subprocess.run(['gcc', *BU.cflags(), '-shared', *objs, '-o', out], check=True, capture_output=True, text=True)
        for o in objs:
            os.remove(o)
    hdrs = [os.path.join(SRC, f) for f in os.listdir(SRC) if f.endswith(('.c', '.h'))]
    return BU.ensure(so, DEPENDS + hdrs, fl, make)


def crc16(b):
    c = 0xffff
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xffff if c & 0x8000 else (c << 1) & 0xffff
    return c


def frame(cmd, payload=b'', seq=1, ver=1):
    h = bytes([0xa5, 0x35, ver, 0]) + struct.pack('<HHHI', cmd, seq, 0, len(payload))
    h += struct.pack('<H', crc16(h))
    return h + payload + (struct.pack('<I', zlib.crc32(payload)) if payload else b'')


def esp_image(n, ver=b'0.14.3', project=b'dposesp', chip=0x0017, seed=1):
    """ESP module firmware image that passes head_check of upd_logic.c (header 0xE9, chip, description, project name)."""
    import random
    r = random.Random(seed)
    b = bytearray(r.getrandbits(8) for _ in range(n))
    b[0] = 0xE9
    b[12:14] = struct.pack('<H', chip)
    b[32:36] = struct.pack('<I', 0xABCD5432)
    b[48:80] = ver.ljust(32, b'\0')[:32]
    b[80:112] = project.ljust(32, b'\0')[:32]
    return bytes(b)


_lib = None


def lib():
    global _lib
    if _lib is None:
        L = ctypes.CDLL(build())
        i64 = ctypes.c_int64
        L.h_get.restype = i64
        L.mod_stat.restype = i64
        L.mod_now.restype = i64
        L.mod_advance.argtypes = [i64]
        L.mod_cfg.argtypes = [ctypes.c_int, i64]
        L.mod_delay.argtypes = [ctypes.c_int, ctypes.c_int, i64]
        L.mod_deaf_range.argtypes = [i64, i64]
        L.mod_reset.argtypes = [ctypes.c_char_p, ctypes.c_uint32, ctypes.c_uint32]
        L.mod_run_ver.restype = ctypes.c_char_p
        L.mod_run_len.restype = ctypes.c_uint32
        L.mod_run_crc.restype = ctypes.c_uint32
        L.mod_http_image.argtypes = [ctypes.c_char_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p]
        L.mod_cpu_begin.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p]
        L.h_feed.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
        L.h_feed.restype = ctypes.c_uint32
        L.h_out.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
        L.h_out.restype = ctypes.c_uint32
        L.h_scan.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
        L.h_scan.restype = ctypes.c_uint32
        L.h_q_confirm.restype = ctypes.c_uint32
        L.h_apply_only.restype = ctypes.c_uint32
        L.mod_nv_get.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
        L.mod_nv_set.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
        L.mod_nv_erase.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        L.mod_start.argtypes = [ctypes.c_int]
        L.h_rst_confirm.restype = ctypes.c_uint32
        _lib = L
    return _lib


class Esp:
    def __init__(self, run_ver=RUN_VER, run_len=RUN_LEN, run_crc=RUN_CRC):
        self.L = lib()
        self.L.mod_reset(run_ver, run_len, run_crc)
        self.L.h_reset()
        self.seq = 0

    # ---- loader
    def cmd(self, code, payload=b'', seq=None):
        """Protocol frame through proto_feed. → (status, data, detail, text)."""
        if seq is None:
            self.seq = (self.seq + 1) & 0xffff or 1
            seq = self.seq
        n = self.L.h_feed(frame(code, payload, seq), len(frame(code, payload, seq)))
        assert n >= 16, 'no reply'
        b = ctypes.create_string_buffer(n)
        self.L.h_out(b, n)
        raw = b.raw[:n]
        cmd, rseq, st, ln = struct.unpack_from('<HHHI', raw, 4)
        assert cmd == code and rseq == seq
        data = raw[16:16 + ln]
        if st != OK:
            det = struct.unpack_from('<H', data)[0] if ln >= 2 else 0
            return st, b'', det, data[2:].decode(errors='replace')
        return st, data, 0, ''

    def feed_raw(self, b):
        n = self.L.h_feed(b, len(b))
        out = ctypes.create_string_buffer(max(n, 1))
        self.L.h_out(out, n)
        return out.raw[:n]

    def env(self, mode=LDR_MENU, busy=0, batt=7, upd_q=0):
        self.L.h_env(mode, busy, batt, upd_q)

    def get(self, what):
        return self.L.h_get(what)

    def menu(self, ms):
        self.L.h_menu(ms)

    def now(self):
        return self.L.h_get(H_NOW)

    def wait_ms(self, ms):
        self.L.mod_advance(int(ms * 1000))

    def q_confirm(self):
        return self.L.h_q_confirm()

    def q_refused(self, st):
        self.L.h_q_refused(st)

    def scan(self, pat):
        return self.L.h_scan(pat, len(pat))

    # ---- 3.1.0: the "reset the module" question (model of the screen part, as q_confirm / q_refused)
    def rst_confirm(self):
        return self.L.h_rst_confirm()

    def rst_send_only(self):
        return self.L.h_rst_send_only()

    def rst_refused(self, st):
        self.L.h_rst_refused(st)

    @staticmethod
    def rst(data):
        assert len(data) == 80
        d = dict(state=data[0], secs=data[1], ch=data[2], flags=data[3], reason=data[4], phase=data[5])
        d['dsc'] = Esp.dsc(data[8:80]) if d['flags'] & RQF_DSC1 else None
        return d

    def module(self, state=AUTH_SET_UP, home=None, ap=None, v0160=1, login=True, open_ap=False):
        """The module as 0.16.0 that started in `state` with these settings (admin password — the model one in SET UP).
        `login=False` — SET UP by the stored choice "no login"; without `ap` also "open access point" (change note Ч-049 §7).
        `open_ap` without `ap` — the choice "open access point" beside an admin password."""
        for ns, k in ((b'wifi', b'ssid'), (b'wifi', b'pass'), (b'espcfg', b'ap_pass'), (b'espcfg', b'admin_pass'), (b'espcfg', b'admin_none'),
                      (b'espcfg', b'ap_none')):
            self.L.mod_nv_erase(ns, k)
        if home:
            self.L.mod_nv_set(b'wifi', b'ssid', home)
        if ap:
            self.L.mod_nv_set(b'espcfg', b'ap_pass', ap)
        if state == AUTH_SET_UP and login:
            self.L.mod_nv_set(b'espcfg', b'admin_pass', MODEL_ADMIN)
        elif state == AUTH_SET_UP:
            self.L.mod_nv_set(b'espcfg', b'admin_none', b'yes')
            open_ap = not ap
        if open_ap and not ap:
            self.L.mod_nv_set(b'espcfg', b'ap_none', b'yes')
        self.mod_cfg(M_V0160, v0160)
        self.L.mod_start(1)
        assert self.mod(S_AUTH_STATE) == state, 'the model NVS does not give this state'

    # ---- ESP module
    def mod_cfg(self, what, v):
        self.L.mod_cfg(what, int(v))

    def mod(self, what):
        return self.L.mod_stat(what)

    def delay(self, kind, op, us):
        self.L.mod_delay(kind, op, int(us))

    def http_image(self, img, ver=b'0.14.3'):
        return self.L.mod_http_image(img, len(img), zlib.crc32(img), ver)

    def nv(self, ns, key):
        b = ctypes.create_string_buffer(80)
        return b.value if self.L.mod_nv_get(ns, key, b, 80) else None

    def run_ver(self):
        return self.L.mod_run_ver()

    # ---- layouts
    @staticmethod
    def fw(data):
        assert len(data) == 168
        d = dict(state=data[0], secs=data[1], ch=data[2], flags=data[3], reason=data[4], phase=data[5], batt=data[6],
                 len=struct.unpack_from('<I', data, 8)[0], crc=struct.unpack_from('<I', data, 12)[0])
        d['dsu'] = Esp.dsu(data[24:168]) if d['flags'] & EQF_DSU1 else None
        return d

    @staticmethod
    def dsu(b):
        w = struct.unpack_from('<36I', b)
        return dict(magic=w[0], seq=w[1], op=w[2], result=w[3], state=w[4], rx_next=w[5], len=w[6], crc=w[7], flags=w[8],
                    run_len=w[9], run_crc=w[10], trial_left=w[11], last_err=w[17], src=w[18],
                    ver=b[76:108].split(b'\0')[0], run_ver=b[108:140].split(b'\0')[0])

    @staticmethod
    def dsc(b):
        w = struct.unpack_from('<18I', b)
        return dict(magic=w[0], op=w[2], result=w[3], flags=w[4], name=b[32:68].split(b'\0')[0])

    # ---- requests
    @staticmethod
    def begin(img_len, crc, flags=0, ver=b''):
        return struct.pack('<III', img_len, crc, flags) + ver.ljust(32, b'\0')[:32]

    @staticmethod
    def data_req(img, off, n):
        return struct.pack('<III', len(img), off, zlib.crc32(img)) + img[off:off + n]

    @staticmethod
    def net(op, ssid=b'', pw=b'', sl=None, pl=None):
        return struct.pack('<III', op, len(ssid) if sl is None else sl, len(pw) if pl is None else pl) + \
            ssid.ljust(32, b'\0')[:32] + pw.ljust(64, b'\0')[:64]

    def send_image(self, img, flags=0, ver=b'', piece=4064):
        """BEGIN + DATA in chunks (like the PC, with rx_next). → the last DATA reply (st, fw, det)."""
        st, d, det, t = self.cmd(C_ESP_FW_BEGIN, self.begin(len(img), zlib.crc32(img), flags, ver))
        assert st == OK, (st, det, t)
        off = 0
        last = None
        for _ in range(4 * (len(img) // piece + 2)):
            if off >= len(img):
                break
            n = min(piece, len(img) - off)
            if off == 0:
                n = max(n, min(112, len(img)))
            st, d, det, t = self.cmd(C_ESP_FW_DATA, self.data_req(img, off, n))
            last = (st, d, det)
            if st != OK:
                return last
            off = self.fw(d)['dsu']['rx_next']
        return last
