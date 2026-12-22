"""L0-B: the initial stage (the real code from the patched .iso, tools/plugin_emu.Stage0Emu) over a disk snapshot.

Difference from Stage0Emu: f_open/f_read/f_close come not from a dictionary of files but from FatFs R0.13c over the disk image in memory (fsmodel.Disk) —
that is, the stage sees exactly what FatFs would read from the snapshot. A jump into code at loader addresses (0x43100000…) is intercepted:
it is recorded which image lies in memory at the moment of the jump (known by name or "INVALID"), and control is immediately
returned to the stage with r0 = 0 (like an init refusal — the stage stays in the stock firmware), so that the emulation goes on.
"""
import os
import struct
import sys

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import mkplugin  # noqa: E402
from plugin_emu import DRAM, EXE_LEN, EXE_OFF, PATCHED_ISO, Stage0Emu  # noqa: E402

PLUGIN_LO, PLUGIN_HI = 0x43100000, 0x43900000      # mkplugin.LOAD … LOAD + MAX_SIZE
CAVE = (0x40093f00, 0x40094ee0)                     # variables and code of the stage (test_stage0_emu.py:26)
STRIP = (0x41bfbf68 + 45 * 0x7fc, 0x41bfbf68 + 48 * 0x7fc)   # load progress strip (test_stage0_emu.py:24, 98-100)
STOCK = 'stock'
BAD = 'INVALID'
FRAMES = 64                                         # the file is opened on frame 60 (test_stage0_emu.py:89-96); +4 frames — polling


class DiskStage0(Stage0Emu):
    def __init__(self, disk, known, iso=PATCHED_ISO):
        """known: {name: file bytes} — images considered "own" (old, new, small stage)."""
        self.disk, self.known, self.entered = disk, known, None
        super().__init__(files={}, iso=iso)
        self._exe = open(iso, 'rb').read()[EXE_OFF:EXE_OFF + EXE_LEN]
        self.uc.hook_add(UC_HOOK_CODE, self._on_plugin, begin=PLUGIN_LO, end=PLUGIN_HI - 1)

    def reset(self, known):
        """Return the emulator to the "just powered on" state: the stage writes only into CAVE, the loader area and the strip
        (checked by test_stage0_emu.py:95-100, 103-104) — these are restored; the call log is cleared."""
        exe = self._exe
        self.uc.mem_write(CAVE[0], exe[CAVE[0] - DRAM:CAVE[1] - DRAM])
        self.uc.mem_write(mkplugin.LOAD, b'\xa5' * 0x00100000)
        self.uc.mem_write(STRIP[0], bytes(STRIP[1] - STRIP[0]))
        self.known, self.entered, self.log, self.writes, self.frames, self.open_file = known, None, [], [], 0, None

    def _f_open(self):
        path, mode = self._cstr(self._reg(UC_ARM_REG_R1)), self._reg(UC_ARM_REG_R2)
        r = self.disk.s0_open(path, mode)
        self._ret(r, ('f_open', path, mode, r))

    def _f_read(self):
        buf, btr, br = (self._reg(r) for r in (UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3))
        r, data = self.disk.s0_read(btr)
        if data:
            self.uc.mem_write(buf, data)
        self.uc.mem_write(br, struct.pack('<I', len(data)))
        self._ret(r, ('f_read', btr, r, len(data)))

    def _f_close(self):
        self._ret(self.disk.s0_close(), ('f_close',))

    def _on_plugin(self, uc, addr, size, user):
        if self.entered is None:
            self.entered = (addr, self.identify(addr))
        uc.reg_write(UC_ARM_REG_R0, 0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def identify(self, addr):
        for name, f in self.known.items():
            h = dict(zip(mkplugin.FIELDS, mkplugin.HDR.unpack_from(f)))
            payload = f[32:32 + h['size']]
            if addr == mkplugin.LOAD + h['entry'] and self.read(mkplugin.LOAD, len(payload)) == payload:
                return name
        return BAD


_emu = {}


def boot(disk, known, touch=False, iso=PATCHED_ISO, fresh=False):
    """Power-on over the current disk snapshot (the disk is already mounted). -> (outcome, FatFs call log).
    Outcome: name of the known image control went into, STOCK or BAD. fresh — a new emulator (otherwise — reset of the previous one)."""
    if fresh or iso not in _emu:
        e = DiskStage0(disk, known, iso)
        if not fresh:
            _emu[iso] = e
    else:
        e = _emu[iso]
        e.disk = disk
        e.reset(known)
    for i in range(1, FRAMES + 1):
        e.frame(touch_event=1 if touch and i == 10 else 0)
    if len(e.calls('ui_dispatch')) != FRAMES:
        raise AssertionError('the stage skipped ui_dispatch')
    stray = [a for a, _ in e.writes if not (CAVE[0] <= a < CAVE[1] or PLUGIN_LO <= a < PLUGIN_HI or STRIP[0] <= a < STRIP[1])]
    if stray:
        raise AssertionError('the stage wrote outside its areas: %#x' % stray[0])
    return (e.entered[1] if e.entered else STOCK), [x for x in e.log if x[0] != 'ui_dispatch']
