"""L1-V: fake loader for the PC — answers per the loader spec and goes through its update states ("PC without the device").

This is NOT the L1-A loader code and not a check of it: it is a model of what the PC sees, written independently from the spec text.
What it has: GET_INFO, BATTERY, FILE_LIST/READ/WRITE/CRC/DELETE/RENAME/MKDIR (a subset of the path admission rules: `/apps/...`,
`/DPOSMCP.BIN.new`; loader files are refused, M-1), REBOOT, LOADER_UPDATE, LOADER_UPDATE_STAT with the spec states,
conditions Cond-1...Cond-5 (battery >= 40 %, not busy, file valid), refusal "too early" (60 s after a refusal/silence),
ban on writing `.new` while the question is on the screen (update step 5). The "operator" is a scenario (confirmed with a hold, cancel, silence),
time is the nominal clock Clock (the installer "sleeps" on it too), link drops and "copy mismatch" are faults set in advance.

Storage: an in-memory dict (MemStorage) or the L0-B disk model (DiskStorage, the place for the L1-A replacement code:
parameter replace_fn)."""
import os
import struct
import sys

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import loader_proto as LP
from mcpscope.tools.l1.manifest import LOADER, LOADER_NEW, ROOT

sys.path.insert(0, os.path.join(ROOT, 'tools'))
import mkplugin  # noqa: E402

DESC_MAGIC = b'DAXL'            # STUB image descriptor for tests (the descriptor layout is not approved in the loader spec)
ASK_SECONDS = 60                # loader spec
HOLD_SECONDS = 2.0              # loader spec: hold "update" for 2 s
FIRST_IGNORED = 1.0             # loader spec: touches during the first second are not accepted
RETRY_AFTER = 60                # loader spec: after a refusal a new question no sooner than 60 s later
REPLACE_SECONDS = 2.0           # nominal duration of step 6


def make_image(version, size=4096, seed=1):
    """An image valid by the v1 header with a stub descriptor (16-byte version) — for installer tests."""
    import random
    head = DESC_MAGIC + version.encode('latin-1')[:16].ljust(16, b'\0')
    body = head + random.Random(seed).randbytes(max(size - 32 - len(head), 4) & ~3)
    return mkplugin.pack(body, entry=0)


def image_version(data):
    if len(data) >= 32 + 20 and data[32:36] == DESC_MAGIC:
        return data[36:52].rstrip(b'\0').decode('latin-1')
    return None


class Clock:
    def __init__(self, t=0.0):
        self.t = t

    def sleep(self, dt):
        self.t += dt

    def __call__(self):
        return self.t


