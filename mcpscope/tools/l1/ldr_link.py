"""L1-V, part 2: link to the REAL code of the new loader L1-A (branch `mcpscope/L1-a`, `mcpscope/loader/`) on the L0-B disk model.

The real `ldr_files.c` and `ldr_upd.c` are executed (via `LdrDisk` from `mcpscope/loader/host/ldrmodel.py`, L1-A files are only read).
Only what the L1-A model lacks is stubbed here: GET_INFO and BATTERY (in the model they answer "OK with no data") and the person at the screen:
`Operator` holds a finger on the "update" (or "cancel") button over menu ticks of `LdrDisk.tick`, like `tests/conftest.py` of L1-A.
Time is nominal (ms); `sleep()` advances it in 16 ms ticks.
"""
import os
import struct
import sys

from mcpscope.tools.l1 import link as L

# L1-A: by default — an export of commit 448ec25 (build 27effe53): `git -C ~/dpos-data/scratch/mcpscope/L1/a archive 448ec25 mcpscope patch tools | tar -x -C DIR`
L1A = os.environ.get('L1A_ROOT') or os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/L1/c-l1a-448ec25')
_HOST = os.path.join(L1A, 'mcpscope', 'loader', 'host')
HAVE_L1A = os.path.isfile(os.path.join(_HOST, 'ldrmodel.py'))
if HAVE_L1A and _HOST not in sys.path:
    sys.path.insert(0, _HOST)
if HAVE_L1A:
    import ldrmodel as LM  # noqa: E402

FRAME_MS = 16
VERSION, BUILD = 0x02000000, 'mcpscope-ldr1'     # L1-A layout: GET_INFO +12, +16
CAP_LOADER_UPDATE = 1 << 18


class Operator:
    """action: 'confirm' — delay_s after the question appears, holds "update" for hold_s; 'cancel' — touches "cancel" after delay_s;
    'none' — stays silent."""

    def __init__(self, action='confirm', delay_s=1.2, hold_s=2.1):
        self.action, self.delay, self.hold = action, delay_s, hold_s


class LdrLink(L.Link):
    def __init__(self, disk, operator=None, battery=8, known=None, drops=(), build_str=BUILD, version=VERSION, batt_at_ask=None):
        self.disk, self.op, self.known = disk, operator or Operator(), known or {}
        self.batt, self.build, self.version = battery, build_str, version
        self.batt_at_ask = batt_at_ask               # battery level the device "drops" to when the question appears on the screen
        self.t = 1000
        self.drops = list(drops)
        self.n = 0
        self.down = False
        self.outcome = None
        self.shown_at = None
        self.cmds = []
        self.confirmed = 0
        disk.reset()
        disk.set_batt(battery)
        disk.set_self(version, build_str)
        disk.set_now(self.t)

    # ---- time and finger
    def now_s(self):
        return self.t / 1000.0

    def sleep(self, dt):
        end = self.t + int(dt * 1000)
        while self.t < end:
            self._frame()
        self.disk.set_now(self.t)

    def _frame(self):
        self.t += FRAME_MS
        if self.disk.phase() == 1 and self.shown_at is None:
            self.shown_at = self.t
            if self.batt_at_ask is not None:
                self.disk.set_batt(self.batt_at_ask)
        if self.disk.phase() != 1:
            self.shown_at = None if self.disk.stat()['state'] != 1 else self.shown_at
        down, xy = 0, (0, 0)
        if self.shown_at is not None and self.op.action != 'none':
            dt = (self.t - self.shown_at) / 1000.0
            if self.op.action == 'cancel' and self.op.delay <= dt < self.op.delay + 0.1:
                down, xy = 1, LM.NO_XY
            elif self.op.action == 'confirm' and self.op.delay <= dt < self.op.delay + self.op.hold:
                down, xy = 1, LM.OK_XY
        r = self.disk.tick(self.t, down, xy)
        if r:
            self.confirmed += 1
            self.t += FRAME_MS
            self.disk.tick(self.t, down, xy)           # replacement tick (on the device — the next menu frame)

    # ---- link
    def reconnect(self, wait_s=30.0):
        if self.outcome is not None:
            import stage0 as S0
            if self.outcome == S0.STOCK or self.outcome == S0.BAD:
                raise L.LinkLost('after reboot the loader does not respond: stage -> %s' % self.outcome)
        self.down = False

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        self.n += 1
        drop = next((w for k, w in self.drops if k == self.n), None)
        if drop == 'before':
            self.down = True
            raise L.LinkLost('link dropped before execution')
        self.disk.set_now(self.t)
        out = self._exec(cmd, payload)
        if drop == 'after':
            self.down = True
            raise L.LinkLost('link dropped after execution')
        return out

    def _exec(self, cmd, payload):
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HIII', o, 2, 4096, 65536, 0x20007 | CAP_LOADER_UPDATE, self.version)
            o[16:32] = self.build.encode().ljust(16, b'\0')
            return bytes(o)
        if cmd == L.BATTERY:
            return struct.pack('<BBHI', self.batt, 1, 3700, 0)
        st, out, text, detail = self.disk.ucmd(cmd, payload)
        self.cmds.append((cmd, st, detail))
        if st != 0:
            raise L.DeviceError(cmd, st, text, detail)
        if cmd == L.REBOOT:
            import stage0 as S0
            self.disk.mount()
            self.outcome, _ = S0.boot(self.disk, self.known)
            self.down = True
        return out
