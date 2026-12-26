"""M0-V: fake ESP module over HTTP - the current 0.13.11 exchange (`/update`, `/api/status`, `/api/spi/stat`, `/api/ota/confirm`,
Basic admin:password)  A real HTTP server on 127.0.0.1; TIME IS VIRTUAL: the test moves the clock (`advance`), so
restart (`boot_s`), trial boot and self-rollback after `rollback_s` (300 s, `main.c:53`) are checked without waiting.

M0 build (`m0=True` or an image other than 0.13.11): exchange per `mcpscope/esp/FRAMES.md` §5 and the ACTUAL M0-b logic (`upd_model.UpdModel` -
`upd_logic.c`/`cfg_logic.c` via ctypes): `POST /update?crc=…` - receive only, `POST /api/ota/apply?len=…&crc=…`, `/api/ota/cancel`,
`GET /api/ota/state` reply with JSON as `upd_http_reply` (`{"result":"NAME",…}`), `/api/status` has the `upd` and `cfg` objects
(`upd_status_json`); confirmation - `/api/ota/confirm` in main.c (text `ESP_OK`). Frames 9-11 - `self.upd.on_frame` (the same state).

0.13.11 behaviour (`main.c:1657-1730`): 401 without password; 409 with unconfirmed firmware ("current firmware is not confirmed yet")
and while loading an FPGA design ("busy: FPGA load…"); 400 "not a dposesp image"; success - "ok, rebooting": the new firmware is on trial, the module
is unreachable for `boot_s`. Drops: `faults=[(request no., 'before'|'after'|'mid')]`, numbering - all requests from 1."""
import hashlib
import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from mcpscope.tools.m0 import image as IM
from urllib.parse import parse_qs, unquote, urlsplit

from mcpscope.tools.m0 import upd_model as UM


