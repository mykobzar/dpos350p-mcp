"""L2-V: fake loader with bits 19 and 20 — a Python MODEL of the loader ESP_*/APP_DELETE protocol, not the loader code (code — L2-A/L2-B, merge — L2-S).
Base — `tools/l3/fake_loader.py` (disk with directories, path admission rules, link drops `drops`, `reconnect_fail`); added:
  • GET_INFO: bits 19 (ESP_*) and 20 (APP_DELETE, guarding of FILE_DELETE/RENAME/WRITE) — by the flags `esp`, `app_delete`;
  • admission rules (factory mode, busy, question on the screen, battery ≥ 40 %), `detail` codes;
  • ESP_* → frames 9/10/11 (and 5/8 for ESP_STATE) to the REAL ESP module logic: `FakeModule` of M0 (`upd_logic.c`/`cfg_logic.c` via ctypes), without HTTP;
    reply rule: class A — up to 3 attempts, class B and frame 9 — once plus a state wait up to 3000 ms; outcome details (detail 16/23/24/25);
  • ONE question on the screen: waiting for a free screen 0.5 s, operator — `Operator` (confirm by holding 2 s, refuse,
    stay silent), 60 s, "the question is not repeated" (detail 26), pause after a refusal (detail 3);
  • APP_DELETE/APP_DELETE_STAT (targets 1–3); FILE_DELETE/FILE_RENAME/FILE_WRITE of guarded targets — `E_STATE`, detail 22.
Time — ONE for the loader, the ESP module and the installer: `advance(dt)` (virtual seconds, step 0.25 s); the installer gets `sleep=fake.advance, now=lambda: fake.t`.
T8 (loader 3.1.0, `esp_setup=True`): GET_INFO bit 22; ESP_NET_SET op 4; ESP_FACTORY_RESET / _STAT with the question on the screen; every
frame 11 write is followed by a direct read of its reply — the model has no bus timing, so the rule of the loader is stated as: a
refusal that writes nothing is read directly, a write (or a write error) is judged by the "state". `module_t8` — the ESP module
answers frame 11 as 0.16.0 does (flags 7…9, op 4 and 5); False — as an older one (op 4, 5 — BAD_ARG, no such flags).
`settings_busy` — how many next frame 11 writes get BUSY_OTHER (the settings lock of the module is held by an HTTP request).
`value_refused` — how many next frame 11 writes of a password (op 2, 4) the module answers BAD_ARG, storing nothing: a module that refuses
a value the loader let through. 0.16.0 as it is has no such rule left (FRAMES 1.7 §4: "equal to the other password" is no longer refused);
the loader still tells this reply from "older than 0.16.0", and the knob is the only way to get it.
What is missing: polling the ESP module in the menu (the Wi-Fi path), real buffers and their wiping (the password in a request is recorded in `seen_passwords` only to check
that it reached the ESP module and did not get into PC journals), corruption of bus replies. All this — L2-A/L2-B and the merge."""
import struct
import zlib

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import upd_model as UM

BUILD2 = 'mcpscope-ldr2'
VERSION2 = 0x02010000
STEP = 0.25
FRAME_MAGIC = UM.MAGIC_L
E_BAD_LEN, E_UNKNOWN_CMD = 2, 3                 # proto.h


def crc32(b):
    return zlib.crc32(b) & 0xffffffff


class Operator:
    """action: 'confirm' — `delay` s after the question appears holds "update/delete" for `hold` s; 'cancel' — touches "cancel" after `delay`;
    'none' — stays silent (60 s). `battery_at_ask` — battery level to which the device "drops" when the question appears on the screen."""

    def __init__(self, action='confirm', delay=1.2, hold=2.1, battery_at_ask=None):
        self.action, self.delay, self.hold, self.battery_at_ask = action, delay, hold, battery_at_ask


def make_module(version='0.14.2', **kw):
    """M0 ESP module without the HTTP server, with the previous firmware `version` (length and CRC — from a synthetic image)."""
    old = FM.make_image(version, seed=77)
    fm = FM.FakeModule(version=version, elf='aa' * 32, m0=True, **kw)
    fm.run.update(len=len(old), crc=crc32(old))
    fm._new_model()
    fm.old_image = old
    return fm


def protected_target(path, flag_whole):
    """Loader spec: 1 — `/apps/<NAME>` with the flag; 2 — a file/folder inside `CAL/` (except `*.new`); 3 — `CAL` with the flag; otherwise 0."""
    c = path.rstrip('/').split('/')[1:]
    if len(c) >= 3 and c[0].lower() == 'apps':
        if len(c) == 2:
            return 1 if flag_whole else 0
        if c[2].lower() == 'cal':
            if len(c) == 3:
                return 3 if flag_whole else 0
            return 0 if c[-1].lower().endswith('.new') else 2
    if len(c) == 2 and c[0].lower() == 'apps' and flag_whole:
        return 1
    return 0


