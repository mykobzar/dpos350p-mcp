"""M0-V: model of the M0 module firmware update - the ACTUAL firmware logic: `mcpscope/esp/main/upd_logic.c` and `cfg_logic.c`,
built by gcc into a shared library on the PC together with the port replacement `cmodel/cport.c` (flash, NVS, time) and called via ctypes -
the same way as `mcpscope/esp/test/run_tests.sh` (firmware sources + port replacement). The glue with IDF (`upd_esp.c`: frame parsing
in `upd_sl_frame`, JSON `upd_http_reply`, `upd_status_json`, the flow of `upd_http_update`) is repeated here line by line with references to
`upd_esp.c` - this is the only part written anew (checked by review against the text of `upd_esp.c`).
Sources are taken from `mcpscope/esp/main` of the working copy, and if they are not there (before merging the M0-b branch) - from `$M0_ESP_MAIN` or a neighbouring working
copy `…/M0/b/mcpscope/esp/main`; if not found - the test fails (is not skipped). Time is virtual: `clock()` in seconds."""
import ctypes
import os
import shutil
import struct
import subprocess
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
OK, BUSY_FPGA, BUSY_OTHER, TRIAL, SIZE, SAME, CHIP, IMAGE, CRC, VERIFY, WRITE, STATE, MISMATCH, NEED_DEVICE, NOTHING, BAD_ARG, \
    TIMEOUT, NO_MEM, CANCELLED, BUSY_UPDATE = range(20)
ERR_NAMES = ['OK', 'BUSY_FPGA', 'BUSY_OTHER', 'TRIAL', 'SIZE', 'SAME', 'CHIP', 'IMAGE', 'CRC', 'VERIFY', 'WRITE', 'STATE', 'MISMATCH',
             'NEED_DEVICE', 'NOTHING', 'BAD_ARG', 'TIMEOUT', 'NO_MEM', 'CANCELLED', 'BUSY_UPDATE']
IDLE, RX, READY, APPLYING, FAILED, PROBE_RX, PROBE_OK = range(7)
STATE_NAMES = ['idle', 'rx', 'ready', 'applying', 'failed', 'probe_rx', 'probe_ok']
OP_STATE, OP_BEGIN, OP_APPLY, OP_CONFIRM, OP_CANCEL = range(5)
FL_PROBE = 1
SRC_CPU, SRC_HTTP = 1, 2
IGNORED = -1
MAGIC_L, MAGIC_U, MAGIC_C = 0x314c5344, 0x31555344, 0x31435344
HEAD = 112


def crc32(b):
    return zlib.crc32(b) & 0xffffffff


def http_code(r):                     # upd_esp.c: upd_http_code
    if r == OK:
        return 200
    if r in (SIZE, CHIP, IMAGE, CRC, VERIFY, BAD_ARG):
        return 400
    if r in (WRITE, NO_MEM, TIMEOUT, CANCELLED):
        return 500
    return 409


class SourceMissing(Exception):
    pass


def esp_main_dir():
    # M0-S: after the merge - only the sources of this same working copy (those that go into the build); M0_ESP_MAIN - only if they are missing.
    cands = [os.path.join(ROOT, 'mcpscope', 'esp', 'main'), os.environ.get('M0_ESP_MAIN')]
    for c in cands:
        if c and os.path.exists(os.path.join(c, 'upd_logic.c')) and os.path.exists(os.path.join(c, 'cfg_logic.c')):
            return os.path.abspath(c)
    raise SourceMissing('no upd_logic.c/cfg_logic.c sources in mcpscope/esp/main of the working copy (or M0_ESP_MAIN)')


_built = {}


