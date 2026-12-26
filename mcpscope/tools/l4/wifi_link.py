"""L4-V: link to the loader over Wi-Fi through the ESP module — TCP 5350, `DPOSAUTH password\\n` (`DPOSAUTH\\n` for a module set up without
a password, 0.16.0+: an empty password given explicitly by the caller), then loader frames (version 1) unchanged.

The interface is the same as in `tools/l1/link.py` (`Link`: request / reconnect / close; errors `DeviceError`, `LinkLost`), so the installers
l1, l3 and `esp_ctl` work through it without changes (wrapper — `cli.py`). Frame, repeat by seq, reply parsing — `host/dposlib/client.py:Dpos`
(the same code as for USB; the transport is substituted), only TCP here.

Source of the rules: the ESP module spec (port 5350, one DPOSAUTH line, one client, a new one evicts the previous one; the password — never on the command
line, in the journal, messages or the report), the loader spec and change Ch-008 (commands over Wi-Fi).

What this file does:
  • `WifiTransport` — TCP + DPOSAUTH; the password lives in a `bytearray` and is wiped (`wipe`) on `WifiLink.wipe()`; it does not get into messages;
  • `WifiLink` — the link, reconnecting (including after eviction by another client), clear errors: `AuthFailed` (not repeated),
    `Evicted` (evicted again and again — we do not fight), `LinkLost` (drop, no reply);
  • `WifiPolicy` — the SECOND line on the PC side (protection — on the device): ESP_NET_*, ESP_FW_*, ESP_RESTART, USB_MODE are not sent
    over Wi-Fi (`OnlyUsb`: "USB only"); before a write (FILE_WRITE/DELETE/MKDIR/RENAME, LOADER_UPDATE, APP_DELETE) the battery ≥ 40 % is checked
    (as in the installers of the previous stages: `need_battery`).
"""
import collections
import os
import socket
import sys
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1.installer import Refused  # noqa: E402

DEFAULT_HOST, DEFAULT_PORT = 'dpos-esp', 5350        # ESP module spec: network name and port
APP_DELETE = 0x0522
ESP_STATE, ESP_NET_SET, ESP_NET_FORGET, ESP_FW_BEGIN, ESP_FW_DATA, ESP_FW_APPLY, ESP_FW_CONFIRM, ESP_FW_STAT, ESP_RESTART, ESP_FW_CANCEL = range(0x0530, 0x053A)
ESP_KEY_RELEASE = 0x053A

# never sent over Wi-Fi (change Ch-008): the second path to the ESP module — USB only; USB_MODE concerns USB itself.
# ESP_STATE (0x0530) and ESP_KEY_RELEASE (0x053A) — allowed.
USB_ONLY = frozenset(range(ESP_NET_SET, ESP_FW_CANCEL + 1)) | {L.USB_MODE}
USB_ONLY_NAMES = {ESP_NET_SET: 'ESP_NET_SET', ESP_NET_FORGET: 'ESP_NET_FORGET', ESP_FW_BEGIN: 'ESP_FW_BEGIN', ESP_FW_DATA: 'ESP_FW_DATA',
                  ESP_FW_APPLY: 'ESP_FW_APPLY', ESP_FW_CONFIRM: 'ESP_FW_CONFIRM', ESP_FW_STAT: 'ESP_FW_STAT', ESP_RESTART: 'ESP_RESTART',
                  ESP_FW_CANCEL: 'ESP_FW_CANCEL', L.USB_MODE: 'USB_MODE'}
# write commands: the battery is checked before them (file installation and update — ≥ 40 %)
WRITES = frozenset({L.FILE_WRITE, L.FILE_DELETE, L.MKDIR, L.FILE_RENAME, L.LOADER_UPDATE, APP_DELETE})
BATT_EVERY_S = 600.0                 # safety rules: battery — at least once every 10 minutes
MAX_EVICTIONS, EVICT_WINDOW_S = 3, 60.0


class OnlyUsb(Refused):
    """The command is not sent over Wi-Fi: "USB only". Nothing sent."""


class AuthFailed(L.LinkLost):
    """The ESP module closed the connection right after DPOSAUTH, there was never a reply: password not accepted (or the ESP module does not pass the bytes).
    Not repeated: repeats with the same password change nothing."""


class Evicted(L.LinkLost):
    """Another client evicts us again and again (one client, a new one evicts the previous one); we stop taking the link back."""


