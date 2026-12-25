#!/usr/bin/env python3
"""Run the stage-1 plugin in Unicorn on top of the patched DPOS350P image (static check, no device).

DRAM 0x40000000..0x44000000 is mapped; the patched eGON.EXE (with stage 0) is loaded at 0x40000000 from the .iso,
the packed /DPOSMCP.BIN is accepted with the same checks as stage 0 (tools/mkplugin.check) and copied to 0x43100000.
Every guest write is recorded, so tests can assert that the plugin touches only what it should.

    emu = PluginEmu(open('patch/build/DPOSMCP-dummy-UNTESTED.BIN','rb').read())
    poll = emu.call(emu.entry)          # plugin_init()
    emu.call(poll)                      # one frame
"""
import os
import struct
import sys

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                                UC_ARM_REG_R3, UC_ARM_REG_SP)

sys.path.insert(0, os.path.dirname(__file__))
import mkplugin  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
# The patched .iso that is run. DPOS_STAGE0_ISO names another file: tools/make_stage0_iso.py sets it to the file it
# has just made.
PATCHED_ISO = os.environ.get('DPOS_STAGE0_ISO') or os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2.iso')
EXE_OFF, EXE_LEN = 0x51020, 0x957e0
DRAM, DRAM_SIZE = 0x40000000, 0x04000000
STACK_TOP = 0x43ff0000          # emulation-only stack (top of free DRAM)
STACK_LO = STACK_TOP - 0x10000
RET_MAGIC = 0x43ff8000          # return address that ends a call
USBC_BASE = 0x01c19000          # sunxi musb registers


