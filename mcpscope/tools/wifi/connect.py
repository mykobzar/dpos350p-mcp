"""W1: connecting to the ESP module over Wi-Fi — address, password, waiting for the module channel to be ready.

Module address (in order): `--host` → environment `DPOS_ESP_HOST` → names `dpos-esp`, `dpos-esp.local` (if the network resolves them; 3 attempts with a 0.7 s pause; the last remembered IP is not used — the password would go to a foreign host after an address change, finding No. 270) → an error with
a hint. Format — `HOST` or `HOST:TCP` (IPv4 or a name). Ports: TCP 5350 (loader channel, per the module spec), HTTP 80 (module state).
Password — ONLY the environment `DPOS_WIFI_PASS` (per the module spec): not the command line, not keyboard input, not the log, not the output. Kept in a `bytearray`
and erased (`wipe`) at the end of the work. A module 0.16.0+ may be set up without a password (the user's choice, change note Ч-049 §7): say so
with an EMPTY value (`export DPOS_WIFI_PASS=`) — then no login is sent over HTTP and the port 5350 line is `DPOSAUTH` alone. A variable that
is not set is an error with a hint, never a try without a password.

Module channel readiness (finding F1: "ESP does not answer"): module 0.15.0 brings up the channel to the processor (SPI) no earlier than 20 s
after the device is switched on — `esp/main/main.c` monitor_task ("reset_high_us … > 20000000", `sl_start`), the monitor polls every 2 s, i.e. 20…22 s
✅ (source). Until the channel is up, the loader does not answer a module request. The state is read over the module HTTP (read only):
`GET /api/status` → `pins.reset` (1 — device on), `GET /api/spi/stat` → `running` (SPI channel started, spilink.c:859). Hence:
  HTTP does not answer → "module does not answer" (with the device off the module sleeps, safety rule 22);
  `pins.reset` = 0 → "device is off";
  `pins.reset` = 1 and `running` = false → "module channel not up yet";
  `running` = true → ready.
HTTP 401 — password not accepted: no waiting, an error."""
import os
import socket
import sys
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.m0 import modhttp as H  # noqa: E402

NAMES = ('dpos-esp', 'dpos-esp.local')
RESOLVE_TRIES, RESOLVE_PAUSE_S = 3, 0.7     # F1.4-D: the mDNS/DNS answer to the first request is sometimes lost (2026-12-02 the name did not resolve) — retry
TCP_PORT, HTTP_PORT = 5350, 80
WAIT_S = 30.0
POLL_S = 2.0
HINT_HOST = ('module address not found. Set the environment DPOS_ESP_HOST=<module IP> (or `--host IP`). To find the IP: the router DHCP table '
             '(device "dpos-esp"/"espressif"), or `esp_ctl state --usb-port usb` over USB (the "address" line). The names %s do not resolve in this network.'
             % ', '.join(NAMES))


class ConfigError(Exception):
    """Address or password missing; the module was not contacted."""


class NotReady(Exception):
    """The module is not ready within the allotted time (text — the last state)."""


class ModuleAuth(Exception):
    """The module (HTTP) did not accept the password."""


def split_host(s):
    """'HOST' | 'HOST:PORT' → (host, port or None)."""
    s = (s or '').strip()
    if s.count(':') == 1:
        h, p = s.split(':')
        try:
            return h, int(p)
        except ValueError:
            raise ConfigError('address %r: the port must be a number (HOST[:TCP])' % h) from None
    if s.count(':') > 1:
        raise ConfigError('address %r: IPv4 or a name is required (HOST[:TCP])' % s)
    return s, None


def resolve_host(arg, env, resolver=socket.getaddrinfo, sleep=time.sleep):
    """→ (host, TCP port or None, source). A name is checked by resolving it; ConfigError with a hint if there is no address."""
    if arg:
        h, p = split_host(arg)
        return h, p, '--host'
    if env.get('DPOS_ESP_HOST'):
        h, p = split_host(env['DPOS_ESP_HOST'])
        return h, p, 'DPOS_ESP_HOST'
    for k in range(RESOLVE_TRIES):
        if k:
            sleep(RESOLVE_PAUSE_S)
        for n in NAMES:
            try:
                resolver(n, None, socket.AF_INET)
            except (OSError, UnicodeError):
                continue
            return n, None, 'network name'
    raise ConfigError(HINT_HOST)