class WifiTransport:
    """Like `host/dposlib/transport.py:TcpTransport`, but: the password — `bytearray`, wiped after sending; closing by the ESP module is recorded
    (`peer_closed`); errors — without the password."""

    def __init__(self, host, port, password, timeout=5.0, connect=socket.create_connection):
        self.name = '%s:%d' % (host, port)
        self.peer_closed = False
        self.got_data = False
        try:
            self.s = connect((host, port), timeout=timeout)
        except socket.gaierror:
            raise L.LinkLost('name %r not found in the network: set the ESP module address — environment DPOS_ESP_HOST=<IP> (`--host`); IP — in the DHCP table '
                             'of the router or `esp_ctl state` over USB' % host) from None
        except socket.timeout:
            raise L.LinkLost('ESP module %s did not answer the connection within %.0f s' % (self.name, timeout)) from None
        except OSError as e:
            raise L.LinkLost('no connection to the ESP module %s: %s' % (self.name, e.strerror or type(e).__name__)) from None
        try:
            self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            line = bytearray(b'DPOSAUTH')          # no password (a module set up without one, 0.16.0+): the word alone
            if password:
                line += b' '
                line += password
            line += b'\n'
            try:
                self.s.sendall(line)
            finally:
                wipe(line)
        except OSError as e:
            self.close()
            raise L.LinkLost('drop while sending DPOSAUTH: %s' % (e.strerror or type(e).__name__)) from None

    def write(self, b):
        try:
            self.s.sendall(b)
        except OSError as e:
            self.peer_closed = True
            raise ConnectionError('TCP: %s' % (e.strerror or type(e).__name__)) from None

    def read(self, timeout):
        self.s.settimeout(timeout)
        try:
            d = self.s.recv(1 << 17)
        except (socket.timeout, TimeoutError):
            return b''
        except OSError as e:
            self.peer_closed = True
            raise ConnectionError('TCP: %s' % (e.strerror or type(e).__name__)) from None
        if not d:
            self.peer_closed = True
            raise ConnectionError('the ESP module closed the connection')
        self.got_data = True
        return d

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def wipe(b):
    if isinstance(b, bytearray):
        for i in range(len(b)):
            b[i] = 0


def parse_spec(spec):
    """'wifi' | 'wifi:HOST' | 'wifi:HOST:PORT' → (host, port). The default host — `DPOS_ESP_HOST` or `dpos-esp`."""
    if spec != 'wifi' and not spec.startswith('wifi:'):
        raise ValueError('port %r is not Wi-Fi' % spec)
    parts = spec.split(':')[1:]
    host = parts[0] if parts and parts[0] else os.environ.get('DPOS_ESP_HOST', DEFAULT_HOST)
    if len(parts) > 2:
        raise ValueError('wifi[:HOST[:PORT]]')
    return host, (int(parts[1]) if len(parts) == 2 else DEFAULT_PORT)


