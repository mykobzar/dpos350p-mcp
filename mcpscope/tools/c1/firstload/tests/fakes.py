"""C1-V: fake device for checking the first-load scenario on the PC ("the first-load scenario is checked on the PC with
a fake module").

  Device       — state: whether it is on (reset line), what the chip holds (stock / new / erased), key, USERCODE; which
                 pin directions the SAMPLE snapshot of the new design will show (`flip` — pins with an inverted control bit).
  FakeModuleHTTP — HTTP "like module 0.15.0" (Basic admin:password; only the calls the scenario makes, from the source
                 `mcpscope/esp/main/main.c`, `fpgaload.c`): /api/status, /api/jtag/read (whitelist 0x11, 0x13, 0x41, 0x01),
                 /api/fpga/upload|arm|load|reload, /api/button (hold=1 | ms=N), /api/button/release. Each request goes to `seen`.
  FakeLoaderLink — loader channel (GET_INFO, BATTERY, APP_LIST, FILE_CRC, FILE_READ, APP_START), behind it — `WifiRelay`
                 (`mcpscope/tools/l4/fake_module.py`, TCP 5350 + DPOSAUTH): the scenario goes over real TCP.

What is NOT like the device here 🟡: the chip behaviour is simplified (the load is instant; "does the new design hold power" is a flag);
restoring the stock design without the key does not power the device off (the pull-up during load keeps pin 6 at 1 🟡) — flag
`reload_powers_off`; a key press on a powered device switches it off."""
import base64
import json
import os
import struct
import sys
import threading
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..', '..'))
for _p in (ROOT, os.path.join(ROOT, 'host')):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from mcpscope.tools.c1.pins import pinlist as PL      # noqa: E402
from mcpscope.tools.c1.pins import snapshot as S      # noqa: E402
from mcpscope.tools.l1 import link as L               # noqa: E402
from mcpscope.tools.l3 import appinf as AI            # noqa: E402
from mcpscope.tools.l3 import applist as AL           # noqa: E402

PASSWORD = 'test-pass-c1'
ID = bytes([0x06, 0, 0, 0, 0x11, 0x00, 0x48, 0x1B])      # fpgaload.c fl_has_id


def make_design(seed=1, size=4096):
    b = bytearray((i * 37 + seed) & 0xFF for i in range(size))
    b[64:72] = ID
    return bytes(b)


def make_bits(which='new', pe=(0, 0, 0), flip=()):
    """544-bit snapshot: directions per the `which` list, levels PE1, PE2, PE3 = pe; pins from flip — control bit inverted."""
    bits = [0] * PL.BSR_LEN
    P = PL.PINS
    pe1, pe2, pe3 = pe
    bits[P[PL.PE1].dat], bits[P[PL.PE2].dat], bits[P[PL.PE3].dat] = pe1, pe2, pe3
    for n, e in S.LISTS[which].items():
        if e == 'pe':
            o = (pe1 == 1) if n in PL.PE_C else (pe1 == 1 or (pe2 == 0 and pe3 == 0))
        else:
            o = e == PL.OUT
        bits[P[n].ctl] = 0 if o else 1
    for n in flip:
        bits[P[n].ctl] ^= 1
    return bits