class FakeModule:
    def __init__(self, version='0.13.11', elf='aa' * 32, chip='esp32c5', password='pw-secret', m0=False, wifi_build=True, rollback_s=300.0,
                 boot_s=8.0, ssid='HOME', faults=()):
        self.run = {'version': version, 'elf': elf, 'sha': None, 'm0': m0, 'len': 1, 'crc': 1}
        self.wifi_build = wifi_build
        self.upd = None
        self.prev = None
        self.auth_seen = []        # per request: did it carry an Authorization header
        self.chip, self.password, self.rollback_s, self.boot_s, self.ssid = chip, password, rollback_s, boot_s, ssid
        self.faults = list(faults)
        self.t = 1000.0                            # the module has been running for a long time
        self.boot_t = 0.0                          # start time of the current firmware (for the logic clock)
        self.pending = False
        self.pending_since = 0.0
        self.down_until = -1.0
        # state of the lines and other things (tests change it; on_boot - what it becomes after the new firmware starts)
        self.busy, self.button_held, self.reset, self.pins_driven = False, False, 1, 0
        self.status_button_ms = None               # if set - button_ms_left in /api/status, independent of /api/spi/stat
        self.spi_button = None                     # if set - fpga_guard.button_held independent of status
        self.on_boot = {}
        self.confirm_fail = False
        self.busy_update = False                   # busy state not visible in /api/spi/stat, but /update refuses because of it
        self.hook_on_boot = None                   # called when the new firmware starts (the test breaks USB, etc.)
        # T8: what the firmware reports about the stored passwords - laid over the "cfg" object of /api/status (None removes a field);
        # e.g. the bridge 0.15.1: {'admin_set': True, 'seed': 'ok', 'setup_state': None}; 0.16.0 set up: {'admin_set': True,
        # 'setup_state': 'set_up'}. on_boot may carry the value the new firmware starts with.
        self.cfg_report = {}
        self.connected = True
        self.n = 0
        self.log = []                              # (no., method, path, outcome)
        self.updates = []                          # accepted images: (version, sha256)
        self.confirms = 0
        self.lock = threading.Lock()
        self.srv = None
        self._new_model()

    # ---- clock and state
    def advance(self, dt):
        with self.lock:
            self.t += dt
            self._tick()

    def _new_model(self):
        self.upd = None
        if self.run['m0']:
            self.upd = UM.UpdModel(lambda: self.t, self.boot_t, self.run['len'], self.run['crc'], self.run['version'],
                                   wifi_build=self.wifi_build, sync=self._sync, on_apply=lambda img: self._boot_new(IM.Image(img)))

    def _sync(self, m):
        """Feed the port replacement what the module knows outside the logic: trial, busy state, remaining trial time."""
        m.set('pending', self.pending)
        m.set('trial_left', int(self.pending_since + self.rollback_s - self.t))
        m.set('fpga_busy', self.busy)
        m.set('chip_id', IM.CHIP_IDS[self.chip])
        m.set('markvalid_fail', self.confirm_fail)

    def _tick(self):
        if self.pending and self.t >= self.pending_since + self.rollback_s:
            self.run, self.prev = self.prev, None
            self.pending = False
            self.down_until = self.t + self.boot_s
            for k, v in self.run.pop('saved').items():
                setattr(self, k, v)
            self.boot_t = self.t
            self._new_model()

    def _down(self):
        return self.t < self.down_until

    def _boot_new(self, img):
        self.prev = self.run
        self.prev['saved'] = {k: getattr(self, k) for k in ('reset', 'pins_driven', 'wifi_build', 'cfg_report')}
        self.run = {'version': img.version, 'elf': img.elf_sha256, 'sha': img.sha256, 'm0': img.version != '0.13.11',
                    'len': img.size, 'crc': UM.crc32(img.data)}
        self.pending, self.pending_since = True, self.t
        self.down_until = self.t + self.boot_s
        for k, v in self.on_boot.items():
            setattr(self, k, v)
        self.boot_t = self.t
        self._new_model()
        if self.hook_on_boot:
            self.hook_on_boot()

    def status_doc(self):
        d = {'version': self.run['version'], 'elf_sha256': self.run['elf'], 'chip': self.chip, 'uptime_s': int(self.t),
             'ota': {'partition': 'ota_1' if self.pending else 'ota_0',
                     'state': 'pending' if self.pending else 'valid'},
             'sta': {'configured': True, 'ssid': self.ssid, 'connected': self.connected, 'ip': '192.168.1.50'},
             'pins_driven': self.pins_driven, 'button_ms_left': self.status_button_ms if self.status_button_ms is not None else (600000 if self.button_held else 0),
             'pins': {'reset': self.reset, 'cs': 0, 'mosi': 0, 'clk': 0, 'miso': 0, 'tck': 0, 'tms': 0, 'tdi': 0, 'tdo': 0}}
        if self.pending:
            d['ota']['rollback_in_s'] = int(self.pending_since + self.rollback_s - self.t)
        if self.upd:
            d['upd'], d['cfg'] = self.upd.status_objects()
            for k, v in self.cfg_report.items():
                if v is None:
                    d['cfg'].pop(k, None)
                else:
                    d['cfg'][k] = v
        return d

    # ---- requests
    def handle(self, method, path, auth, body_len, read_body):
        """-> (status, body bytes) or None - drop the connection without reply. Called under the lock."""
        self._tick()
        self.n += 1
        n = self.n
        fault = next((w for k, w in self.faults if k == n), None)
        if self._down() or fault in ('before', 'mid'):
            if fault == 'mid':
                read_body(min(body_len, 1000))
            self.log.append((n, method, path, 'drop-down' if self._down() else 'drop-' + fault))
            return None
        self.auth_seen.append(auth is not None)
        # password '' - a module 0.16.0+ set up without a login: nothing is asked (esp/main/main.c login_ok)
        if self.password and auth != 'Basic ' + __import__('base64').b64encode(('admin:%s' % self.password).encode()).decode():
            res = (401, b'auth required')
        else:
            res = self._route(method, path, body_len, read_body)
        self.log.append((n, method, path, res[0]))
        return None if fault == 'after' else res

    def _route(self, method, path, body_len, read_body):
        def js(d):
            return 200, json.dumps(d).encode()
        if method == 'GET' and path == '/api/status':
            return js(self.status_doc())
        if method == 'GET' and path == '/api/spi/stat':
            return js({'fpga_guard': {'busy': self.busy, 'button_held': self.button_held if self.spi_button is None else self.spi_button}})
        sp = urlsplit(path)
        base, q = sp.path, {k: unquote(v[0]) for k, v in parse_qs(sp.query, keep_blank_values=True).items()}
        if self.upd and base in ('/update', '/api/ota/apply', '/api/ota/cancel', '/api/ota/state'):
            return self._route_m0(method, base, q, body_len, read_body)
        if method == 'POST' and base == '/api/ota/confirm':
            if self.busy:
                return 409, b'busy: FPGA load from the instrument (no flash writes now)'
            if not self.pending:
                return 200, b'nothing to confirm'
            if self.confirm_fail:
                return 200, b'ESP_FAIL'
            self.pending = False
            self.confirms += 1
            return 200, b'ESP_OK'
        if method == 'POST' and base == '/update':
            data = read_body(body_len)
            if self.pending:
                return 409, b'current firmware is not confirmed yet'
            if self.busy or self.busy_update:
                return 409, b'busy: FPGA load from the instrument (no flash writes now)'
            try:
                img = IM.Image(data)
            except IM.ImageError:
                return 400, b'not a dposesp image'
            if len(data) != body_len or img.project != IM.PROJECT or img.chip_id != IM.CHIP_IDS[self.chip]:
                return 400, b'not a dposesp image'
            self.updates.append((img.version, img.sha256))
            self._boot_new(img)
            return 200, b'ok, rebooting'
        return 404, b'not found'

    def _route_m0(self, method, base, q, body_len, read_body):
        """upd_esp.c: upd_http_update, h_upd_apply, h_upd_cancel, h_upd_state."""
        u = self.upd
        if method == 'GET' and base == '/api/ota/state':
            return u.http_reply(UM.OK)
        if method != 'POST':
            return 404, b'not found'
        if base == '/update':
            data = read_body(body_len)
            if self.busy:                                       # main.c flash_wr_wrap
                return 409, b'busy: FPGA load from the instrument (no flash writes now)'
            try:
                crc = int(q['crc'], 16)
            except (KeyError, ValueError):
                return 400, b'need ?crc=<CRC-32 of the image, hex>'
            if self.busy_update:
                return u.http_reply(UM.BUSY_OTHER)
            r = u.http_update(data, crc, q.get('ver', '')[:32])
            if r == UM.OK:
                img = IM.Image(data)
                self.updates.append((img.version, img.sha256))
            return u.http_reply(r)
        if base == '/api/ota/apply':
            try:
                ln, crc = int(q['len'], 10), int(q['crc'], 16)
            except (KeyError, ValueError):
                return u.http_reply(UM.BAD_ARG)
            return u.http_reply(u.http_apply(ln, crc))
        if base == '/api/ota/cancel':
            return u.http_reply(u.cancel('http'))
        return 404, b'not found'

    # ---- server
    def start(self):
        fm = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def _do(self, method):
                n = int(self.headers.get('Content-Length') or 0)

                def rb(k):
                    return self.rfile.read(k)
                with fm.lock:
                    res = fm.handle(method, self.path, self.headers.get('Authorization'), n, rb)
                if res is None:
                    self.connection.close()
                    self.close_connection = True
                    return
                st, b = res
                self.send_response(st)
                self.send_header('Content-Length', str(len(b)))
                self.end_headers()
                self.wfile.write(b)

            def do_GET(self):
                self._do('GET')

            def do_POST(self):
                self._do('POST')

        self.srv = ThreadingHTTPServer(('127.0.0.1', 0), H)
        self.srv.daemon_threads = True
        self.port = self.srv.server_address[1]
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        return self

    def stop(self):
        if self.srv:
            self.srv.shutdown()
            self.srv.server_close()


def make_image(version, chip='esp32c5', project='dposesp', size=4000, seed=0, elf=None):
    """Synthetic image with the right layout (for tests; not firmware)."""
    import random
    import struct
    b = bytearray(random.Random(seed).randbytes(size))
    b[0] = IM.IMG_MAGIC
    struct.pack_into('<H', b, 12, IM.CHIP_IDS[chip])
    struct.pack_into('<I', b, 32, IM.APP_DESC_MAGIC)
    b[48:80] = version.encode().ljust(32, b'\0')
    b[80:112] = project.encode().ljust(32, b'\0')
    b[176:208] = bytes.fromhex(elf) if elf else hashlib.sha256(version.encode() + bytes([seed])).digest()
    return bytes(b)