class WifiLink(L.DposLink):
    def __init__(self, host=DEFAULT_HOST, port=DEFAULT_PORT, password=None, timeout=4.0, connect_timeout=5.0, sleep=time.sleep,
                 now=time.monotonic, connect=socket.create_connection, log=None):
        super().__init__('wifi', timeout)
        self.host, self.port = host, port
        self._pw = password if isinstance(password, bytearray) else bytearray(password or b'')
        self.connect_timeout, self._sleep, self._now, self._connect = connect_timeout, sleep, now, connect
        self.log = log or (lambda s: None)
        self.ever_ok = False                       # there was at least one valid reply during the session
        self.fatal = None
        self.strikes = 0
        self.evictions = collections.deque()
        self.connects = 0

    def __repr__(self):
        return 'WifiLink(%s:%d)' % (self.host, self.port)

    def wipe(self):
        wipe(self._pw)

    # ---- connection
    def _open(self):
        self._host_path()
        from dposlib.client import Dpos
        tr = WifiTransport(self.host, self.port, self._pw, self.connect_timeout, self._connect)
        self.connects += 1
        d = Dpos(tr, timeout=self.timeout)
        d.retries = 1
        self.d = d
        try:
            self._probe(d, tr)                      # probe frame: length limits and protocol version (loader 1, app 2)
        except Exception as e:                      # noqa: BLE001
            closed = tr.peer_closed
            self.close()
            if closed and not self.ever_ok and not tr.got_data:
                self.strikes += 1
                if self.strikes >= 2:                # once could be a network drop; twice in a row without a single reply — the password
                    self.fatal = AuthFailed('the ESP module closed the connection twice right after DPOSAUTH, with no replies: password not accepted '
                                            '(or the ESP module does not pass bytes to the processor)')
                    raise self.fatal from None
                raise L.LinkLost('the ESP module closed the connection right after DPOSAUTH (password not accepted or a drop): repeating once') from None
            if closed:
                raise L.LinkLost('connection closed by the ESP module while connecting (eviction by another client?)') from None
            raise L.LinkLost('the loader did not answer through the ESP module: %s' % type(e).__name__) from None
        d.retries = 3

    @staticmethod
    def _probe(d, tr):
        """Probe GET_INFO with one attempt. C1-B return 1, finding no. 154: a device of another major version answers E_VERSION, and
        `Dpos.request` switches to its version (`d.ver`), spending an attempt on it (host/dposlib/client.py:142-149) — with one attempt
        an app of version 2 never opened. The version switch does not count as an attempt: if the E_VERSION reply changed
        `d.ver` and the connection is intact, the same GET_INFO is sent once more with the device version (once). The loader (version 1) answers
        on the first attempt — nothing changes for it; other refusals — as before."""
        v0 = d.ver
        try:
            return d.get_info()
        except Exception:                           # noqa: BLE001
            if d.ver == v0 or tr.peer_closed:
                raise
        return d.get_info()

    def request(self, cmd, payload=b'', timeout=None):
        if self.fatal:
            raise self.fatal
        if self.d is None:
            self._open()
        tr = self.d.tr
        try:
            out = super().request(cmd, payload, timeout)
        except L.LinkLost as e:
            if tr.peer_closed:
                self._note_eviction()
                self.close()
                raise L.LinkLost('connection closed by the ESP module (eviction by another client or a drop): %s' % e) from None
            self.close()
            raise
        self.ever_ok = True
        return out

    def _note_eviction(self):
        t = self._now()
        self.evictions.append(t)
        while self.evictions and t - self.evictions[0] > EVICT_WINDOW_S:
            self.evictions.popleft()

    def reconnect(self, wait_s=30.0):
        """Reconnect; on eviction — connect again, but no more than MAX_EVICTIONS times per EVICT_WINDOW_S."""
        if self.fatal:
            raise self.fatal
        self.close()
        if len(self.evictions) >= MAX_EVICTIONS:
            raise Evicted('the link was taken from us %d times within %.0f s: another client (PC or app) holds port %d of the ESP module; '
                          'not taking it back' % (len(self.evictions), EVICT_WINDOW_S, self.port))
        t0, n, last = self._now(), 0, None
        while self._now() - t0 < wait_s and n < 100:
            try:
                self._open()
                self.log('connection to the ESP module restored')
                return
            except AuthFailed:
                raise
            except L.LinkLost as e:
                last = e
                n += 1
                self._sleep(min(0.5 * n, 2.0))
        raise L.LinkLost('ESP module %s:%d did not answer within %.0f s: %s' % (self.host, self.port, wait_s, last))

    def close(self):
        d, self.d = self.d, None
        if d is not None:
            try:
                d.close()
            except Exception:                       # noqa: BLE001
                pass


class WifiPolicy(L.Link):
    """The second line on the PC side (loader spec, change Ch-008). Refusal — BEFORE sending."""

    def __init__(self, link, sleep=time.sleep, now=time.monotonic, log=None):
        self.link, self._sleep, self._now = link, sleep, now
        self.log = log or (lambda s: None)
        self._batt_t = None
        self.sent = []                              # numbers of commands sent to the link

    def _need_battery(self, cmd):
        if self._batt_t is not None and self._now() - self._batt_t < BATT_EVERY_S:
            return
        b = L.battery(self.link, wait=self._sleep)
        self.sent.append(L.BATTERY)
        if b is None:
            raise Refused('battery not read before a write (%#06x) over Wi-Fi: stop (safety rules)' % cmd)
        if b < M.BATT_MIN:
            raise Refused('battery %d %% < %d %% before a write (%#06x) over Wi-Fi: stop' % (b * 10, M.BATT_MIN * 10, cmd))
        self._batt_t = self._now()
        self.log('battery %d %% (Wi-Fi line check)' % (b * 10))

    def request(self, cmd, payload=b'', timeout=None):
        if cmd in USB_ONLY:
            raise OnlyUsb('%s (%#06x): not sent over Wi-Fi, USB only (the second path to the ESP module; over Wi-Fi the ESP module has its own HTTP)'
                          % (USB_ONLY_NAMES.get(cmd, 'command'), cmd))
        if cmd in WRITES:
            self._need_battery(cmd)
        self.sent.append(cmd)
        out = self.link.request(cmd, payload, timeout)
        if cmd == L.BATTERY and len(out) >= 2 and out[1] and out[0] >= M.BATT_MIN:
            self._batt_t = self._now()
        return out

    def reconnect(self, wait_s=30.0):
        return self.link.reconnect(wait_s)

    def close(self):
        return self.link.close()

    def wipe(self):
        w = getattr(self.link, 'wipe', None)
        if w:
            w()

    def __getattr__(self, k):
        return getattr(self.link, k)


def open_link(spec, password, **kw):
    """'wifi[:HOST[:PORT]]' → WifiPolicy(WifiLink). password — bytearray (wiped by `.wipe()`)."""
    host, port = parse_spec(spec)
    pol_kw = {k: kw[k] for k in ('sleep', 'now', 'log') if k in kw}
    return WifiPolicy(WifiLink(host, port, password, **kw), **pol_kw)
