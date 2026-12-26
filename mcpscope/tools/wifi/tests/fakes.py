"""W1: test scaffolding — fake loader (based on L2: files, APP_DELETE, ESP_STATE) with GET_STATUS, APP_START outcomes, MEM_READ;
fake module HTTP with /api/spi/stat (channel readiness) and /api/log; the `Rig` bench (L4 relay module + HTTP + tool run)."""
import struct

from mcpscope.tools.c1.firstload.tests import fakes as F0
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import fake_loader as FL2
from mcpscope.tools.l3 import applist as AL
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.wifi import cli

PW = 'w1-secret-Zq7!pass'
GET_STATUS, APP_START, MEM_READ = 0x0003, 0x0511, 0x0F10
LDR_BUILD = 'mcpscope-ldr4'


class W1Loader(FL2.FakeLoaderL2):
    """+ GET_STATUS (E_STATE with a string and detail, as loader.c:928), APP_START with an outcome, MEM_READ (image area — `mem_ok`).
    start: 'ok' — start accepted, GET_STATUS "in progress" `progress` times, then it becomes the app (GET_INFO answers as the app, proto 2);
           ('late', detail, text) — accepted, the refusal outcome is visible in GET_STATUS; ('now', status, detail, text) — refusal in the APP_START answer itself."""

    def __init__(self, *a, start='ok', progress=2, **kw):
        kw.setdefault('build', LDR_BUILD)
        super().__init__(*a, **kw)
        self.start, self.progress, self.status_text, self.status_detail = start, progress, 'loader menu is up: APP_LIST / APP_START / LOADER_UPDATE', 0
        self.app_mode = False
        self.mem_ok = (0x43000000, 0x43010000)
        self.started_cmds = []

    def _exec(self, cmd, p):
        if self.app_mode and cmd == L.GET_INFO:
            o = bytearray(super()._exec(cmd, p))
            o[0], o[1] = 2, 0
            o[16:32] = b'mcpscope-c1t'.ljust(16, b'\0')
            return bytes(o)
        if cmd == GET_STATUS:
            if self.progress_left > 0:
                self.progress_left -= 1
                raise L.DeviceError(cmd, L.E_STATE, 'loader: app start in progress')
            if self.app_mode:
                raise L.DeviceError(cmd, 3, 'unknown command')
            raise L.DeviceError(cmd, L.E_STATE, self.status_text, self.status_detail)
        if cmd == APP_START:
            self.started_cmds.append(p)
            s = self.start
            if isinstance(s, tuple) and s[0] == 'now':
                raise L.DeviceError(cmd, s[1], s[3], s[2])
            super()._exec(cmd, p)
            if p == b'\0':
                self.status_text = 'loader: Standard (factory) mode; reading and REBOOT only'
                return b''
            if s == 'ok':
                self.progress_left = self.progress
                self.after_progress = 'app'
            else:
                self.progress_left = 1
                self.status_detail, self.status_text = s[1], s[2]
            return b''
        if cmd == MEM_READ:
            a, n = struct.unpack_from('<II', p)
            lo, hi = self.mem_ok
            if a < lo or a + n > hi:
                raise L.DeviceError(cmd, L.E_RANGE, 'MEM_READ over Wi-Fi: only the loader image (S8 4.2)', 32)
            return bytes((a + i) & 255 for i in range(n))
        return super()._exec(cmd, p)

    progress_left = 0
    after_progress = None

    def request(self, cmd, payload=b'', timeout=None):
        try:
            return super().request(cmd, payload, timeout)
        finally:
            if cmd == GET_STATUS and self.progress_left == 0 and self.after_progress == 'app':
                self.app_mode, self.after_progress = True, None


class FakeHttp(F0.FakeModuleHTTP):
    """Module 0.15.0, only what the tool needs: /api/status, /api/spi/stat (running after `ready_after` polls), /api/log."""

    def __init__(self, password=PW, on=True, ready_after=0, log='module: start\nSPI channel started\n', dev=None):
        self.dev = dev or F0.Device(on=on)
        super().__init__(self.dev, password)
        self.ready_after, self.polls, self.log = ready_after, 0, log

    def handle(self, method, path, q, body):
        if path == '/api/spi/stat':
            self.polls += 1
            return 200, dict(running=self.polls > self.ready_after, starts=1, frames=10, bad_crc=0)
        if path == '/api/log':
            return 200, self.log
        if path == '/api/status':
            c, o = super().handle(method, path, q, body)
            o.update(uptime_s=123, ota=dict(state='valid'))
            return c, o
        return super().handle(method, path, q, body)


class Rig:
    def __init__(self, loader=None, http=None, password=PW, relay_kw=None, relay_password=None):
        self.loader = loader or W1Loader()
        self.http = (http or FakeHttp()).start()
        self.clock = [0.0]
        self.relay_password = (password if relay_password is None else relay_password).encode()
        self.relay_kw = relay_kw or {}
        self.relay = None
        self.password = password
        self.out, self.err = [], []
        self.start_relay()

    def start_relay(self, **kw):
        if self.relay:
            self.relay.stop()
        k = dict(self.relay_kw)
        k.update(kw)
        self.relay = FM.WifiRelay(self.loader, password=self.relay_password, sleep=getattr(self.loader, 'advance', None), **k).start()
        return self.relay

    def sleep(self, dt):
        self.clock[0] += dt
        if self.relay:
            self.relay.sleep(dt)

    def now(self):
        return self.clock[0]

    def argv(self, args):
        return list(args) + ['--host', '127.0.0.1:%d' % self.relay.port, '--http-port', str(self.http.port)]

    def run(self, args, env=None, host=True):
        e = {'DPOS_WIFI_PASS': self.password}
        e.update(env or {})
        e = {k: v for k, v in e.items() if v is not None}
        argv = self.argv(args) if host else list(args)
        return cli.main(argv, env=e, out=self.out.append, err=self.err.append, sleep=self.sleep, now=self.now)

    def text(self):
        return '\n'.join(self.out + self.err)

    def close(self):
        self.relay.stop()
        self.http.stop()


class AppAfterStart(F0.FakeLoaderLink):
    """firstload bench loader that after APP_START with a design answers as the app (GET_INFO: protocol 2)."""
    started_app = False

    def request(self, cmd, payload=b'', timeout=None):
        out = super().request(cmd, payload, timeout)
        if cmd == APP_START and payload != b'\0':
            self.started_app = True
        if cmd == L.GET_INFO and self.started_app:
            o = bytearray(out)
            o[0] = 2
            o[16:32] = b'mcpscope-c1t'.ljust(16, b'\0')
            return bytes(o)
        return out
