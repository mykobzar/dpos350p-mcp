"""L3-V: fake loader for the L3 installer, based on `tools/l1/fake_loader.py` (link, request numbering, link drops),
but its own file: real folders (a disk with directories), APP_LIST with app folder states, path admission per the loader spec.

What it has: GET_INFO, BATTERY, FILE_LIST/READ/WRITE/CRC/DELETE/RENAME/MKDIR, APP_LIST (layout in `applist.py`, a PROPOSAL).
Path admission for writes: `/apps/<NAME>/...` per the naming rules; delete (delete only) of `/doom`, `/decoders` and what is inside; everything else
(root, `/DPOSMCP.BIN*`, reflash files, `..`) is refused with E_RANGE. Loader files are never written. Battery < 40 %: writes are refused.
Link drops as in L1: `drops=[(request no., 'before'|'after')]`; `reconnect_fail`: how many times reconnect() fails (None: always).
This is a model independent of L3-A/L3-B code, built from the spec text. Path admission here and in `guard.py` is deliberately different code: two
texts of one rule (guard on the PC side, here "on the device"); a divergence between them shows in the tests."""
import struct

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import applist as AL

BUILD = 'mcpscope-ldr1'
VERSION = 0x02000000
ISO = '.' + 'iso'


class Disk:
    """Directories and files in memory; names are case-insensitive (FAT), the spelling of the first creation is kept."""

    def __init__(self):
        self.dirs = {'': ''}                 # lower -> name (root is '')
        self.files = {}                      # lower -> (name, bytes)

    @staticmethod
    def _k(p):
        return p.rstrip('/').lower()

    def put(self, p, data):
        """For test setup: a file together with its parent folders."""
        parts = p.split('/')[1:]
        for i in range(1, len(parts)):
            self.dirs.setdefault(self._k('/' + '/'.join(parts[:i])), '/' + '/'.join(parts[:i]))
        self.files[self._k(p)] = (p, bytes(data))

    def mkdirs(self, p):
        parts = p.split('/')[1:]
        for i in range(1, len(parts) + 1):
            self.dirs.setdefault(self._k('/' + '/'.join(parts[:i])), '/' + '/'.join(parts[:i]))

    def data(self, p):
        v = self.files.get(self._k(p))
        return v[1] if v else None

    def isdir(self, p):
        return self._k(p) in self.dirs

    def parent_ok(self, p):
        return self._k(p.rsplit('/', 1)[0]) in self.dirs

    def write(self, p, off, data, fresh):
        if not self.parent_ok(p) or self._k(p) in self.dirs:
            return False
        cur = b'' if fresh or self._k(p) not in self.files else self.files[self._k(p)][1]
        if off > len(cur):
            return False
        old = self.files.get(self._k(p))
        self.files[self._k(p)] = (old[0] if old else p, cur[:off] + data + cur[off + len(data):])
        return True

    def mkdir(self, p):
        if self._k(p) in self.files or not self.parent_ok(p):
            return False
        self.dirs.setdefault(self._k(p), p)
        return True

    def delete(self, p):
        k = self._k(p)
        if k in self.files:
            del self.files[k]
            return True
        if k in self.dirs and k != '':
            if self.listdir(p):
                return False
            del self.dirs[k]
            return True
        return False

    def listdir(self, d):
        k = self._k(d)
        if k not in self.dirs:
            return None
        out = []
        for lk, (n, v) in self.files.items():
            if lk.rsplit('/', 1)[0] == k:
                out.append((n.rsplit('/', 1)[1], len(v), 0x20))
        for lk, n in self.dirs.items():
            if lk and lk.rsplit('/', 1)[0] == k:
                out.append((n.rsplit('/', 1)[1], 0, 0x10))
        return sorted(out)

    def tree(self):
        """Snapshot for comparison in tests: {lower: bytes, or None for a folder}."""
        t = {k: v[1] for k, v in self.files.items()}
        t.update({k: None for k in self.dirs if k})
        return t