def module_setup(fm, state='set_up', home=None, ap=b'model access point', admin=b'model-admin-0160', open_ap=False):
    """T8: the model module (M0 `FakeModule` with the real logic) as 0.16.0 that started in `state` ('set_up', 'never_set_up',
    'locked'). The logic model is new after every module restart: call again from `hook_on_boot` when a test goes through one.
    'set_up' with `admin=None` — the stored choice "no login"; with `ap=None` as well — "open access point" (Ч-049 §7).
    `open_ap` with `ap=None` — the choice "open access point" beside an admin password."""
    import ctypes
    lib = fm.upd.L
    lib.cfg_port_set.argtypes = [ctypes.c_char_p] * 3
    lib.cfg_port_erase.argtypes = [ctypes.c_char_p] * 2
    lib.auth_start.argtypes = [ctypes.c_bool]
    for ns, k in ((b'wifi', b'ssid'), (b'wifi', b'pass'), (b'espcfg', b'ap_pass'), (b'espcfg', b'admin_pass'), (b'espcfg', b'admin_none'),
                  (b'espcfg', b'ap_none')):
        lib.cfg_port_erase(ns, k)
    if home or state == 'locked':
        lib.cfg_port_set(b'wifi', b'ssid', home or b'HOME')
    if ap:
        lib.cfg_port_set(b'espcfg', b'ap_pass', ap)
    if state == 'set_up' and admin:
        lib.cfg_port_set(b'espcfg', b'admin_pass', admin)
    elif state == 'set_up':
        lib.cfg_port_set(b'espcfg', b'admin_none', b'yes')
        open_ap = not ap
    if open_ap and not ap:
        lib.cfg_port_set(b'espcfg', b'ap_none', b'yes')
    lib.auth_start(True)
    lib.auth_state_now.restype = ctypes.c_int
    assert lib.auth_state_now() == {'locked': 0, 'never_set_up': 1, 'set_up': 2}[state]


def module_nv(fm, ns, key):
    import ctypes
    lib = fm.upd.L
    lib.cfg_port_get.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
    lib.cfg_port_get.restype = ctypes.c_bool
    b = ctypes.create_string_buffer(80)
    return b.value if lib.cfg_port_get(ns, key, b, 80) else None


STORED = 0xC83                                  # DSC1 flags 0, 1, 7, 10, 11: what the reset erases (the stored choices "no password" as well)