class PluginEmu:
    def __init__(self, plugin_file, iso=PATCHED_ISO, bss_fill=0xA5):
        errors = mkplugin.check(plugin_file)
        if errors:
            raise ValueError('stage 0 would reject the plugin: ' + '; '.join(errors))
        h = dict(zip(mkplugin.FIELDS, mkplugin.HDR.unpack_from(plugin_file)))
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(DRAM, DRAM_SIZE)
        self.uc.mem_write(DRAM, open(iso, 'rb').read()[EXE_OFF:EXE_OFF + EXE_LEN])
        # garbage where BSS will be, so a plugin that forgets to clear it fails tests
        self.uc.mem_write(mkplugin.LOAD, bytes([bss_fill]) * 0x00100000)
        self.uc.mem_write(mkplugin.LOAD, plugin_file[32:32 + h['size']])
        self.entry = mkplugin.LOAD + h['entry']
        self.writes = []                # (address, size) of every guest store outside the emulation stack
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write)
        # USB controller registers (sunxi musb @0x01c19000): plain memory + access log, see usbc_* helpers
        self.uc.mem_map(USBC_BASE, 0x1000)
        self.mmio = []                  # ('r'|'w', offset, size, value)
        self.uc.hook_add(UC_HOOK_MEM_READ, self._on_mmio, begin=USBC_BASE, end=USBC_BASE + 0xfff)

    def _on_write(self, uc, access, addr, size, value, user):
        if USBC_BASE <= addr < USBC_BASE + 0x1000:
            self.mmio.append(('w', addr - USBC_BASE, size, value))
        elif not STACK_LO <= addr < STACK_TOP:
            self.writes.append((addr, size))

    def _on_mmio(self, uc, access, addr, size, value, user):
        self.mmio.append(('r', addr - USBC_BASE, size, None))

    def usbc_set(self, off, value, size=1):
        """Preset a USB register without logging it as a guest access."""
        self.uc.mem_write(USBC_BASE + off, value.to_bytes(size, 'little'))

    def usbc_get(self, off, size=1):
        return int.from_bytes(self.uc.mem_read(USBC_BASE + off, size), 'little')

    def call(self, fn, *args, max_insns=50_000_000):
        """Call a guest function with up to 4 word args (AAPCS), return r0."""
        for reg, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.uc.reg_write(reg, v)
        self.uc.reg_write(UC_ARM_REG_SP, STACK_TOP)
        self.uc.reg_write(UC_ARM_REG_LR, RET_MAGIC)
        self.uc.emu_start(fn, RET_MAGIC, count=max_insns)
        if self.uc.reg_read(UC_ARM_REG_PC) != RET_MAGIC:
            raise RuntimeError('guest did not return (pc=%#x)' % self.uc.reg_read(UC_ARM_REG_PC))
        return self.uc.reg_read(UC_ARM_REG_R0)

    def stub(self, addr, fn):
        """Replace the firmware function at addr: fn(emu, r0, r1, r2, r3) → return value (r0)."""
        def hook(uc, a, size, user):
            args = [uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
            uc.reg_write(UC_ARM_REG_R0, fn(self, *args) & 0xffffffff)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        self.uc.hook_add(UC_HOOK_CODE, hook, begin=addr, end=addr)

    def read(self, addr, n):
        return bytes(self.uc.mem_read(addr, n))

    def u32(self, addr):
        return struct.unpack('<I', self.read(addr, 4))[0]

    def write(self, addr, data):
        self.uc.mem_write(addr, data)


# ---------------- stage 0 (the loader patched into the image) ----------------
F_OPEN, F_READ, F_CLOSE = 0x40059b8c, 0x40059f7c, 0x4005a694      # patch/loader/fw.h
DCACHE_CLEAN, UI_DISPATCH, TOUCH_EVENT = 0x4006a550, 0x40052098, 0x42e68bbc
HOOK_SITE, LOADER, FIL_BUF = 0x4003477c, 0x40093f00, 0x430f0000
FR_OK, FR_DISK_ERR, FR_NO_FILE = 0, 1, 4


class Stage0Emu:
    """Runs the real stage-0 code from the patched .iso: each frame() executes the patched `bl` at 0x4003477c.
    FatFs, dcache_clean_all and ui_dispatch are replaced by Python stubs that log their calls.
    files: {path: bytes} visible to f_open; read_error: make f_read fail."""

    def __init__(self, files=None, iso=PATCHED_ISO, read_error=False, short_read=False):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(DRAM, DRAM_SIZE)
        self.uc.mem_write(DRAM, open(iso, 'rb').read()[EXE_OFF:EXE_OFF + EXE_LEN])
        self.uc.mem_write(mkplugin.LOAD, b'\xa5' * 0x00100000)
        self.uc.mem_map(USBC_BASE, 0x1000)       # USB controller registers (plain memory here)
        self.files = files or {}
        self.read_error, self.short_read = read_error, short_read
        self.log = []                   # ('f_open', path, mode, result) / ('f_read', n, result) / ('f_close',) / ...
        self.open_file = None           # (data, pos)
        self.writes = []
        self.frames = 0
        stubs = {F_OPEN: self._f_open, F_READ: self._f_read, F_CLOSE: self._f_close,
                 DCACHE_CLEAN: lambda: self._ret(0, ('dcache_clean_all',)),
                 UI_DISPATCH: lambda: self._ret(0, ('ui_dispatch', self.frames))}
        for addr, fn in stubs.items():
            self.uc.hook_add(UC_HOOK_CODE, lambda uc, a, s, u, fn=fn: fn(), begin=addr, end=addr)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write)

    def _on_write(self, uc, access, addr, size, value, user):
        if not STACK_LO <= addr < STACK_TOP:
            self.writes.append((addr, size))

    def _reg(self, r):
        return self.uc.reg_read(r)

    def _ret(self, value, entry=None):
        if entry:
            self.log.append(entry)
        self.uc.reg_write(UC_ARM_REG_R0, value)
        self.uc.reg_write(UC_ARM_REG_PC, self._reg(UC_ARM_REG_LR))

    def _cstr(self, a):
        s = bytes(self.uc.mem_read(a, 64))
        return s.split(b'\0')[0].decode('latin-1')

    def _f_open(self):
        fil, path, mode = self._reg(UC_ARM_REG_R0), self._cstr(self._reg(UC_ARM_REG_R1)), self._reg(UC_ARM_REG_R2)
        ok = path in self.files and fil == FIL_BUF
        if ok:
            self.open_file = [self.files[path], 0]
        self._ret(FR_OK if ok else FR_NO_FILE, ('f_open', path, mode, FR_OK if ok else FR_NO_FILE))

    def _f_read(self):
        fil, buf, btr, br = (self._reg(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3))
        assert fil == FIL_BUF and self.open_file is not None, 'f_read on a closed file'
        data, pos = self.open_file
        if self.read_error:
            self.uc.mem_write(br, struct.pack('<I', 0))
            return self._ret(FR_DISK_ERR, ('f_read', btr, FR_DISK_ERR))
        chunk = data[pos:pos + btr]
        if self.short_read and pos:
            chunk = chunk[:len(chunk) // 2]
        self.uc.mem_write(buf, chunk)
        self.uc.mem_write(br, struct.pack('<I', len(chunk)))
        self.open_file[1] = pos + len(chunk)
        self._ret(FR_OK, ('f_read', btr, FR_OK))

    def _f_close(self):
        self.open_file = None
        self._ret(FR_OK, ('f_close',))

    def frame(self, touch_event=0):
        """One main-loop pass at the hook site: touch_poll result → patched bl → (loader_hook) → back."""
        self.frames += 1
        self.uc.mem_write(TOUCH_EVENT, bytes([touch_event]))
        self.uc.reg_write(UC_ARM_REG_SP, STACK_TOP)
        self.uc.emu_start(HOOK_SITE, HOOK_SITE + 4, count=50_000_000)
        if self._reg(UC_ARM_REG_PC) != HOOK_SITE + 4:
            raise RuntimeError('frame %d did not return to the main loop (pc=%#x)' % (self.frames, self._reg(UC_ARM_REG_PC)))

    def calls(self, name):
        return [e for e in self.log if e[0] == name]

    def read(self, addr, n):
        return bytes(self.uc.mem_read(addr, n))
