"""L0-A: check of the initial stage (stage 0 in the stock firmware) on invalid loader files — by emulation.

The basis is the real code of the stage from the `.iso` image (class Stage0Emu from `tools/plugin_emu.py`, by import only).
Added here is what it lacks and what is needed for a check "in substance" (per the loader spec, stage L0):

* which code blocks were executed (control does not go into the loader area with an invalid file);
* where and how much the FatFs imitation (f_read) writes and which memory writes the stage code itself makes;
* whether the stage code reads the load area (on failure paths before the sum check — it must not);
* preservation of the registers that the stock firmware main loop expects unchanged (r4–r11, sp, processor mode);
* the course of further frames: ui_dispatch once per frame, no more files are opened, poll is not called.

Speed-up: one emulator for many cases. After 59 empty frames its state is captured (registers
context_save, stage variables, emulation stack, load area); each case starts by restoring
this snapshot and executes frame 60 (the load frame, loader.c:78-80) and the following ones. That the restore is exact
is checked by a test (comparison with a new emulator and a hash of the whole memory).

The expected outcome model `stage0_model()` — the rewritten conditions of `try_load()` (patch/loader/loader.c:39-71),
not `tools/mkplugin.check` (that one checks more than the stage, and for hdr_version 2 takes another branch).
"""
import hashlib
import os
import random
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))

from unicorn import UC_HOOK_BLOCK, UC_HOOK_CODE, UC_HOOK_MEM_READ  # noqa: E402
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,  # noqa: E402
                               UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8,
                               UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP)

import plugin_emu  # noqa: E402
from plugin_emu import (DCACHE_CLEAN, DRAM, DRAM_SIZE, F_CLOSE, F_OPEN, F_READ, FIL_BUF, HOOK_SITE,  # noqa: E402
                        STACK_LO, STACK_TOP, UI_DISPATCH, Stage0Emu)

PATH = '/DPOSMCP.BIN'                       # loader.c:7
MAGIC = 0x50434d44                          # loader.c:8
LOAD = 0x43100000                           # loader.c:9
PLUGIN_MAX = 0x00800000                     # loader.c:10
WAIT_FRAMES = 60                            # loader.c:12
HDR = struct.Struct('<8I')                  # loader.c:14-23
HDR_FIELDS = ('magic', 'hdr_version', 'load_addr', 'size', 'entry', 'sum', 'fw_tag', 'flags')
CAVE = (0x40093f00, 0x40094ee0)             # host/tests/test_stage0_emu.py:23 (stage location in the image)
# stage variables in .data (patch/build/loader.lst: 4009409c -> 0x400940d8; str [r4], [r4,#4], [r4,#8])
VAR_DONE, VAR_FRAMES, VAR_POLL = 0x400940d8, 0x400940dc, 0x400940e0
# body of the sum loop (patch/build/loader.lst: 40094010..4009402c) — excluded from block recording so as not to
# call Python on every word; the loop itself lies inside the stage (CAVE), its addresses are checked against the listing
SUM_LOOP = (0x40094010, 0x4009402c)
STUBS = {F_OPEN: 'f_open', F_READ: 'f_read', F_CLOSE: 'f_close', DCACHE_CLEAN: 'dcache_clean_all',
         UI_DISPATCH: 'ui_dispatch'}
CALLEE_SAVED = (UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
                UC_ARM_REG_R10, UC_ARM_REG_R11)
MARK = [0x1BAD0004 + 0x01010101 * i for i in range(8)]     # markers in r4–r11 before each frame
DEVICE_ISO = plugin_emu.PATCHED_ISO        # the image that is on the device
R7J = os.path.join(ROOT, 'patch', 'build', 'DPOSMCP-launcher8-r7j.BIN')
R7J_SHA256 = '7445f753e7764d0f8f8e44312f9a53d8836e438b56df489ddf3c3ec99f709037'   # known sum of r7j