class FakeLoaderL2(FK.FakeLoader):
    def __init__(self, disk=None, module=None, operator=None, battery=8, esp=True, app_delete=True, factory=False, build=BUILD2,
                 esp_setup=False, module_t8=False, **kw):
        super().__init__(disk, battery=battery, build=build, **kw)
        self.esp_setup, self.module_t8, self.settings_busy, self.value_refused = esp_setup, module_t8, 0, 0
        self.rs = dict(state=0, secs=0, flags=0, reason=0, phase=0, dsc=None)      # state of the reset request (RST block)
        self.last_rst_refuse_t = -1e9
        self.mod = module or make_module()
        self.op = operator or Operator()
        self.esp, self.app_delete, self.factory, self.busy_other = esp, app_delete, factory, False
        self.mute = False                       # the ESP module does not answer frames (link broken)
        self.q = None                           # question on the screen: dict
        self.fw = dict(state=0, secs=0, ch=0, flags=0, reason=0, phase=0, batt=0, len=0, crc=0)      # state of the replacement request (FW block)
        self.dl = dict(state=0, secs=0, ch=0, target=0, reason=0, phase=0, batt=0, files=0, size=0, cal=0, flags=0, name='', ver='', folder='', file='')
        self.refused_img = None                 # (len, crc, version) of the refused image (the question is not repeated)
        self.last_refuse_t = -1e9
        self.last_del_refuse_t = -1e9
        self.frames = []                        # all frames to the ESP module: (kind, op)
        self.frame_drops = []                   # numbers of frames to the ESP module lost before reaching it (from 1)
        self.reply_drops = []                   # numbers of frames whose reply is lost
        self.nframes = 0
        self.key_pressed = False
        self.line_levels, self.line_outputs = 1 << 0, 0         # GPIO 0 (reset) = 1; outputs not enabled
        self.seen_passwords = []
        self.cmd_log = []                       # (ESP_/APP_DELETE code, status, detail)
        self.drop_kinds = set()                 # frame kinds that do not reach the ESP module (broken frame 9/10 path of the new firmware)
        self.events = []                        # event order: 'begin:full', 'begin:probe', 'apply:req', 'apply:sent', 'confirm', 'cancel'

    # ---- time
    @property
    def t(self):
        return self.mod.t

    def advance(self, dt):
        end = self.mod.t + dt
        while self.mod.t < end - 1e-9:
            self.mod.advance(min(STEP, end - self.mod.t))
            self._tick()

    _busy = False

    def _tick(self):
        q = self.q
        if q is None or self._busy:                 # inside a confirmation time runs (state wait), but the question is not handled again
            return
        t = self.t
        if q['shown'] is None:
            if t >= q['t0'] + 0.5:
                q['shown'] = t
                self._phase(1)
                if self.op.battery_at_ask is not None:
                    self.batt = self.op.battery_at_ask
            return
        dt = t - q['shown']
        self._secs(max(0, 60 - int(dt)))
        o = self.op
        if o.action == 'cancel' and dt >= o.delay:
            self._finish(2)
        elif o.action == 'confirm' and dt >= o.delay + o.hold:
            self._busy = True
            try:
                self._confirm()
            finally:
                self._busy = False
        elif dt >= 60:
            self._finish(3)

    def _rec(self):
        return {'fw': self.fw, 'del': self.dl, 'rst': self.rs}[self.q['kind']]

    def _phase(self, v):
        self._rec()['phase'] = v

    def _secs(self, v):
        self._rec()['secs'] = v

    # ---- finishing the question
    def _finish(self, state, reason=0):
        q, r = self.q, self._rec()
        r['state'], r['reason'], r['phase'], r['secs'] = state, reason, 0, 0
        if state in (2, 3):
            if q['kind'] == 'fw':
                ok = self._send_cancel()
                r['flags'] = (r['flags'] & ~4) | (4 if ok else 0)
                self.refused_img = (q['len'], q['crc'], q['ver'])
                self.last_refuse_t = self.t
            elif q['kind'] == 'rst':
                self.last_rst_refuse_t = self.t             # nothing was sent to the ESP module and nothing is sent now
            else:
                self.last_del_refuse_t = self.t
        self.q = None

    def _confirm(self):
        q = self.q
        if q['kind'] == 'del':
            return self._confirm_delete()
        if q['kind'] == 'rst':
            return self._confirm_reset()
        if self.batt < 4:
            return self._finish(7, 4)
        r = self.fw
        d = self._q10(UM.OP_STATE)
        if d is None or d['state'] != UM.READY or (d['len'], d['crc']) != (q['len'], q['crc']):
            return self._finish(7, 19 if d else 18)
        if (d['version'], d['source']) != (q['ver'], q['src']):
            return self._finish(7, 19)
        r['state'], r['secs'] = 4, 0
        self.events.append('apply:sent')
        rep = self._send(10, struct.pack('<IIII', UM.OP_APPLY, q['len'], q['crc'], 0) + b'\0' * 32)
        # the ESP module restarts no earlier than 0.5 s after the reply (`restart_later`) — the reply to "apply" is read before the restart;
        # reply lost — state wait (the ESP module is already restarting: no replies, state 8)
        d2 = self._dsu(rep) or self._wait_state()
        if d2 is None:
            return self._finish(8)
        if d2['state'] == UM.APPLYING or (d2['flags'] & 1 and (d2['run_len'], d2['run_crc']) == (q['len'], q['crc'])):
            return self._finish(5)
        reason = d2['last_err'] if d2['state'] == UM.FAILED else (1 if d2['flags'] & 16 else 255)
        return self._finish(6, reason)

    def _confirm_delete(self):
        q, r = self.q, self.dl
        if self.batt < 4:
            return self._finish(7, 4)
        r['state'] = 4
        pre = q['path'].lower() + '/'
        names = [k for k in list(self.disk.files) if k.startswith(pre)]
        if self.fail_delete:
            for k in names[:max(1, len(names) // 2)]:
                del self.disk.files[k]
            self.writes.append(('app_delete_failed', q['path']))
            return self._finish(6, 8)
        for k in names:
            del self.disk.files[k]
            self.writes.append(('delete', k))
        for k in sorted([d for d in self.disk.dirs if d == q['path'].lower() or d.startswith(pre)], key=lambda x: -x.count('/')):
            del self.disk.dirs[k]
        self.writes.append(('app_delete', q['path']))
        return self._finish(5)

    fail_delete = False

    # ---- frames to the ESP module
    def _alive(self):
        return not (self.mute or self.mod._down() or self.mod.run.get('broken'))

    def _send(self, typ, data):
        """One frame without reading the reply. → ESP module reply (for internal use) or None."""
        self.nframes += 1
        n = self.nframes
        self.frames.append((typ, struct.unpack_from('<I', data)[0] if typ in (10, 11) and len(data) >= 4 else None))
        if n in self.frame_drops or typ in self.drop_kinds or not self._alive():
            return None
        body = struct.pack('<IIII', FRAME_MAGIC, n, typ, len(data)) + data + struct.pack('<I', crc32(data))
        raw = body.ljust((len(body) + 31) // 32 * 32, b'\0')
        if typ in (5, 8):
            return self._synth(typ, n)
        if typ == 11:
            rep = self._frame11(n, data)
        else:
            rep = self.mod.upd.on_frame(raw)
        return None if n in self.reply_drops else rep

    def _frame11(self, n, data):
        """Frame 11 by the version of the module: 0.16.0 (`module_t8`) or an older one; BUSY_OTHER while the settings lock is held."""
        def frame(d):
            body = struct.pack('<IIII', FRAME_MAGIC, n, 11, len(d)) + d + struct.pack('<I', crc32(d))
            return body.ljust((len(body) + 31) // 32 * 32, b'\0')

        def patch(rep, op=None, result=None, mask=0xffffffff):
            o = bytearray(rep)
            w = list(struct.unpack_from('<5I', o))
            struct.pack_into('<5I', o, 0, w[0], w[1], w[2] if op is None else op, w[3] if result is None else result, w[4] & mask)
            struct.pack_into('<I', o, 68, crc32(bytes(o[4:68])))
            return bytes(o)
        op = struct.unpack_from('<I', data)[0] if len(data) >= 4 else 0
        state = struct.pack('<III', 0, 0, 0) + b'\0' * 96
        old = not self.module_t8
        if 1 <= op <= 5 and self.settings_busy and not (old and op > 3):
            self.settings_busy -= 1
            return patch(self.mod.upd.on_frame(frame(state)), op, 2, 0xffffffff if self.module_t8 else ~0x380 & 0xffffffff)
        if op in (2, 4) and self.value_refused and not (old and op == 4):
            self.value_refused -= 1
            return patch(self.mod.upd.on_frame(frame(state)), op, 15, 0xffffffff if self.module_t8 else ~0x380 & 0xffffffff)
        if old and op in (4, 5):                    # older than 0.16.0: an unknown op
            return patch(self.mod.upd.on_frame(frame(state)), op, 15, ~0x380 & 0xffffffff)
        rep = self.mod.upd.on_frame(frame(data))
        return patch(rep, mask=~0x380 & 0xffffffff) if old else rep

    def _synth(self, typ, seq):
        o = bytearray(256)
        if typ == 5:
            struct.pack_into('<II', o, 0, 0x31535344, seq)
            struct.pack_into('<I', o, 52, 0x314e4c44)
            struct.pack_into('<5I', o, 56, self.line_levels, self.line_outputs, 1 << 4, (1 << 5) | (1 << 3), 0)
            struct.pack_into('<I', o, 76, crc32(bytes(o[56:76])))
        else:
            struct.pack_into('<II', o, 0, 0x31465344, seq)
            struct.pack_into('<10I', o, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 if self.key_pressed else 0)
        return bytes(o)

    @staticmethod
    def _dsu(rep):
        if rep is None or len(rep) < 144 or struct.unpack_from('<I', rep)[0] != UM.MAGIC_U or struct.unpack_from('<I', rep, 140)[0] != crc32(rep[4:140]):
            return None
        w = struct.unpack_from('<36I', rep)
        return dict(op=w[2], result=w[3], state=w[4], rx_next=w[5], len=w[6], crc=w[7], flags=w[8], run_len=w[9], run_crc=w[10], trial_left=w[11],
                    last_err=w[17], source=w[18], version=rep[76:108].split(b'\0')[0].decode(), raw=bytes(rep[:144]))

    def _q10(self, op, a=0, c=0, fl=0, ver=''):
        """Class A: a frame of kind 10 up to 3 times (pause 10 ms). → DSU1 as dict or None."""
        data = struct.pack('<IIII', op, a, c, fl) + ver.encode().ljust(32, b'\0')
        for _ in range(3):
            d = self._dsu(self._send(10, data))
            if d is not None:
                return d
            self.advance(0.01)
        return None

    def _wait_state(self):
        """State wait: "state" with a 10 ms step, no more than 3000 ms."""
        end = self.t + 3.0
        while True:
            d = self._dsu(self._send(10, struct.pack('<IIII', UM.OP_STATE, 0, 0, 0) + b'\0' * 32))
            if d is not None:
                return d
            if self.t >= end:
                return None
            self.advance(0.01)

    def _send_cancel(self):
        d = self._q10(UM.OP_CANCEL)
        return d is not None

    def _q11(self):
        data = struct.pack('<III', 0, 0, 0) + b'\0' * 96
        for _ in range(3):
            rep = self._send(11, data)
            if rep is not None and struct.unpack_from('<I', rep)[0] == UM.MAGIC_C and struct.unpack_from('<I', rep, 68)[0] == crc32(rep[4:68]):
                return bytes(rep[:72])
            self.advance(0.01)
        return None

    # ---- admission
    def _deny(self, cmd, status, detail, text):
        raise L.DeviceError(cmd, status, text, detail)

    def _admit(self, cmd, write, need_batt, probe=False):
        if cmd == P.APP_DELETE_STAT:                 # read: no exchange with the ESP module, allowed in factory mode too
            return
        if self.factory:
            self._deny(cmd, L.E_STATE, 1, 'factory mode')
        if self.busy_other and cmd != P.APP_DELETE_STAT:
            self._deny(cmd, L.E_BUSY, 2, 'busy')
        if write and self.q is not None:
            self._deny(cmd, L.E_BUSY, 2, 'question on the screen')
        if need_batt:
            if self.batt is None:
                self._deny(cmd, L.E_STATE, 5, 'battery not measured')
            if self.batt < 4:
                self._deny(cmd, L.E_STATE, 4, 'battery below 40 %')

    # ---- commands
    def _exec(self, cmd, p):
        if cmd == L.GET_INFO:
            o = bytearray(super()._exec(cmd, p))
            caps = struct.unpack_from('<I', o, 8)[0] | (P.CAP_ESP if self.esp else 0) | (P.CAP_APP_DELETE if self.app_delete else 0) | \
                (P.CAP_ESP_SETUP if self.esp and self.esp_setup else 0)
            struct.pack_into('<II', o, 8, caps, VERSION2)
            return bytes(o)
        if cmd == L.BATTERY and self.batt is None:           # the reading is not fresh: "not read"
            return struct.pack('<BBHI', 0, 0, 0, self.n)
        if P.ESP_STATE <= cmd <= P.ESP_FW_CANCEL or cmd in (P.APP_DELETE, P.APP_DELETE_STAT, P.ESP_FACTORY_RESET, P.ESP_FACTORY_RESET_STAT):
            known = self.esp if cmd in P.ESP_CMDS else self.esp and self.esp_setup if cmd >= P.ESP_FACTORY_RESET else self.app_delete
            if not known:
                raise L.DeviceError(cmd, E_UNKNOWN_CMD, 'unknown command')
            try:
                r = self._esp_cmd(cmd, p)
            except L.DeviceError as e:
                self.cmd_log.append((cmd, e.status, e.detail))
                raise
            self.cmd_log.append((cmd, 0, 0))
            return r
        if self.app_delete and cmd in (L.FILE_DELETE, L.FILE_RENAME, L.FILE_WRITE):
            self._guard_files(cmd, p)
        return super()._exec(cmd, p)

    def _guard_files(self, cmd, p):
        if cmd == L.FILE_DELETE:
            path, e = self._path(p)
            whole = bool(p[e:e + 1] and p[e] & 1)
            if protected_target(path, whole):
                raise L.DeviceError(cmd, L.E_STATE, 'target guarded by a question: APP_DELETE', 22)
        elif cmd == L.FILE_RENAME:
            a, e = self._path(p)
            b, _ = self._path(p, e)
            if protected_target(a, True) == 1 or (protected_target(a, True) in (2, 3) and not a.lower().endswith('.new')):
                raise L.DeviceError(cmd, L.E_STATE, 'source is guarded', 22)
            if protected_target(b, False) == 2 and not (a.lower().endswith('.new') and a.rsplit('/', 1)[0].lower() == b.rsplit('/', 1)[0].lower()):
                raise L.DeviceError(cmd, L.E_STATE, 'destination in CAL/ not from .new', 22)
        else:
            off, fl = struct.unpack_from('<IB', p)
            path, _ = self._path(p, 5)
            if protected_target(path, False) == 2:
                raise L.DeviceError(cmd, L.E_STATE, 'writes to CAL/ only into .new', 22)

    def _esp_cmd(self, cmd, p):
        if cmd == P.APP_DELETE_STAT:
            self._admit(cmd, False, False)
            return self._pack_del_stat()
        if cmd == P.APP_DELETE:
            return self._app_delete(p)
        # ---- ESP_*
        if cmd == P.ESP_FW_BEGIN:
            if len(p) != 44:
                self._deny(cmd, E_BAD_LEN, 17, 'length')
            ln, crc, fl = struct.unpack_from('<III', p)
            if fl & ~1:
                self._deny(cmd, L.E_BAD_ARG, 17, 'flags')
            self._admit(cmd, True, not fl & 1)
            return self._fw_begin(ln, crc, fl, p[12:44].split(b'\0')[0].decode('latin-1'))
        if cmd == P.ESP_FW_DATA:
            if not 13 <= len(p) <= 12 + P.DATA_MAX:
                self._deny(cmd, E_BAD_LEN, 17, 'length')
            self._admit(cmd, True, False)
            return self._fw_data(p)
        if cmd == P.ESP_FW_APPLY:
            if len(p) != 8:
                self._deny(cmd, E_BAD_LEN, 17, 'length')
            self._admit(cmd, True, True)
            return self._fw_apply(*struct.unpack('<II', p))
        if cmd in (P.ESP_FW_CONFIRM, P.ESP_FW_CANCEL):
            self._admit(cmd, True, False)
            return self._fw_confirm() if cmd == P.ESP_FW_CONFIRM else self._fw_cancel()
        if cmd == P.ESP_FW_STAT:
            self._admit(cmd, False, False)
            return self._pack_fw()
        if cmd == P.ESP_STATE:
            self._admit(cmd, False, False)
            return self._esp_state()
        if cmd == P.ESP_NET_SET:
            if len(p) != 108:
                self._deny(cmd, E_BAD_LEN, 17, 'length')
            self._admit(cmd, True, False)
            return self._net_set(p)
        if cmd == P.ESP_NET_FORGET:
            self._admit(cmd, True, False)
            return self._net_forget()
        if cmd == P.ESP_RESTART:
            self._admit(cmd, True, False)
            return self._restart()
        if cmd in (P.ESP_FACTORY_RESET, P.ESP_FACTORY_RESET_STAT):
            if p:
                self._deny(cmd, E_BAD_LEN, 17, 'length')
            self._admit(cmd, cmd == P.ESP_FACTORY_RESET, False)
            return self._factory_reset() if cmd == P.ESP_FACTORY_RESET else self._pack_rst()
        raise L.DeviceError(cmd, E_UNKNOWN_CMD, 'unknown')

    # ---- T8: reset of the ESP module (frame 11 op 5) — only after the question
    def _pack_rst(self):
        r = self.rs
        o = bytearray(80)
        o[0], o[1], o[2], o[3], o[4], o[5] = r['state'], r['secs'], 0, r['flags'], r['reason'], r['phase']
        if r['flags'] & 1:
            o[8:80] = r['dsc']
        return bytes(o)

    def _module_busy(self, cmd):
        u = self._q10(UM.OP_STATE)
        if u is None:
            return 16, None
        if u['flags'] & 1 or u['state'] in (UM.RX, UM.READY, UM.APPLYING):
            return 0x100 | 19, u
        if u['flags'] & 16:
            return 0x100 | 1, u
        return 0, u

    def _factory_reset(self):
        cmd = P.ESP_FACTORY_RESET
        if self.t - self.last_rst_refuse_t < 60:
            self._deny(cmd, L.E_STATE, 3, 'refusal or silence less than 60 s ago')
        why, _ = self._module_busy(cmd)
        if why == 16:
            self._deny(cmd, L.E_STATE, 16, 'ESP module did not answer')
        if why:
            self._deny(cmd, L.E_BUSY, why, UM.ERR_NAMES[why & 255])
        c0 = self._q11()
        if c0 is None:
            self._deny(cmd, L.E_STATE, 16, 'ESP module did not answer')
        self.rs = dict(state=1, secs=60, flags=1, reason=0, phase=0, dsc=c0)
        self.q = dict(kind='rst', t0=self.t, shown=None)
        self.events.append('reset:req')
        return self._pack_rst()

    def _confirm_reset(self):
        r = self.rs
        if self.factory:
            return self._finish(7, 1)
        if self.busy_other:
            return self._finish(7, 2)
        why, _ = self._module_busy(P.ESP_FACTORY_RESET)
        if why == 16:
            return self._finish(7, 16)
        if why:
            return self._finish(6, why & 255)
        c0 = self._q11()
        if c0 is None:
            r['flags'] = 0
            return self._finish(7, 16)
        r['state'], r['secs'], r['dsc'], r['flags'] = 4, 0, c0, 1
        f0 = struct.unpack_from('<I', c0, 16)[0]
        self.events.append('reset:sent')
        res, rep = self._direct(self._send(11, struct.pack('<IIII', 5, 0, 0, 0)), 5, fast_ok=not f0 & STORED)   # an erase is not answered at once
        if res is not None:
            r['dsc'], r['flags'] = rep, 3
            return self._finish(6 if res else 5, res)
        self.advance(0.1)
        c1 = self._q11_wait()
        if c1 is None:
            return self._finish(8)
        r['dsc'], r['flags'] = c1, 3
        f1 = struct.unpack_from('<I', c1, 16)[0]
        if f1 & STORED:
            return self._finish(6, 255)
        return self._finish(5 if f0 & STORED else 8)

    @staticmethod
    def _direct(rep, op, fast_ok=False):
        """The direct read of a frame 11 reply: (result, DSC1) when the loader would have read it — a refusal that wrote nothing, or
        (fast_ok) an OK that had nothing to write; otherwise (None, None): the outcome is taken from the "state"."""
        if rep is None or struct.unpack_from('<I', rep)[0] != UM.MAGIC_C or struct.unpack_from('<I', rep, 68)[0] != crc32(rep[4:68]):
            return None, None
        rop, res = struct.unpack_from('<II', rep, 8)
        if rop != op or res == UM.WRITE or (res == 0 and not fast_ok):
            return None, None
        return res, bytes(rep[:72])

    def _q11_wait(self):
        end = self.t + 3.0
        while True:
            c = self._q11()
            if c is not None or self.t >= end:
                return c
            self.advance(0.01)

    # ---- FW block
    def _pack_fw(self):
        r = self.fw
        d = self._q10(UM.OP_STATE) if self._alive() else None
        o = bytearray(168)
        o[0], o[1], o[2], o[3], o[4], o[5], o[6] = r['state'], r['secs'], r['ch'], r['flags'] | (1 if d else 0), r['reason'], r['phase'], r['batt']
        struct.pack_into('<II', o, 8, r['len'], r['crc'])
        if d:
            o[24:168] = d['raw']
        return bytes(o)

    def _fw_simple(self):
        return self._pack_fw()

    def _fw_begin(self, ln, crc, fl, ver):
        self.events.append('begin:probe' if fl & 1 else 'begin:full')
        d = self._q10(UM.OP_BEGIN, ln, crc, fl, ver)
        if d is None:
            d = self._wait_state()
            if d is None:
                self._deny(P.ESP_FW_BEGIN, L.E_STATE, 16, 'ESP module did not answer')
        self._module_result(P.ESP_FW_BEGIN, d)
        return self._pack_fw()

    def _module_result(self, cmd, d):
        r = d['result']
        if r:
            st = {1: L.E_BUSY, 2: L.E_BUSY, 19: L.E_BUSY, 4: L.E_BAD_ARG, 6: L.E_BAD_ARG, 7: L.E_BAD_ARG, 8: L.E_BAD_ARG, 9: L.E_BAD_ARG,
                  12: L.E_BAD_ARG, 15: L.E_BAD_ARG}.get(r, L.E_STATE)
            raise L.DeviceError(cmd, st, UM.ERR_NAMES[r], 0x100 | r)

    def _fw_data(self, p):
        self._send(9, p)
        self.advance(0.0)
        d = self._wait_state()
        if d is None:
            self._deny(P.ESP_FW_DATA, L.E_STATE, 24, 'sent, not verified')
        if d['state'] == UM.FAILED:
            raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'ESP module FAILED', 0x100 | d['last_err'])
        if d['state'] not in (UM.RX, UM.PROBE_RX, UM.READY, UM.PROBE_OK):
            self._deny(P.ESP_FW_DATA, L.E_STATE, 18, 'no image being received')
        return self._pack_fw()

    def _fw_apply(self, ln, crc):
        d = self._q10(UM.OP_STATE) or self._wait_state()
        if d is None:
            self._deny(P.ESP_FW_APPLY, L.E_STATE, 16, 'ESP module did not answer')
        if d['state'] != UM.READY:
            self._deny(P.ESP_FW_APPLY, L.E_STATE, 18, 'no received image')
        if (d['len'], d['crc']) != (ln, crc):
            self._deny(P.ESP_FW_APPLY, L.E_STATE, 19, 'wrong image')
        self.events.append('apply:req')
        key = (d['len'], d['crc'], d['version'])
        if self.refused_img == key:
            self._deny(P.ESP_FW_APPLY, L.E_STATE, 26, 'image declined by the operator')
        r = self.fw
        r.update(state=1, secs=60, ch=0, flags=0, reason=0, phase=0, batt=self.batt, len=ln, crc=crc)
        self.q = dict(kind='fw', t0=self.t, shown=None, len=ln, crc=crc, ver=d['version'], src=d['source'])
        return self._pack_fw()

    def _fw_confirm(self):
        d = self._q10(UM.OP_STATE) or self._wait_state()
        if d is None:
            self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 16, 'ESP module did not answer')
        if not d['flags'] & 1:
            self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 0x100 | UM.NOTHING, 'NOTHING')
        before = (d['run_len'], d['run_crc'])
        locked = False
        if self.module_t8:                          # 0.16.0, upd_esp.c: a trial that started LOCKED answers STATE to "confirm"
            c = self._q11()
            locked = c is not None and bool(struct.unpack_from('<I', c, 16)[0] & 0x200)
            if locked and self.esp_setup:           # loader 3.1.0 sees flag 9 and sends nothing
                self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 29, 'module is LOCKED: not confirmed, old firmware returns in 300 s')
        self.events.append('confirm')
        rep = None if locked else self._dsu(self._send(10, struct.pack('<IIII', UM.OP_CONFIRM, 0, 0, 0) + b'\0' * 32))
        if rep is not None and rep['result'] == 0:
            self.mod.pending = False                       # upd_port_mark_valid: the ESP module wrote the confirmation (otadata)
            self.mod.confirms += 1
        self.advance(0.1)
        d2 = self._wait_state()
        if d2 is None:
            self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 24, 'sent, not verified')
        if not d2['flags'] & 1:
            if (d2['run_len'], d2['run_crc']) != before:
                self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 25, 'self-rollback')
            return self._pack_fw()
        self._deny(P.ESP_FW_CONFIRM, L.E_STATE, 24, 'not confirmed')

    def _fw_cancel(self):
        self.events.append('cancel')
        d = self._q10(UM.OP_CANCEL) or self._wait_state()
        if d is None:
            self._deny(P.ESP_FW_CANCEL, L.E_STATE, 16, 'ESP module did not answer')
        if d['result']:
            self._module_result(P.ESP_FW_CANCEL, d)
        return self._pack_fw()

    def _restart(self):
        # 0.14.2: kind 10 op 5 → BAD_ARG → E_UNSUPPORTED, detail 21 (loader spec). Since 0.14.3 — `restart_ok`.
        d = self._q10(UM.OP_STATE)
        if d is None:
            self._deny(P.ESP_RESTART, L.E_STATE, 16, 'ESP module did not answer')
        if not getattr(self, 'restart_ok', False):
            raise L.DeviceError(P.ESP_RESTART, P.E_UNSUPPORTED, 'not supported', 21)
        if d['flags'] & 1 or d['state'] in (UM.RX, UM.READY, UM.APPLYING, UM.PROBE_RX, UM.PROBE_OK):
            raise L.DeviceError(P.ESP_RESTART, L.E_BUSY, 'BUSY_UPDATE', 0x100 | 19)
        self.restarted = getattr(self, 'restarted', 0) + 1
        return b''

    # ---- ESP_STATE
    def _esp_state(self):
        o = bytearray(292)
        mask = 0
        d = self._q10(UM.OP_STATE)
        if d is not None:
            mask |= 1
            o[8:152] = d['raw']
        c = self._q11()
        if c is not None:
            mask |= 2
            o[152:224] = c
        s5 = self._send(5, b'\0' * 8) if self._alive() else None
        if s5 is not None and struct.unpack_from('<I', s5, 52)[0] == 0x314e4c44:
            mask |= 4
            o[224:252] = s5[52:80]
        s8 = self._send(8, struct.pack('<IIII', 0, 0, 0, 0)) if self._alive() else None
        if s8 is not None:
            mask |= 8
            o[252:292] = s8[8:48]
        if not mask:
            self._deny(P.ESP_STATE, L.E_STATE, 16, 'ESP module did not answer')
        struct.pack_into('<I', o, 0, mask)
        return bytes(o)

    # ---- network (class B frames)
    def _net_set(self, p):
        op, sl, pl = struct.unpack_from('<III', p)
        pw = bytes(p[44:44 + pl])
        try:
            if op not in ((1, 2, 4) if self.esp_setup else (1, 2)):
                self._deny(P.ESP_NET_SET, L.E_BAD_ARG, 17, 'op')
            ok = (op == 1 and 1 <= sl <= 32 and b'\0' not in p[12:12 + sl] and pl <= 64 and (pl == 0 or pl >= 8)) or (op == 2 and sl == 0 and 8 <= pl <= 63) or \
                (op == 4 and sl <= 32 and 8 <= pl <= 63 and all(0x21 <= c <= 0x7E for c in pw))
            if not ok or b'\0' in pw or any(c < 32 or c == 127 for c in pw):
                self._deny(P.ESP_NET_SET, L.E_BAD_ARG, 17, 'field out of range')
            self.seen_passwords.append(pw)
            return self._cfg_change(P.ESP_NET_SET, bytes(p), {1: 'set1', 2: 'set2', 4: 'set4'}[op], bytes(p[12:12 + sl]))
        finally:
            pw = b''

    def _net_forget(self):
        data = struct.pack('<III', 3, 0, 0) + b'\0' * 96
        return self._cfg_change(P.ESP_NET_FORGET, data, 'forget', b'')

    def _cfg_change(self, cmd, data, kind, ssid):
        u = self._q10(UM.OP_STATE)
        if u is None:
            self._deny(cmd, L.E_STATE, 16, 'ESP module did not answer')
        if u['flags'] & 1 or u['state'] in (UM.RX, UM.READY, UM.APPLYING):
            self._deny(cmd, L.E_BUSY, 0x100 | 19, 'BUSY_UPDATE')
        if u['flags'] & 16:
            self._deny(cmd, L.E_BUSY, 0x100 | 1, 'BUSY_FPGA')
        c0 = self._q11()
        if c0 is None:
            self._deny(cmd, L.E_STATE, 16, 'ESP module did not answer')
        f0 = struct.unpack_from('<I', c0, 16)[0]
        name0 = c0[32:68].split(b'\0')[0]
        rep = self._send(11, data)
        if self.esp_setup:                          # loader 3.1.0: one direct read of the reply
            op = struct.unpack_from('<I', data)[0]
            res, _ = self._direct(rep, op)
            v = P.version_tuple(self.mod.run['version'])         # as the loader: flags 7…9, then the running version (return 1, N-2)
            if res == 15 and op == 4 and not f0 & 0xF80 and v is None:
                raise L.DeviceError(cmd, P.E_UNSUPPORTED, 'refused: module older than 0.16.0, or it refused the value', 28)
            if res == 15 and (op == 5 or (op == 4 and not f0 & 0xF80 and v < P.NO_PASSWORDS)):
                raise L.DeviceError(cmd, P.E_UNSUPPORTED, 'not supported by this module firmware (needs 0.16.0 or newer)', 28)
            if res == 2:
                raise L.DeviceError(cmd, L.E_BUSY, 'BUSY_OTHER: module busy with another request - try again', 0x100 | 2)
            if res:
                self._module_result(cmd, dict(result=res))
        self.advance(0.1)
        end = self.t + 3.0
        c1 = None
        while c1 is None:
            c1 = self._q11()
            if c1 is None:
                if self.t >= end:
                    self._deny(cmd, L.E_STATE, 24, 'sent, not verified')
                self.advance(0.01)
        f1 = struct.unpack_from('<I', c1, 16)[0]
        name1 = c1[32:68].split(b'\0')[0]
        if kind == 'set1':
            if name1 == ssid and f1 & 1 and f1 & 32:
                if name0 == ssid:
                    self._deny(cmd, L.E_STATE, 24, 'same name')
                return c1
        elif kind == 'set2':
            if not f0 & 2 and f1 & 2:
                return c1
            if f0 & 2 and f1 & 2:
                self._deny(cmd, L.E_STATE, 24, 'access point password was already set')
        elif kind == 'set4':
            if f1 & 0x80 and f1 & 32 and not (f0 & 0x80 and f0 & 32):
                return c1
            if f0 & 0x80 and f0 & 32 and f1 & 0x80:
                self._deny(cmd, L.E_STATE, 24, 'admin password was already set: result not visible')
        else:
            if not f1 & 1:
                return c1
        self._deny(cmd, L.E_STATE, 23, 'ESP module did not perform the action')

    # ---- APP_DELETE
    def _app_delete(self, p):
        cmd = P.APP_DELETE
        path, e = self._path(p)
        fl = p[e:]
        if len(fl) > 1 or (fl and fl[0] & ~1):
            self._deny(cmd, L.E_BAD_ARG, 17, 'flags')
        whole = bool(fl and fl[0] & 1)
        if self.factory:
            self._deny(cmd, L.E_STATE, 1, 'factory mode')
        if self.busy_other:
            self._deny(cmd, L.E_BUSY, 2, 'busy')
        if self.q is not None:
            self._deny(cmd, L.E_BUSY, 2, 'question on the screen')
        if FK.admit('delete', path):
            self._deny(cmd, L.E_BAD_ARG, 7, 'invalid path')
        tgt = protected_target(path, whole)
        if not tgt:
            self._deny(cmd, L.E_BAD_ARG, 7, 'target not guarded')
        if self.disk.data(path) is None and not self.disk.isdir(path):
            self._deny(cmd, L.E_BAD_ARG, 6, 'no such target')
        if getattr(self, 'read_error', False):
            self._deny(cmd, L.E_STATE, 8, 'disk read error')
        if self.t - self.last_del_refuse_t < 60:
            self._deny(cmd, L.E_STATE, 3, 'refusal or silence less than 60 s ago')
        self._admit(cmd, True, True)
        c = path.rstrip('/').split('/')
        root = '/'.join(c[:3])
        pre = root.lower() + '/'
        files = [(k, v) for k, v in self.disk.files.items() if k.startswith(pre)]
        cal = [k for k, _ in files if k.startswith(pre + 'cal/')]
        inf = self.disk.data(root + '/APP.INF')
        self.dl = dict(state=1, secs=60, ch=0, target=tgt, reason=0, phase=0, batt=self.batt, files=len(files), size=sum(len(v[1]) for _, v in files), cal=len(cal),
                       flags=1 if inf else 0, name='app' if inf else '', ver='', folder=c[2], file=c[-1] if tgt == 2 else '')
        self.q = dict(kind='del', t0=self.t, shown=None, path=root)
        return self._pack_del_stat()

    def _pack_del_stat(self):
        r = self.dl
        o = bytearray(136)
        o[0], o[1], o[2], o[3], o[4], o[5], o[6] = r['state'], r['secs'], r['ch'], r['target'], r['reason'], r['phase'], r['batt']
        struct.pack_into('<IIII', o, 8, r['files'], r['size'], r['cal'], r['flags'])
        o[24:56] = r['name'].encode().ljust(32, b'\0')[:32]
        o[56:72] = r['ver'].encode().ljust(16, b'\0')[:16]
        o[72:88] = r['folder'].encode().ljust(16, b'\0')[:16]
        o[88:136] = r['file'].encode().ljust(48, b'\0')[:48]
        return bytes(o)