def get_password(env):
    """→ bytearray; empty — the explicit "module without a password" (the variable is set and empty). Not set — ConfigError."""
    pw = H.env_password(env)
    if pw is None:
        raise ConfigError(H.NO_PASS_HINT)
    return bytearray(pw.encode('utf-8'))


def wipe(b):
    if isinstance(b, bytearray):
        for i in range(len(b)):
            b[i] = 0


class Cfg:
    """Everything needed to connect. repr without the password."""

    def __init__(self, host, tcp_port=TCP_PORT, http_port=HTTP_PORT, password=None, wait_s=WAIT_S, how=''):
        self.host, self.tcp_port, self.http_port, self.wait_s, self.how = host, tcp_port, http_port, wait_s, how
        self.password = password if isinstance(password, bytearray) else bytearray(password or b'')

    def __repr__(self):
        return 'Cfg(%s:%d, http %d)' % (self.host, self.tcp_port, self.http_port)

    def spec(self):
        return 'wifi:%s:%d' % (self.host, self.tcp_port)

    def http(self, timeout=4.0):
        return H.Client(self.host, self.password.decode('utf-8'), self.http_port, timeout)

    def wipe(self):
        wipe(self.password)


def make_cfg(env, host_arg=None, tcp_port=None, http_port=None, wait_s=None, resolver=socket.getaddrinfo, sleep=time.sleep):
    host, port, how = resolve_host(host_arg, env, resolver, sleep)
    return Cfg(host, tcp_port or port or int(env.get('DPOS_ESP_TCP_PORT') or TCP_PORT), http_port or int(env.get('DPOS_ESP_HTTP_PORT') or HTTP_PORT),
               get_password(env), WAIT_S if wait_s is None else wait_s, how)


def module_state(cfg, timeout=4.0):
    """One poll of the module state (read only). → (code, text, status, spi); code: 'ready' | 'no_channel' | 'off' | 'down' | 'unknown'.
    Password not accepted — ModuleAuth."""
    c = cfg.http(timeout)
    try:
        st = c.status()
    except H.ModuleRefused as e:
        if e.status == 401:
            raise ModuleAuth('module %s:%d did not accept the password (HTTP 401): %s' % (cfg.host, cfg.http_port, H.auth_hint(bool(cfg.password)))) from None
        raise
    except H.ModuleLost as e:
        return 'down', 'module %s:%d does not answer over HTTP (%s): is the device off? with the device off the module sleeps; after switching on — wait' % (
            cfg.host, cfg.http_port, e), None, None
    pins = st.get('pins') if isinstance(st.get('pins'), dict) else {}
    if pins.get('reset') == 0:
        return 'off', 'device is off (RESET line = 0): the module channel comes up ~20 s after switching on', st, None
    try:
        spi = c.spi_stat()
    except (H.ModuleRefused, H.ModuleLost):
        return 'unknown', 'the module answers, but the SPI channel state could not be read: trying directly', st, None
    if spi.get('running'):
        return 'ready', 'module channel is up', st, spi
    return 'no_channel', 'module channel not up yet (comes up ~20 s after the device is switched on)', st, spi


def wait_ready(cfg, out=print, sleep=time.sleep, now=time.monotonic, wait_s=None):
    """Waits for the module channel to be ready, up to `wait_s` (default cfg.wait_s). 0 — do not wait and do not poll. → (status, spi) or None.
    Not ready in time — NotReady; password not accepted — ModuleAuth."""
    w = cfg.wait_s if wait_s is None else wait_s
    if w <= 0:
        return None
    t0, last, last_t = now(), None, None
    while True:
        code, text, st, spi = module_state(cfg)
        if code in ('ready', 'unknown'):
            if code == 'unknown':
                out(text)
            elif last is not None:
                out('module channel is up (after %.0f s)' % (now() - t0))
            return st, spi
        el = now() - t0
        if code != last or last_t is None or el - last_t >= 6.0:
            out('%s; waiting (%.0f of %.0f s)' % (text, el, w))
            last, last_t = code, el
        if el + POLL_S > w:
            raise NotReady('%s — did not get it within %.0f s' % (text, w))
        sleep(POLL_S)
