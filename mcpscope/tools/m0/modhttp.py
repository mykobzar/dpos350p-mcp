"""M0-V: HTTP client of the ESP module - the current 0.13.11 exchange (`dpos350p/esp/fw/main/main.c`) and the exchange of M0 builds per the ACTUAL M0-b code
(`mcpscope/esp/main/upd_esp.c`, `upd_logic.c`; `FRAMES.md` §5): `POST /update?crc=XXXXXXXX[&ver=…]` - receive only; `POST
/api/ota/apply?len=N&crc=XXXXXXXX`; `POST /api/ota/cancel`; `GET /api/ota/state` - all reply with JSON `{"result":"NAME","state":"ready",…}`
(`upd_http_reply`); `/api/status` has an `upd` object with fields `state` (string), `crc` (hex string), `wifi_apply_allowed` (bool) and others
(`upd_state_json`, upd_logic.c:314-326). Confirmation - `/api/ota/confirm` in main.c (text `ESP_OK`).
The control password is kept only in the request header; it is not in exception texts, repr or the log.
An empty password means "the module is set up without a login" (0.16.0+, change note Ч-049 §7): no `Authorization` header is sent.
The caller decides that explicitly; a module that does ask for a password then answers 401."""
import base64
import http.client
import json
from urllib.parse import quote

USER = 'admin'
PASS_ENV = 'DPOS_WIFI_PASS'
NO_PASS_HINT = ('no ESP module password: set the environment %s to the admin password of the module, or to an empty value (`export %s=`) if the module '
                'is set up without a password (the password is not accepted on the command line)' % (PASS_ENV, PASS_ENV))


def env_password(env):
    """The module password from the environment: a string, '' when the variable is set and empty - the explicit "this module is set up
    without a password" (0.16.0+) - or None when the variable is not set: the caller refuses with NO_PASS_HINT and connects nowhere."""
    return env.get(PASS_ENV)


def auth_hint(has_password):
    """What to check after the module refused the login (HTTP 401, or port 5350 closed right after the DPOSAUTH line)."""
    return 'check %s' % PASS_ENV if has_password else (
        '%s is empty, which means "module without a password", but this module asks for one: put its admin password there' % PASS_ENV)


class ModuleLost(Exception):
    """No reply (connection drop, timeout, parsing failed). Whether it was executed is unknown."""


class ModuleRefused(Exception):
    """The module replied with a refusal (401, 409, 4xx/5xx)."""

    def __init__(self, status, text=''):
        self.status, self.text = status, text
        super().__init__('HTTP %d %s' % (status, text[:120]))


class Client:
    def __init__(self, host, password, port=80, timeout=10.0):
        self.host, self.port, self.timeout = host, port, timeout
        self.has_login = bool(password)
        self._auth = 'Basic ' + base64.b64encode(('%s:%s' % (USER, password)).encode()).decode() if password else None

    def __repr__(self):
        return 'Client(%s:%d)' % (self.host, self.port)

    def request(self, method, path, body=None, timeout=None):
        """-> (status, bytes). Communication exceptions - only ModuleLost."""
        try:
            c = http.client.HTTPConnection(self.host, self.port, timeout=timeout or self.timeout)
            try:
                h = {'Authorization': self._auth} if self._auth else {}
                if body is not None:
                    h['Content-Type'] = 'application/octet-stream'
                c.request(method, path, body=body, headers=h)
                r = c.getresponse()
                return r.status, r.read()
            finally:
                c.close()
        except (OSError, http.client.HTTPException) as e:
            raise ModuleLost('%s %s: %s' % (method, path, type(e).__name__)) from None

    def _json(self, path):
        st, b = self.request('GET', path)
        if st != 200:
            raise ModuleRefused(st, b.decode('utf-8', 'replace'))
        try:
            d = json.loads(b)
        except ValueError:
            raise ModuleLost('GET %s: reply is not JSON' % path) from None
        if not isinstance(d, dict):
            raise ModuleLost('GET %s: reply is not an object' % path)
        return d

    def status(self):
        return self._json('/api/status')

    def spi_stat(self):
        """Read only; `fpga_guard.busy` - busy loading an FPGA design, `button_held` - key pressed. (`/api/fpga/status` is not used:
        it reads the FPGA over JTAG, and the lines must not be touched here.)"""
        return self._json('/api/spi/stat')

    def update(self, data, crc, ver='', timeout=180.0):
        """POST /update?crc=… with the image. 0.13.11 does not read the query string; M0 accepts without applying. -> (status, text)."""
        path = '/update?crc=%08x' % crc + ('&ver=' + quote(ver, safe='') if ver else '')
        st, b = self.request('POST', path, body=data, timeout=timeout)
        return st, b.decode('utf-8', 'replace')

    def confirm(self):
        st, b = self.request('POST', '/api/ota/confirm')
        return st, b.decode('utf-8', 'replace')

    def apply(self, length, crc):
        st, b = self.request('POST', '/api/ota/apply?len=%d&crc=%08x' % (length, crc))
        return st, b.decode('utf-8', 'replace')

    def cancel(self):
        st, b = self.request('POST', '/api/ota/cancel')
        return st, b.decode('utf-8', 'replace')


def wifi_apply_allowed(st):
    """`upd.wifi_apply_allowed` from /api/status: True / False; None - the object or field is missing (0.13.11)."""
    upd = st.get('upd')
    v = upd.get('wifi_apply_allowed') if isinstance(upd, dict) else None
    return v if isinstance(v, bool) else None


def parse_reply(text):
    """`upd_http_reply` reply body -> dict or None (not a JSON object: 0.13.11 text)."""
    try:
        d = json.loads(text)
    except ValueError:
        return None
    return d if isinstance(d, dict) else None