def admit(op, p):
    """Path admission on the device (per the loader spec and naming rules). -> None or the reason."""
    if not p.startswith('/') or len(p) >= 128 or any(ord(c) < 0x20 or ord(c) >= 0x80 or c in ':\\~' for c in p):
        return 'characters'
    if '//' in p or ISO in p.lower():
        return 'reflash or //'
    comps = p.split('/')[1:]
    if any(c in ('.', '..', '') or c[-1] in '. ' for c in comps):
        return 'component'
    top = comps[0].lower()
    if top in ('doom', 'decoders'):
        return None if op == 'delete' else 'delete only'
    if top != 'apps' or len(comps) < 2:
        return 'outside /apps/<NAME>'
    if not A.APP_RE.match(comps[1]):
        return 'app folder name'
    rest = comps[2:]
    if not rest:
        return None if op in ('mkdir', 'delete') else 'folder write'
    return None if all(A.comp_ok(c) for c in rest) else 'file name'


class FakeLoader(L.Link):
    def __init__(self, disk=None, battery=8, max_req=4096, drops=(), reconnect_fail=0, build=BUILD, applist=True):
        self.disk = disk or Disk()
        self.disk.mkdirs('/apps')
        self.batt, self.max_req, self.build = battery, max_req, build
        self.drops = list(drops)
        self.reconnect_fail = reconnect_fail      # int: reconnect fails this many times; None: always
        self.applist = applist
        self.n = 0
        self.down = False
        self.log = []                             # (no., command, status)
        self.writes = []                          # executed writes: (operation, path), what changed on the disk
        self.started = None                       # accepted APP_START payload
        self.refused = []                         # refused by admission: (operation, path)

    # ---- link
    def reconnect(self, wait_s=30.0):
        if self.reconnect_fail is None:
            raise L.LinkLost('no link')
        if self.reconnect_fail:
            self.reconnect_fail -= 1
            raise L.LinkLost('no response after the link drop')
        self.down = False

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        self.n += 1
        drop = next((w for k, w in self.drops if k == self.n), None)
        if drop == 'before':
            self.down = True
            self.log.append((self.n, cmd, 'drop-before'))
            raise L.LinkLost('drop before execution')
        try:
            out = self._exec(cmd, payload)
        except L.DeviceError as e:
            self.log.append((self.n, cmd, e.status))
            if drop == 'after':                      # the refusal response is lost together with the link
                self.down = True
                raise L.LinkLost('drop after execution (response lost)') from None
            raise
        self.log.append((self.n, cmd, 0))
        if drop == 'after':
            self.down = True
            raise L.LinkLost('drop after execution')
        return out

    @staticmethod
    def _path(b, at=0):
        e = b.find(b'\0', at)
        if e < 0:
            raise L.DeviceError(0, L.E_BAD_ARG, 'path without terminator')
        return b[at:e].decode('latin-1'), e + 1

    def _gate(self, cmd, op, p):
        why = admit(op, p)
        if why:
            self.refused.append((op, p))
            raise L.DeviceError(cmd, L.E_RANGE, 'path not admitted: ' + why)
        if self.batt < 4:
            raise L.DeviceError(cmd, L.E_RANGE, 'battery below 40 %', 4)

    # ---- APP_LIST with app folder states
    def app_items(self):
        D = self.disk
        items = [AL.Item('Standard', '', 0, flags=1)]
        for n, size, at in D.listdir('/apps') or []:
            path = '/apps/' + n
            if not at & 0x10:
                items.append(AL.Item(n, path, A.NOT_APP))
                continue
            st, why, inf, icon = A.classify(lambda q: D.data(q), D.isdir, path)
            if st in (A.NOT_APP, A.NOT_FINISHED) or inf is None:
                items.append(AL.Item(n, path, st, why))
            else:
                items.append(AL.Item(inf.name, path, st, why, icon, inf.text, inf.version, sorted(inf.designs),
                                     inf.design_default or '', AL.F_STOCK_PATCH if inf.kind == A.STOCK_PATCH else 0))
        return items

    # ---- commands
    def _exec(self, cmd, p):
        D = self.disk
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HIII', o, 2, self.max_req, 65536, 1 << 18, VERSION)
            o[16:32] = self.build.encode('latin-1')[:16].ljust(16, b'\0')
            return bytes(o)
        if cmd == L.BATTERY:
            return struct.pack('<BBHI', self.batt, 1, 3700, self.n)
        if cmd == AL.APP_LIST:
            if not self.applist:
                raise L.DeviceError(cmd, 3, 'unknown command')
            return AL.pack(self.app_items(), 0)
        if cmd == 0x0511:                           # APP_START: exactly `\0` (Standard), `folder\0` or `folder\0kind\0` (L3-A, item 5)
            parts = p.split(b'\0')
            ok = (p == b'\0') or (len(parts) == 2 and parts[0] and parts[1] == b'') or (
                len(parts) == 3 and parts[0] and parts[1] and parts[2] == b'')
            if not ok:
                raise L.DeviceError(cmd, L.E_BAD_ARG, 'APP_START payload malformed')
            if p != b'\0':
                it = next((i for i in self.app_items() if i.folder == parts[0].decode('latin-1')), None)
                if it is None or it.state not in (A.WHOLE, A.DESIGN_MISSING):
                    raise L.DeviceError(cmd, L.E_STATE, 'no such whole app')
                if len(parts) == 3 and parts[1].decode('latin-1') not in it.designs:
                    raise L.DeviceError(cmd, L.E_BAD_ARG, 'no such design kind')
            self.started = p
            return b''
        if cmd == L.FILE_LIST:
            path, _ = self._path(p)
            r = D.listdir(path)
            if r is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such directory')
            return struct.pack('<H', len(r)) + b''.join(
                struct.pack('<IBB', sz, at, len(n.encode('latin-1'))) + n.encode('latin-1') for n, sz, at in r)
        if cmd == L.FILE_CRC:
            path, _ = self._path(p)
            d = D.data(path)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            return struct.pack('<II', len(d), L.crc32(d))
        if cmd == L.FILE_READ:
            off, n = struct.unpack_from('<II', p)
            path, _ = self._path(p, 8)
            d = D.data(path)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            return d[off:off + n]
        if cmd == L.FILE_WRITE:
            off, fl = struct.unpack_from('<IB', p)
            path, e = self._path(p, 5)
            self._gate(cmd, 'write', path)
            if not D.write(path, off, p[e:], bool(fl & 1)):
                raise L.DeviceError(cmd, L.E_STATE, 'write failed')
            self.writes.append(('write', path))
            return b''
        if cmd == L.FILE_DELETE:
            path, _ = self._path(p)
            self._gate(cmd, 'delete', path)
            if not D.delete(path):
                raise L.DeviceError(cmd, L.E_STATE, 'no file or folder not empty')
            self.writes.append(('delete', path))
            return b''
        if cmd == L.MKDIR:
            path, _ = self._path(p)
            self._gate(cmd, 'mkdir', path)
            if D.isdir(path):
                return b''                          # an existing folder is not an error (as in ldr_files.c)
            if not D.mkdir(path):
                raise L.DeviceError(cmd, L.E_STATE, 'no parent folder')
            self.writes.append(('mkdir', path))
            return b''
        if cmd == L.FILE_RENAME:
            a, e = self._path(p)
            b, _ = self._path(p, e)
            self._gate(cmd, 'delete', a)
            self._gate(cmd, 'write', b)
            d = D.data(a)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            if not D.write(b, 0, d, True):
                raise L.DeviceError(cmd, L.E_STATE, 'copy failed')
            D.delete(a)
            self.writes.append(('rename', a + ' -> ' + b))
            return b''
        raise L.DeviceError(cmd, 3, 'unknown command')