def build(wifi, src=None):
    """-> path to the .so (cached by the UPD_WIFI_APPLY flag and the source contents). src - another folder `esp/main` (the sources of
    another firmware version, for a rehearsal of an update between two real versions); None - the working copy."""
    src = src or esp_main_dir()
    files = [os.path.join(src, 'upd_logic.c'), os.path.join(src, 'cfg_logic.c'), os.path.join(HERE, 'cmodel', 'cport.c')]
    old = not os.path.exists(os.path.join(src, 'auth_logic.c'))   # T8: sources before 0.16.0 have no such file
    if not old:
        files.insert(2, os.path.join(src, 'auth_logic.c'))
    key = (wifi, tuple(open(f, 'rb').read().__hash__() for f in files))
    if key in _built:
        return _built[key]
    out = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/m0-cbuild')
    os.makedirs(out, exist_ok=True)
    so = os.path.join(out, 'libupd_w%d_%d.so' % (wifi, abs(hash(key)) % 10 ** 9))
    r = subprocess.run(['gcc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-shared', '-fPIC', '-DUPD_WIFI_APPLY=%d' % wifi,
                        '-I' + src, '-o', so] + (['-DCPORT_BEFORE_0160'] if old else []) + files, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError('building the firmware logic failed:\n' + r.stderr[:2000])
    _built[key] = so
    return so


_n = [0]


class UpdModel:
    def __init__(self, clock, boot_t, run_len, run_crc, run_version, wifi_build=True, sync=None, on_apply=None, on_confirm=None, src=None):
        so = build(1 if wifi_build else 0, src)
        _n[0] += 1
        d = os.path.join(tempfile.gettempdir() if False else os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/m0-cbuild'), 'inst')
        os.makedirs(d, exist_ok=True)
        own = os.path.join(d, 'u%d_%d.so' % (os.getpid(), _n[0]))
        shutil.copy(so, own)                                    # each instance has its own logic state (C statics)
        self.L = ctypes.CDLL(own)
        os.unlink(own)
        L = self.L
        L.t_set.argtypes = [ctypes.c_char_p, ctypes.c_int64]
        L.t_get.argtypes, L.t_get.restype = [ctypes.c_char_p], ctypes.c_int64
        L.t_log.restype = ctypes.c_char_p
        L.upd_state_json.argtypes = L.cfg_state_json.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
        L.upd_piece.argtypes = [ctypes.c_int, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint32]
        L.upd_begin.argtypes = [ctypes.c_int, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p]
        L.upd_apply.argtypes = [ctypes.c_int, ctypes.c_uint32, ctypes.c_uint32]
        L.upd_fail.argtypes = [ctypes.c_int, ctypes.c_int]
        L.upd_frame9.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
        L.upd_frame10.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        L.upd_frame10.restype = ctypes.c_uint32
        L.cfg_frame11.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        L.cfg_frame11.restype = ctypes.c_uint32
        L.t_part.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
        L.upd_rx_next.restype = ctypes.c_uint32
        L.upd_wifi_apply_allowed.restype = L.upd_cpu_quiet.restype = ctypes.c_bool
        L.upd_init.argtypes = [ctypes.c_char_p]
        self.clock, self.boot_t, self.sync_cb, self.on_apply, self.on_confirm = clock, boot_t, sync, on_apply, on_confirm
        self.wifi_build = wifi_build
        self.counts = {'bad_crc': 0}
        self.set('run_len', run_len)
        self.set('run_crc', run_crc)
        self._pre()
        L.upd_init(run_version.encode())
        L.upd_refresh_run()
        self._restarts = 0

    # ---- knobs
    def set(self, name, v):
        self.L.t_set(name.encode(), int(v))

    def get(self, name):
        return self.L.t_get(name.encode())

    def _pre(self):
        if self.sync_cb:
            self.sync_cb(self)
        self.set('now', int(round((self.clock() - self.boot_t) * 1e6)))

    def _post(self):
        r = self.get('restarts')
        if r > self._restarts:
            self._restarts = r
            n = self.get('wrote')
            buf = (ctypes.c_uint8 * n)()
            self.L.t_part(buf, n)
            if self.on_apply:
                self.on_apply(bytes(buf))

    def part(self, n=None):
        """Contents of the second partition (what the logic wrote via ota_write)."""
        n = self.get('wrote') if n is None else n
        buf = (ctypes.c_uint8 * n)()
        self.L.t_part(buf, n)
        return bytes(buf)

    def log(self):
        return self.L.t_log().decode('utf-8', 'replace')

    @property
    def flash_writes(self):
        return self.get('ota_writes')

    # ---- logic (calls into upd_logic.c)
    def _call(self, fn, *a):
        self._pre()
        r = fn(*a)
        self._post()
        return r

    def begin(self, src, length, crc, flags=0, ver=''):
        return self._call(self.L.upd_begin, src, length, crc, flags, ver.encode())

    def piece(self, src, total, off, crc, data):
        return self._call(self.L.upd_piece, src, total, off, crc, bytes(data), len(data))

    def apply(self, length, crc, via='cpu'):
        return self._call(self.L.upd_apply, SRC_HTTP if via == 'http' else SRC_CPU, length, crc)

    def confirm(self, via='cpu'):
        r = self._call(self.L.upd_confirm, SRC_CPU if via == 'cpu' else SRC_HTTP)
        if r == OK and self.on_confirm:
            self.on_confirm()
        return r

    def cancel(self, via='cpu'):
        return self._call(self.L.upd_cancel, SRC_CPU if via == 'cpu' else SRC_HTTP)

    def state(self):
        return self._call(self.L.upd_state)

    def last_err(self):
        return self.L.upd_last_err()

    def wifi_apply_now(self):
        self._pre()
        return bool(self.L.upd_wifi_apply_allowed())

    def cpu_quiet(self):
        self._pre()
        return bool(self.L.upd_cpu_quiet())

    # ---- JSON (upd_esp.c)
    def state_json(self):
        self._pre()
        b = ctypes.create_string_buffer(900)
        self.L.upd_state_json(b, 800)
        return b.value.decode()

    def cfg_json(self):
        b = ctypes.create_string_buffer(400)
        self.L.cfg_state_json(b, 300)
        return b.value.decode()

    def status_objects(self):
        """upd_status_json: {"upd": {…}, "cfg": {…}} - as the objects in /api/status."""
        import json
        return json.loads('{' + self.state_json() + '}'), json.loads('{' + self.cfg_json() + '}')

    def http_reply(self, r):
        """upd_http_reply: (HTTP code, JSON body {"result":"NAME",…})."""
        return http_code(r), ('{"result":"%s",%s}' % (ERR_NAMES[r], self.state_json())).encode()

    # ---- HTTP (upd_esp.c: upd_http_update, h_upd_apply, h_upd_cancel)
    def http_update(self, data, crc, ver='', cut_at=None):
        """Flow of upd_http_update. cut_at - the byte at which the connection is cut (None - no cut). -> r (result code) or 'cut'."""
        ln = len(data)
        r = self.begin(SRC_HTTP, ln, crc, 0, ver)
        if r == OK and (self.state() != RX or self.L.upd_rx_next()):
            self.cancel('http')
            r = self.begin(SRC_HTTP, ln, crc, 0, ver)
        if r != OK:
            return r
        off = 0
        while r == OK and off < ln:
            want = min(4096, ln - off)
            if cut_at is not None and off + want > cut_at:
                self._pre()
                self.L.upd_fail(SRC_HTTP, CANCELLED)
                return 'cut'
            r = self.piece(SRC_HTTP, ln, off, crc, data[off:off + want])
            if r == IGNORED:
                self._pre()
                self.L.upd_fail(SRC_HTTP, WRITE)
                r = WRITE
            off += want
        if r == OK and self.state() != READY:
            r = self.last_err() or STATE
        return r

    def http_apply(self, length, crc):
        return self.apply(length, crc, via='http')

    # ---- frames (upd_esp.c: upd_sl_frame; spilink.c - DSL1 check)
    def on_frame(self, raw):
        """DSL1 frame (padded with zeros) -> reply >= 256 bytes or None (wrong checksum - silently; frame without reply)."""
        if len(raw) < 20 or struct.unpack_from('<I', raw)[0] != MAGIC_L:
            self.counts['bad_crc'] += 1
            return None
        seq, typ, ln = struct.unpack_from('<III', raw, 4)
        if 16 + ln + 4 > len(raw) or crc32(raw[16:16 + ln]) != struct.unpack_from('<I', raw, 16 + ln)[0]:
            self.counts['bad_crc'] += 1
            return None
        data = bytearray(raw[16:16 + ln])
        self._pre()
        self.L.upd_cpu_frame()                                    # upd_cpu_seen: any valid frame
        out = (ctypes.c_uint8 * 256)()
        buf = (ctypes.c_uint8 * max(len(data), 1)).from_buffer_copy(bytes(data) or b'\0')
        if typ == 11:
            n = self.L.cfg_frame11(buf, ln, seq, out)
            self._wiped = bytes(buf)[:ln]
            return bytes(out)[:n].ljust(256, b'\0')
        if typ == 9:
            self.L.upd_frame9(buf, ln)
            self._post()
            return None
        if typ == 10:
            n = self.L.upd_frame10(buf, ln, seq, out)
            self._post()
            return bytes(out)[:n].ljust(256, b'\0')
        return None