# ---------------------------------------------------------------- storages
class MemStorage:
    def __init__(self, files=None):
        self.files = dict(files or {})
        self.dirs = {'/apps', '/fpga', '/cal'}

    def exists(self, p):
        return p in self.files

    def data(self, p):
        return self.files.get(p)

    def write(self, p, off, data, fresh):
        cur = b'' if fresh or p not in self.files else self.files[p]
        if off > len(cur):
            return False
        self.files[p] = cur[:off] + data + cur[off + len(data):]
        return True

    def delete(self, p):
        return self.files.pop(p, None) is not None

    def listdir(self, d):
        d = d.rstrip('/') + '/'
        out, seen = [], set()
        for p, v in self.files.items():
            if p.lower().startswith(d.lower()):
                rest = p[len(d):]
                if '/' in rest:
                    n = rest.split('/')[0]
                    if n not in seen:
                        seen.add(n)
                        out.append((n, 0, 0x10))
                else:
                    out.append((rest, len(v), 0x20))
        return out if (out or d.rstrip('/') in self.dirs) else None

    def replace(self, tmp, dst, corrupt=None):
        """Steps 6-7: copy tmp over dst, then delete tmp. corrupt: None — as intended; 'keep-old' — dst stays the old one,
        tmp intact; 'broken' — dst corrupted (truncated), tmp intact."""
        src = self.files[tmp]
        if corrupt == 'keep-old':
            return False
        if corrupt == 'broken':
            self.files[dst] = src[:len(src) // 2]
            return False
        self.files[dst] = src
        del self.files[tmp]
        return True


class DiskStorage:
    """Storage on top of the L0-B disk model (fsmodel.Disk, FatFs R0.13c). Writing is like FILE_WRITE (FatFs, no path check:
    the fake loader checks the path). Replacement — replace_fn(disk, tmp, dst) -> bool; by default copy_checked from files.c r7j
    (STAND-IN: this is what the current loader does; the L1-A replacement code can be plugged in here)."""

    def __init__(self, disk, replace_fn=None):
        self.disk = disk
        self.replace_fn = replace_fn

    def exists(self, p):
        return self.disk.get(p)[0] == 0

    def data(self, p):
        r, d, size = self.disk.get(p)
        return d if r == 0 and len(d) == size else None

    def write(self, p, off, data, fresh):
        return self.disk.model_write_chunk(p, off, fresh, data) == 0

    def delete(self, p):
        return self.disk.unlink(p) == 0

    def listdir(self, d):
        r = self.disk.listdir(d)
        if r is None:
            return None
        out = []
        for is_dir, n in r:
            out.append((n, 0 if is_dir else len(self.data(d.rstrip('/') + '/' + n) or b''), 0x10 if is_dir else 0x20))
        return out

    def replace(self, tmp, dst, corrupt=None):
        if corrupt:
            return False
        if self.replace_fn:
            return bool(self.replace_fn(self.disk, tmp, dst))
        if not (self.disk.valid_program(tmp, 0) and self.disk.copy_checked(tmp, dst) and self.disk.valid_program(dst, 0)):
            return False
        return self.disk.unlink(tmp) == 0


# ---------------------------------------------------------------- operator
class Operator:
    """What the person at the device does. action: 'confirm' — after delay s touches "update" and holds for hold s;
    'cancel' — after delay presses "cancel"; 'none' — stays silent; 'short' — touches "update" for hold_s < 2 s and walks away."""

    def __init__(self, action='confirm', delay=5.0, hold=HOLD_SECONDS):
        self.action, self.delay, self.hold = action, delay, hold


# ---------------------------------------------------------------- loader
class FakeLoader(L.Link):
    def __init__(self, storage=None, clock=None, operator=None, version='1.0.0-old', battery=8, max_req=4096,
                 drops=(), replace_fault=None, lie_done=False, reconnect_fail=0, battery_fresh=True, battery_seq=None):
        self.st = storage or MemStorage()
        self.clock = clock or Clock()
        self.op = operator or Operator()
        self.version = version
        self.batt = battery
        self.battery_seq = list(battery_seq or [])
        self.battery_fresh = battery_fresh
        self.max_req = max_req
        self.drops = list(drops)             # [(request number from 1, 'before'|'after')]
        self.replace_fault = replace_fault   # None | 'keep-old' | 'broken'
        self.lie_done = lie_done
        self.reconnect_fail = reconnect_fail
        self.n = 0
        self.log = []                        # (number, code, status)
        self.state = LP.NONE
        self.t_ask = self.t_replace = self.t_declined = None
        self.shown = None
        self.flags = 0
        self.rebooted = False
        self.reboots = 0
        self.down = False
        self.writes_during_ask = 0
        self._old = None

    # ---- link
    def reconnect(self, wait_s=30.0):
        if self.reconnect_fail:
            self.reconnect_fail -= 1
            raise L.LinkLost('no reply after the link drop')
        self.down = False

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        self.n += 1
        self._tick()
        drop = next((w for k, w in self.drops if k == self.n), None)
        if drop == 'before':
            self.down = True
            self.log.append((self.n, cmd, 'drop-before'))
            raise L.LinkLost('link dropped before execution')
        try:
            out = self._exec(cmd, payload)
        except L.DeviceError as e:
            self.log.append((self.n, cmd, e.status))
            raise
        self.log.append((self.n, cmd, 0))
        if drop == 'after':
            self.down = True
            raise L.LinkLost('link dropped after execution')
        return out

    # ---- time and operator
    def _tick(self):
        now = self.clock()
        if self.state == LP.WAITING:
            t0, op = self.t_ask, self.op
            if op.action == 'confirm' and now >= t0 + op.delay + op.hold and op.hold >= HOLD_SECONDS:
                self.state, self.t_replace = LP.REPLACING, now
            elif op.action == 'cancel' and now >= t0 + op.delay:
                self.state, self.t_declined = LP.DECLINED, now
            elif now >= t0 + ASK_SECONDS:
                self.state, self.t_declined = LP.TIMEOUT, now
        if self.state == LP.REPLACING and now >= self.t_replace + REPLACE_SECONDS:
            self._replace()

    def _replace(self):
        ok = self.st.replace(LOADER_NEW, LOADER, self.replace_fault)
        d, t = self.st.data(LOADER), self.st.data(LOADER_NEW)
        if ok and not self.lie_done:
            self.state = LP.DONE
            self.flags = 0
            return
        if ok and self.lie_done:                 # claims "replaced and verified" but the file is wrong (installer check)
            self.st.files[LOADER] = (d or b'')[:-4] + b'\0\0\0\0'
            self.state = LP.DONE
            return
        old = self._old
        self.state = LP.FAILED_COPY
        self.flags = ((LP.F_DST_OLD if d == old else 0) | (LP.F_DST_NEW if (t is not None and d == t) else 0) |
                      (LP.F_TMP_OK if t is not None and mkplugin.check(t) == [] else 0))

    # ---- path admission (a subset of the spec rules)
    @staticmethod
    def _bad_chars(p):
        return (not p.startswith('/') or any(ord(c) < 0x20 or ord(c) >= 0x80 or c in ':\\~' for c in p) or '//' in p or
                '/../' in p + '/' or '/./' in p + '/' or '.iso' in p.lower() or p.endswith(('.', ' ')))

    def _write_ok(self, p):
        if self._bad_chars(p):
            return False
        if p.lower() == LOADER_NEW.lower():
            return True
        return p.lower().startswith('/apps/') and len(p) > 6

    def _is_loader(self, p):
        return p.lower() in (LOADER.lower(), LOADER_NEW.lower())

    def _path(self, b, at=0):
        e = b.find(b'\0', at)
        if e < 0:
            raise L.DeviceError(0, L.E_BAD_ARG, 'path without terminator')
        return b[at:e].decode('latin-1'), e + 1

    def _busy_for_write(self, p):
        if self.state in (LP.WAITING, LP.REPLACING) and self._is_loader(p):
            self.writes_during_ask += 1
            raise L.DeviceError(0, L.E_BUSY, 'loader update in progress')

    # ---- commands
    def _exec(self, cmd, p):
        S = self.st
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HIII', o, 2, self.max_req, 65536, 0x20007, 0x02000000)
            o[16:32] = self.version.encode('latin-1')[:16].ljust(16, b'\0')
            return bytes(o)
        if cmd == L.BATTERY:
            lv = self.battery_seq.pop(0) if self.battery_seq else self.batt
            return struct.pack('<BBHI', lv, 1 if self.battery_fresh else 0, 3700, self.n)
        if cmd == L.FILE_LIST:
            path, _ = self._path(p)
            r = S.listdir(path)
            if r is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such directory')
            return struct.pack('<H', len(r)) + b''.join(
                struct.pack('<IBB', sz, at, len(n.encode('latin-1'))) + n.encode('latin-1') for n, sz, at in r)
        if cmd == L.FILE_CRC:
            path, _ = self._path(p)
            d = S.data(path)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            return struct.pack('<II', len(d), L.crc32(d))
        if cmd == L.FILE_READ:
            off, n = struct.unpack_from('<II', p)
            path, _ = self._path(p, 8)
            d = S.data(path)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            return d[off:off + n]
        if cmd == L.FILE_WRITE:
            off, fl = struct.unpack_from('<IB', p)
            path, e = self._path(p, 5)
            if not self._write_ok(path):
                raise L.DeviceError(cmd, L.E_RANGE, 'path not allowed')
            self._busy_for_write(path)
            if not S.write(path, off, p[e:], bool(fl & 1)):
                raise L.DeviceError(cmd, L.E_STATE, 'write failed')
            return b''
        if cmd == L.FILE_DELETE:
            path, _ = self._path(p)
            if not self._write_ok(path):
                raise L.DeviceError(cmd, L.E_RANGE, 'path not allowed')
            self._busy_for_write(path)
            if not S.delete(path):
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            return b''
        if cmd == L.MKDIR:
            path, _ = self._path(p)
            if not self._write_ok(path + '/x') or self._is_loader(path):
                raise L.DeviceError(cmd, L.E_RANGE, 'path not allowed')
            return b''
        if cmd == L.FILE_RENAME:
            a, e = self._path(p)
            b, _ = self._path(p, e)
            if not (self._write_ok(a) and self._write_ok(b)) or self._is_loader(a) or self._is_loader(b):
                raise L.DeviceError(cmd, L.E_RANGE, 'path not allowed (M-1)')
            d = S.data(a)
            if d is None:
                raise L.DeviceError(cmd, L.E_STATE, 'no such file')
            S.write(b, 0, d, True)
            S.delete(a)
            return b''
        if cmd == L.REBOOT:
            # like the L1-A code f11b2c8 (ldr_files.c:628-636): REBOOT is always accepted, including while the question is on the screen and during
            # the replacement (review P1-2: the fake is not stricter than the real one). The reset comes before the replacement tick: the question is removed, the file is untouched.
            self.reboots += 1
            self.rebooted = True
            self.version = image_version(S.data(LOADER) or b'') or 'unknown'   # after the restart, whatever is on the disk runs
            self.state = LP.NONE
            self.down = True                   # the device restarts: the link is gone until reconnect
            return b''
        if cmd == L.USB_MODE:                  # also accepted during the question and the replacement (ldr_files.c:628-636)
            return b'\x00'
        if cmd == L.LOADER_UPDATE:
            return self._update(p)
        if cmd == L.LOADER_UPDATE_STAT:
            return self._stat()
        raise L.DeviceError(cmd, 3, 'unknown command')

    def _stat(self):
        left = 0
        if self.state == LP.WAITING:
            left = max(0, int(self.t_ask + ASK_SECONDS - self.clock() + 0.999))
        n, c = self._dst_now()
        sh = self.shown or (0, 0, '')
        return LP.pack_stat(self.state, left, self.flags, sh[0], sh[1], 0x02000001 if self.shown else 0, sh[2],
                            1 if self._old is not None else 0, len(self._old or b''), L.crc32(self._old or b''),
                            phase=1 if self.state == LP.WAITING else 0, self_version=0x02000000, self_build='fake')

    def _dst_now(self):
        d = self.st.data(LOADER)
        return (len(d), L.crc32(d)) if d is not None else (0, 0)

    def _update(self, p):
        S = self.st
        D = L.DeviceError
        if self.state in (LP.WAITING, LP.REPLACING):
            raise D(L.LOADER_UPDATE, L.E_BUSY, 'request already in progress', 2)
        if self.batt < 4:                                              # Cond-3
            raise D(L.LOADER_UPDATE, L.E_RANGE, 'battery below 40 %', 4)
        if self.t_declined is not None and self.clock() < self.t_declined + RETRY_AFTER:
            raise D(L.LOADER_UPDATE, L.E_STATE, 'new question no sooner than 60 s later', 3)
        t = S.data(LOADER_NEW)
        if t is None:
            raise D(L.LOADER_UPDATE, L.E_STATE, 'no temporary file', 6)
        if mkplugin.check(t) or len(t) < 52 or (len(t) > 32 and (struct.unpack_from('<I', t, 16)[0] & 1)):
            raise D(L.LOADER_UPDATE, L.E_BAD_ARG, 'file invalid', 7)   # step 4: the same checks as the initial stage
        self._old = S.data(LOADER)
        self.state, self.t_ask, self.flags = LP.WAITING, self.clock(), 0
        self.shown = (len(t), L.crc32(t), image_version(t) or 'unknown')
        return self._stat()
