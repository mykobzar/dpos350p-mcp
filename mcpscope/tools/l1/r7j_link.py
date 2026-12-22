"""L1-V: link to the REAL code of the current loader r7j — `patch/plugin/files.c` as is, over FatFs and a disk image
(model L0-B, `mcpscope/tools/l0/`). GET_INFO and BATTERY are stubs (they are not in files.c, they live in launcher.c): GET_INFO
repeats the layout of `launcher.c:457-466`, BATTERY returns the given level. REBOOT on the model: power-on over the current
disk snapshot (emulator of the initial stage from the .iso); the link exists after it if the loader started."""
import os
import struct
import sys

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1.manifest import R7J_BUILD, R7J_VERSION, ROOT

L0 = os.path.join(ROOT, 'mcpscope', 'tools', 'l0')
if L0 not in sys.path:
    sys.path.insert(0, L0)
import fsmodel as F  # noqa: E402
import stage0 as S0  # noqa: E402

MAX_REQ_R7J = 4096                    # patch/plugin/launcher.c:14
MAX_RESP_R7J = 65536                  # patch/plugin/proto.h:14


class R7jLink(L.Link):
    def __init__(self, disk, known=None, battery=8, fresh=True, battery_seq=None):
        self.disk = disk
        self.known = known or {}           # {name: image} to identify what the stage started after REBOOT
        self.batt, self.fresh = battery, fresh
        self.battery_seq = list(battery_seq or [])      # levels for successive BATTERY replies, then battery
        self.down = False
        self.outcome = None
        self.writes = []                   # (code, status, path, payload) — commands that change the disk
        self.cmds = []                     # (code, path or '', status) — for comparison with model L0-B

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HIII', o, 2, MAX_REQ_R7J, MAX_RESP_R7J, 0x20007, R7J_VERSION)
            o[16:32] = (b'new-loader-stub' if self.outcome == 'new' else R7J_BUILD.encode()).ljust(16, b'\0')
            return bytes(o)
        if cmd == L.BATTERY:
            return struct.pack('<BBHI', self.battery_seq.pop(0) if self.battery_seq else self.batt, 1 if self.fresh else 0, 3700, 0)
        if cmd in (L.FILE_LIST, L.FILE_READ, L.FILE_WRITE, L.FILE_DELETE, L.MKDIR, L.FILE_CRC, L.FILE_RENAME, L.REBOOT):
            st, out, text = self.disk.cmd(cmd, payload)
            self.cmds.append((cmd, st))
            if cmd in (L.FILE_DELETE, L.MKDIR, L.FILE_WRITE, L.FILE_RENAME):
                self.writes.append((cmd, st, payload[5 if cmd == L.FILE_WRITE else 0:].split(b'\0')[0].decode('latin-1'), bytes(payload)))
            if st != 0:
                raise L.DeviceError(cmd, st, text)
            if cmd == L.REBOOT:
                self.disk.mount()
                self.outcome, _ = S0.boot(self.disk, self.known)
                self.down = True
            return out
        raise L.DeviceError(cmd, 3, 'unknown command')

    def reconnect(self, wait_s=30.0):
        if self.outcome is None:
            self.down = False
            return
        if self.outcome == S0.STOCK or self.outcome == S0.BAD:
            raise L.LinkLost('after reboot the loader does not respond: stage -> %s' % self.outcome)
        self.down = False
        self.outcome_seen = self.outcome
