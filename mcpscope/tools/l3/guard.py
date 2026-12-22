"""L3-V: path admission on the PC side, the "second line" of defence (the installer does not send forbidden requests; only the check
on the device counts as protection). Every write command goes through GuardedLink: a path outside the allowed set is refused before sending.

Policies (2026-11-26):
  AppPolicy(NAME)  write, folder creation, delete, rename: only inside `/apps/<NAME>/` and the folder `/apps/<NAME>` itself
  OneShotPolicy    only DELETE of `/doom`, `/decoders` and everything inside; no write, create or rename
Never: the root, loader files, reflash files, `..`, other apps' folders (including another app's TMP/), `/apps` without a name.
Exactly the set of commands the installer needs is allowed; others (REBOOT, LOADER_UPDATE, USB_MODE, MEM_READ, ESP_*) are refused."""
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1.installer import Refused
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3.applist import APP_LIST

READ_CMDS = {L.GET_INFO, L.BATTERY, L.FILE_LIST, L.FILE_READ, L.FILE_CRC, APP_LIST}
WRITE_OPS = {L.FILE_WRITE: 'write', L.FILE_DELETE: 'delete', L.MKDIR: 'mkdir', L.FILE_RENAME: 'rename'}
ONESHOT_ROOTS = ('doom', 'decoders')
ISO = '.' + 'iso'                      # reflash file extension (forbidden in any path)


class GuardRefused(Refused):
    pass


def bad_chars(p):
    """Common restrictions for any path."""
    if not p.startswith('/') or len(p.encode('latin-1', 'replace')) >= 128:
        return 'path not from the root or longer than 127 bytes'
    if any(ord(c) < 0x20 or ord(c) >= 0x80 or c in ':\\~' for c in p):
        return 'invalid character'
    if '//' in p or ISO in p.lower():
        return '"//" or a reflash file name'
    for c in p.split('/')[1:]:
        if c in ('.', '..') or c.endswith(('.', ' ')) or not c:
            return 'component ".", "..", empty or with a trailing dot/space'
    return None


class AppPolicy:
    def __init__(self, name):
        if not A.APP_RE.match(name):
            raise ValueError('app name does not follow the naming rules: %r' % name)
        self.name = name
        self.root = '/apps/' + name

    def check(self, op, p):
        """-> None if allowed, otherwise the reason."""
        r = bad_chars(p)
        if r:
            return r
        parts = p.split('/')[1:]
        if len(parts) < 2 or parts[0] != 'apps' or parts[1] != self.name:
            return 'outside %s/' % self.root
        rest = parts[2:]
        if not rest:
            return None if op in ('mkdir', 'delete') else 'write of the app folder itself'
        if not all(A.comp_ok(c) for c in rest):
            return 'name outside the naming rules'
        return None


class OneShotPolicy:
    def check(self, op, p):
        r = bad_chars(p)
        if r:
            return r
        if op != 'delete':
            return 'in /doom, /decoders: delete only'
        parts = p.split('/')[1:]
        if parts[0].lower() not in ONESHOT_ROOTS:
            return 'outside /doom, /decoders'
        return None


def _path(b, at=0):
    e = b.find(b'\0', at)
    if e < 0:
        raise GuardRefused('path without terminator in the request')
    return b[at:e].decode('latin-1'), e + 1


def request_paths(cmd, payload):
    """-> list of (operation, path) for a write command."""
    if cmd == L.FILE_WRITE:
        return [('write', _path(payload, 5)[0])]
    if cmd == L.FILE_DELETE:
        return [('delete', _path(payload)[0])]
    if cmd == L.MKDIR:
        return [('mkdir', _path(payload)[0])]
    a, e = _path(payload)
    return [('delete', a), ('write', _path(payload, e)[0])]


class GuardedLink(L.Link):
    """Link wrapper: passes only what the policy admits. Log of the sent writes: `sent`."""

    def __init__(self, link, policy):
        self.link, self.policy = link, policy
        self.sent = []

    def request(self, cmd, payload=b'', timeout=None):
        if cmd in WRITE_OPS:
            if len(payload) < 5 and cmd == L.FILE_WRITE:
                raise GuardRefused('FILE_WRITE shorter than the header')
            for op, p in request_paths(cmd, payload):
                why = self.policy.check(op, p)
                if why:
                    raise GuardRefused('%s %s: %s (second line of defence)' % (op, p, why))
                self.sent.append((op, p))
        elif cmd not in READ_CMDS:
            raise GuardRefused('command %#06x not allowed for the installer' % cmd)
        return self.link.request(cmd, payload, timeout)

    def reconnect(self, wait_s=30.0):
        return self.link.reconnect(wait_s)

    def close(self):
        return self.link.close()

    def __getattr__(self, k):                 # everything else (fake loader counters etc.) comes from the real link
        return getattr(self.link, k)