def to_hex(bits):
    b = bytearray((len(bits) + 7) // 8)
    for i, v in enumerate(bits):
        b[i // 8] |= (v & 1) << (i % 8)
    return b.hex().upper()


class Device:
    def __init__(self, on=True, battery=8, holds_power=True, load_result='ok', flip=(), snap_pe=(0, 0, 0),
                 reload_powers_off=False, stock_usercode=0x000084D0, version='0.15.0'):
        self.on, self.battery, self.holds_power, self.load_result = on, battery, holds_power, load_result
        self.flip, self.snap_pe, self.reload_powers_off = tuple(flip), snap_pe, reload_powers_off
        self.version = version
        self.crystal, self.usercode, self.stock_usercode = 'stock', stock_usercode, stock_usercode
        self.key_hold = False
        self.key_ms = 0
        self.presses = []
        self.events = []
        self.lock = threading.RLock()

    def ev(self, s):
        self.events.append(s)

    def bits(self):
        if self.crystal == 'new':
            return make_bits('new', self.snap_pe, self.flip)
        return make_bits('stock', (0, 0, 0))


class FakeModuleHTTP:
    def __init__(self, dev, password=PASSWORD):
        self.dev, self.password = dev, password
        self.seen = []
        self.auth_seen = []                 # per request: did it carry an Authorization header
        self.buf = None
        self.armed = False
        auth = 'Basic ' + base64.b64encode(('admin:%s' % password).encode()).decode()
        fake = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def _send(self, code, obj):
                b = (json.dumps(obj) if not isinstance(obj, str) else obj).encode()
                self.send_response(code)
                self.send_header('Content-Length', str(len(b)))
                self.end_headers()
                self.wfile.write(b)

            def _do(self, method):
                u = urlparse(self.path)
                q = {k: v[0] for k, v in parse_qs(u.query).items()}
                n = int(self.headers.get('Content-Length') or 0)
                body = self.rfile.read(n) if n else b''
                fake.seen.append((method, u.path, q))
                fake.auth_seen.append(self.headers.get('Authorization') is not None)
                if password and self.headers.get('Authorization') != auth:      # password '' — a module set up without a login
                    return self._send(401, 'auth required')
                with fake.dev.lock:
                    code, obj = fake.handle(method, u.path, q, body)
                return self._send(code, obj)

            def do_GET(self):
                self._do('GET')

            def do_POST(self):
                self._do('POST')

        self.srv = ThreadingHTTPServer(('127.0.0.1', 0), H)
        self.host, self.port = self.srv.server_address
        self.th = threading.Thread(target=self.srv.serve_forever, daemon=True)

    def start(self):
        self.th.start()
        return self

    def stop(self):
        self.srv.shutdown()
        self.srv.server_close()

    def paths(self):
        return [p for _m, p, _q in self.seen]

    def handle(self, method, path, q, body):
        d = self.dev
        if path == '/api/status':
            return 200, dict(version=d.version, pins=dict(reset=1 if d.on else 0),
                             button_ms_left=-1 if d.key_hold else d.key_ms, key=dict(hold=d.key_hold))
        if path == '/api/jtag/read':
            op = int(q.get('op', '-1'), 0)
            if op not in (0x11, 0x13, 0x41, 0x01):
                return 400, 'bad op, bits or half'
            if not d.on:
                return 409, 'instrument is off'
            bits = int(q.get('bits', '32'))
            if op == 0x01:
                return 200, dict(op=op, bits=bits, hex=to_hex(d.bits()[:bits]))
            v = {0x11: 0x1100481B, 0x13: d.usercode, 0x41: 0x0003F020}[op]
            return 200, dict(op=op, bits=bits, hex=v.to_bytes(4, 'little').hex().upper())
        if path == '/api/fpga/upload':
            self.armed = False
            if ID not in body[:512]:
                return 200, dict(result='not for this fpga')
            self.buf = body
            return 200, dict(result='ok', size=len(body), crc=zlib.crc32(body) & 0xffffffff)
        if path == '/api/fpga/arm':
            if not self.buf:
                return 200, dict(result='nothing uploaded')
            self.armed = True
            return 200, dict(result='ok')
        if path == '/api/button':
            hold, ms = q.get('hold') == '1', int(q.get('ms', '-1'))
            if hold:
                if not d.on:
                    return 409, 'instrument is off'
                d.key_hold = True
                d.ev('key hold')
                return 200, dict(ms=-1, hold=1)
            if ms == 0:
                d.key_hold = False
                return 200, dict(ms=0, hold=0)
            d.presses.append(ms)
            d.ev('press %d' % ms)
            if d.on:                                # a press on a powered device — power off
                d.on = False
            else:                                   # "1 s on a switched-off device: the device switched on"
                d.on = True
            return 200, dict(ms=ms, hold=0)
        if path == '/api/button/release':
            was = d.key_hold
            d.key_hold = False
            d.ev('release')
            if d.crystal == 'new' and not d.holds_power:
                d.on = False
            return 200, dict(released=int(was), instrument_on=int(d.on))
        if path == '/api/fpga/load':
            if not d.on:
                return 200, dict(result='instrument is off')
            if not self.buf or int(q.get('crc', '0'), 0) != (zlib.crc32(self.buf) & 0xffffffff):
                return 200, dict(result='crc mismatch')
            if not self.armed:
                return 200, dict(result='not armed')
            self.armed = False
            d.ev('load')
            if d.load_result != 'ok':
                d.crystal, d.usercode = 'stock', d.stock_usercode
                return 200, dict(result=d.load_result, key_held=int(d.key_hold), restored=2, usercode=d.usercode)
            d.crystal, d.usercode = 'new', int(q['user'], 0)
            if d.key_hold and d.holds_power:        # rule 5.3: pin 6 = 1 → key released
                d.key_hold = False
            return 200, dict(result='ok', key_held=int(d.key_hold), restored=-1, usercode=d.usercode, load_ms=2800)
        if path == '/api/fpga/reload':
            if not d.on:
                return 200, dict(result='instrument is off')
            d.crystal, d.usercode = 'stock', d.stock_usercode
            d.ev('reload')
            if d.reload_powers_off and not d.key_hold:
                d.on = False
            return 200, dict(result='ok', usercode=d.usercode)
        return 404, 'no such uri'


class FakeLoaderLink(L.Link):
    """Loader in the menu. Disk: /apps/<app>/APP.INF and the design file of kind `kind`."""

    def __init__(self, dev, app='TEST', kind='FAST', design=b'', build='mcpscope-ldr4', menu_status=0, inf_design=None):
        self.dev, self.app, self.kind, self.build, self.menu_status = dev, app, kind, build, menu_status
        self.fpg = '%08X.FPG' % 0xC300
        fw = b'\0' * 64
        self.files = {'/apps/%s/%s' % (app, self.fpg): design, '/apps/%s/TEST.BIN' % app: fw}
        inf_files = {'TEST.BIN': fw, self.fpg: design if inf_design is None else inf_design}
        self.files['/apps/%s/APP.INF' % app] = AI.build('Test', 'test app', '1.0', 'TEST.BIN', inf_files,
                                                         designs={kind: self.fpg}, default=kind)
        self.started = []
        self.seen = []

    def reconnect(self, wait_s=30.0):
        if not self.dev.on:
            raise L.LinkLost('device is switched off')

    def request(self, cmd, payload=b'', timeout=None):
        with self.dev.lock:
            self.seen.append(cmd)
            if not self.dev.on:
                raise L.LinkLost('device is switched off')
            if cmd == L.GET_INFO:
                o = bytearray(64)
                o[0], o[1] = 1, 0
                struct.pack_into('<HIII', o, 2, 4096, 65536, (1 << 18) | (1 << 21), 0x02030002)
                o[16:32] = self.build.encode()[:16].ljust(16, b'\0')
                return bytes(o)
            if cmd == L.BATTERY:
                return struct.pack('<BBHI', self.dev.battery, 1, 3700, 0)
            if cmd == AL.APP_LIST:
                items = [AL.Item('Standard', '', 0, flags=1),
                         AL.Item('Test', '/apps/' + self.app, 0, 0, False, 'test app', '1.0', [self.kind], self.kind)]
                return AL.pack(items, self.menu_status)
            if cmd == L.FILE_CRC:
                p = payload.rstrip(b'\0').decode('latin-1')
                if p not in self.files:
                    raise L.DeviceError(cmd, L.E_STATE, 'no such file')
                d = self.files[p]
                return struct.pack('<II', len(d), zlib.crc32(d) & 0xffffffff)
            if cmd == L.FILE_READ:
                off, n = struct.unpack_from('<II', payload)
                p = payload[8:].rstrip(b'\0').decode('latin-1')
                return self.files[p][off:off + n]
            if cmd == 0x0511:
                self.started.append(payload)
                return b''
            raise L.DeviceError(cmd, 3, 'unknown command')