def word_sum(b):
    return sum(struct.unpack('<%dI' % (len(b) // 4), b)) & 0xffffffff


def stage0_model(data):
    """Outcome of try_load() per the source (loader.c:39-71) -> ('run', entry) | ('reject', reason, payload_was_read).
    f_read(…, n) returns min(n, rest of file) bytes (FatFs without disk errors)."""
    if len(data) < 32:
        return ('reject', 'short_header', False)                 # loader.c:47-48: br != sizeof h
    magic, _ver, load, size, entry, s, _tag, _flags = HDR.unpack_from(data)
    if magic != MAGIC or load != LOAD or size == 0 or size > PLUGIN_MAX or size & 3 or entry >= size:
        return ('reject', 'header', False)                       # loader.c:49-51
    if len(data) - 32 < size:
        return ('reject', 'short_payload', False)                # loader.c:52-53: br != h.size
    if word_sum(data[32:32 + size]) != s:
        return ('reject', 'sum', True)                           # loader.c:54-57
    return ('run', entry)                                        # loader.c:67


def make_image(size, entry=None, seed=1, fill=None):
    """Synthetic loader of size size (payload): at entry — `mov r0,#0; bx lr`, the rest — pseudo-random
    (or byte fill). Header — as in mkplugin (hdr_version 1, fw_tag 2025-06-19)."""
    assert size >= 4 and size % 4 == 0
    entry = max(0, size - 8) if entry is None else entry
    payload = bytearray(random.Random(seed).randbytes(size)) if fill is None else bytearray([fill]) * size
    code = struct.pack('<2I', 0xe3a00000, 0xe12fff1e)              # mov r0,#0; bx lr
    payload[entry:entry + 8] = code[:size - entry]
    payload = bytes(payload)
    return HDR.pack(MAGIC, 1, LOAD, size, entry, word_sum(payload), 0x20250619, 0) + payload


class L0Emu(Stage0Emu):
    """Stage0Emu + observation (blocks, f_read writes, reads of the load area, registers) + snapshot after 59 frames.

    lazy_copy=True: f_read returns the number of bytes (br) but does not copy them into memory. Allowed only where the stage
    code does not read these bytes — this is checked by the load area read counter (load_reads) in each
    such case (see run_case(watch_load_reads=True))."""

    def __init__(self, iso=DEVICE_ISO, lazy_copy=False, snapshot=True, files=None, **kw):
        super().__init__(files or {}, iso=iso, **kw)
        self.lazy_copy = lazy_copy
        self.blocks = set()
        self.reads_into = []            # (buf, btr, br) of each f_read
        self.open_args = []             # (fil, mode) of each f_open
        self.load_reads = 0
        self.entry_hit = None           # address at which control entered the load area
        self.uc.hook_add(UC_HOOK_BLOCK, self._on_block, begin=0, end=SUM_LOOP[0] - 1)
        self.uc.hook_add(UC_HOOK_BLOCK, self._on_block, begin=SUM_LOOP[1] + 1, end=0xffffffff)
        # entry into the load area: any executed address there. Immediate return with r0 = 0 ("init refused"),
        # so as not to execute the real loader code (it works with the device hardware).
        self.uc.hook_add(UC_HOOK_CODE, self._on_load_exec, begin=LOAD, end=LOAD + PLUGIN_MAX - 1)
        self._read_hook = None
        self._dirty_load = 0
        if not snapshot:
            return
        for _ in range(WAIT_FRAMES - 1):
            self.frame()
        assert not self.log or all(e[0] == 'ui_dispatch' for e in self.log)
        self._snap_ctx = self.uc.context_save()
        self._snap_cave = self.read(CAVE[0], CAVE[1] - CAVE[0])
        self._snap_stack = self.read(STACK_LO, STACK_TOP - STACK_LO)
        self._snap_load = self.read(LOAD, PLUGIN_MAX)
        self._snap_frames = self.frames

    # ---- FatFs imitation: the same answers as in Stage0Emu, plus recording of the arguments ----
    def _f_open(self):
        self.open_args.append((self._reg(plugin_emu.UC_ARM_REG_R0), self._reg(plugin_emu.UC_ARM_REG_R2)))
        super()._f_open()

    def _f_read(self):
        fil, buf, btr, br = (self._reg(r) for r in (plugin_emu.UC_ARM_REG_R0, plugin_emu.UC_ARM_REG_R1,
                                                     plugin_emu.UC_ARM_REG_R2, plugin_emu.UC_ARM_REG_R3))
        assert fil == FIL_BUF and self.open_file is not None, 'f_read on a closed file'
        data, pos = self.open_file
        n = max(0, min(btr, len(data) - pos))
        if self.lazy_copy and buf == LOAD and n < btr and not (self.read_error or self.short_read):
            # truncated file: the bytes are not copied into memory (their reading by the stage code is caught by load_reads)
            self.uc.mem_write(br, struct.pack('<I', n))
            self.open_file[1] = pos + n
            self._ret(0, ('f_read', btr, 0))
        else:
            super()._f_read()
        self.reads_into.append((buf, btr, n))
        if buf == LOAD:
            self._dirty_load = max(self._dirty_load, n)

    def _on_block(self, uc, addr, size, user):
        self.blocks.add(addr)

    def _on_load_exec(self, uc, addr, size, user):
        if self.entry_hit is None:
            self.entry_hit = addr
        self.log.append(('load_exec', addr))
        uc.reg_write(UC_ARM_REG_R0, 0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def _on_load_read(self, uc, access, addr, size, value, user):
        self.load_reads += 1

    # ---- frame with a check of the main loop registers ----
    def frame(self, touch_event=0):
        for r, v in zip(CALLEE_SAVED, MARK):
            self.uc.reg_write(r, v)
        mode = self._reg(UC_ARM_REG_CPSR) & 0x1ff        # mode, Thumb, interrupt masks
        super().frame(touch_event)
        regs = [self._reg(r) for r in CALLEE_SAVED]
        if regs != MARK or self._reg(UC_ARM_REG_SP) != STACK_TOP or self._reg(UC_ARM_REG_CPSR) & 0x1ff != mode:
            raise AssertionError('frame %d: callee-saved r4-r11/sp/mode not preserved' % self.frames)

    # ---- case: restore the snapshot, put the file, frame 60 and on ----
    def restore(self):
        self.uc.context_restore(self._snap_ctx)
        self.uc.mem_write(CAVE[0], self._snap_cave)
        self.uc.mem_write(STACK_LO, self._snap_stack)
        if self._dirty_load:
            self.uc.mem_write(LOAD, self._snap_load[:self._dirty_load])
        self._dirty_load = 0
        self.frames = self._snap_frames
        self.log, self.writes, self.blocks, self.reads_into, self.open_args = [], [], set(), [], []
        self.open_file, self.load_reads, self.entry_hit = None, 0, None

    def run_case(self, files, frames_after=3, touch_at=(), watch_load_reads=False):
        """files: {path: bytes}. Frames 60 … 60+frames_after. Returns a dictionary of observations."""
        self.restore()
        self.files = files
        if watch_load_reads:
            self._read_hook = self.uc.hook_add(UC_HOOK_MEM_READ, self._on_load_read, begin=LOAD,
                                               end=LOAD + PLUGIN_MAX - 1)
        try:
            per_frame = []
            for i in range(WAIT_FRAMES, WAIT_FRAMES + 1 + frames_after):
                n0 = len(self.log)
                self.frame(touch_event=1 if i in touch_at else 0)
                per_frame.append([e[0] for e in self.log[n0:]])
        finally:
            if self._read_hook is not None:
                self.uc.hook_del(self._read_hook)
                self._read_hook = None
        return per_frame

    def vars(self):
        return tuple(struct.unpack('<I', self.read(a, 4))[0] for a in (VAR_DONE, VAR_FRAMES, VAR_POLL))

    def dram_hash(self):
        h = hashlib.sha256()
        for a in range(DRAM, DRAM + DRAM_SIZE, 0x400000):
            if not STACK_LO <= a < STACK_TOP:
                h.update(self.read(a, 0x400000))
        return h.hexdigest()


# ---- check of one case "in substance" ----
ALLOWED_BLOCKS = {HOOK_SITE} | set(STUBS)


def check_case(emu, data, per_frame, model=None):
    """-> list of violations (empty — everything as the loader spec requires for an invalid file / as for a valid one — for a valid one)."""
    model = model or stage0_model(data)
    bad = []
    load_frame = per_frame[0]
    fs = [x for x in load_frame if x != 'ui_dispatch']
    if load_frame.count('ui_dispatch') != 1:
        bad.append('frame 60: ui_dispatch %d times' % load_frame.count('ui_dispatch'))
    if emu.open_args != [(FIL_BUF, 1)]:                          # loader.c:45: one f_open, FA_READ
        bad.append('f_open %r' % emu.open_args)
    stray = {b for b in emu.blocks if not (b in ALLOWED_BLOCKS or CAVE[0] <= b < CAVE[1])}
    done, frames, poll = emu.vars()
    if model[0] == 'run':
        # blx to an odd address switches the processor to Thumb and goes to the address without the low bit (ARM ARM, BLX reg)
        entry = (LOAD + model[1]) & ~1
        exp = ['f_open', 'f_read', 'f_read', 'f_close', 'dcache_clean_all', 'load_exec']
        if fs != exp:
            bad.append('call order %r' % fs)
        if emu.entry_hit != entry:
            bad.append('entry %r instead of %#x' % (emu.entry_hit, entry))
        stray -= {entry}
    else:
        n_reads = {'short_header': 1, 'header': 1, 'short_payload': 2, 'sum': 2}[model[1]]
        exp = ['f_open'] + ['f_read'] * n_reads + ['f_close']
        if fs != exp:
            bad.append('call order %r (expected %r)' % (fs, exp))
        if emu.entry_hit is not None:
            bad.append('CONTROL IN THE LOADER AREA: %#x' % emu.entry_hit)
        if poll != 0:
            bad.append('poll = %#x' % poll)
        if not model[2] and emu.load_reads:
            bad.append('the stage read the load area (%d)' % emu.load_reads)
    if stray:
        bad.append('code outside the stage was executed: %s' % ', '.join(hex(b) for b in sorted(stray)))
    if (done, frames) != (1, WAIT_FRAMES):
        bad.append('stage variables done=%d frames=%d' % (done, frames))
    # memory writes of the stage code: only done and frames (and poll with a valid file), outside the emulation stack
    allowed_w = {(VAR_DONE, 4), (VAR_FRAMES, 4)} | ({(VAR_POLL, 4)} if model[0] == 'run' else set())
    extra_w = set(emu.writes) - allowed_w
    if extra_w:
        bad.append('writes outside the variables: %s' % sorted((hex(a), s) for a, s in extra_w)[:5])
    # where f_read writes: the header — onto the stage stack (32 bytes), payload — only into LOAD, not more than h.size
    for i, (buf, btr, n) in enumerate(emu.reads_into):
        if i == 0 and not (STACK_LO <= buf and buf + 32 <= STACK_TOP and btr == 32):
            bad.append('header read into %#x/%d' % (buf, btr))
        if i == 1 and not (len(data) >= 32 and buf == LOAD and 0 < btr <= PLUGIN_MAX and btr == HDR.unpack_from(data)[3]):
            bad.append('payload read into %#x/%#x' % (buf, btr))
        if i > 1:
            bad.append('extra f_read')
    # following frames: only ui_dispatch (poll = 0 for an invalid one; for a valid one init returned 0 here)
    for k, fr in enumerate(per_frame[1:], 1):
        if fr != ['ui_dispatch']:
            bad.append('frame %d: %r' % (WAIT_FRAMES + k, fr))
    return bad


def run_cut_range(args):
    """For the process pool: (image_kind, lo, hi, lazy) -> (number of cases, list of violations [(cut, …)]).
    image_kind: 'r7j' or ('synthetic', size)."""
    kind, lo, hi, lazy = args
    data = open(R7J, 'rb').read() if kind == 'r7j' else make_image(kind[1])
    emu = L0Emu(lazy_copy=lazy)
    fails, n = [], 0
    for cut in range(lo, hi):
        d = data[:cut]
        m = stage0_model(d)
        watch = m[0] == 'reject' and not m[2]
        per_frame = emu.run_case({PATH: d}, frames_after=1, watch_load_reads=watch)
        bad = check_case(emu, d, per_frame, m)
        exp_full = cut == len(data)
        if (m[0] == 'run') != exp_full:
            bad.append('model: outcome %r at cut %d of %d' % (m, cut, len(data)))
        if bad:
            fails.append((cut, bad))
            if len(fails) > 20:
                break
        n += 1
    return n, fails
