"""Builds ldr_host.c (the real loader pe_bus.c and fpga_id.c) for the PC and connects it to the model svcmodel.Bench (C1-A, item 3).
The loader files are not changed: the compiler takes them from mcpscope/loader/src via -I."""
from __future__ import annotations

import ctypes
import hashlib
import os
import subprocess

import svcmodel as M

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
LDR_SRC = os.path.join(ROOT, 'mcpscope', 'loader', 'src')
LDR_FILES = ('pe_bus.c', 'pe_bus.h', 'fpga_id.c')
BASE = M.PIO & ~0xFFF | 0x800


def sources_sha():
    return {f: hashlib.sha256(open(os.path.join(LDR_SRC, f), 'rb').read()).hexdigest() for f in LDR_FILES}


def build(outdir: str, src: str = LDR_SRC, name: str = 'ldr_host.so') -> str:
    so = os.path.join(outdir, name)
    cmd = ['gcc', '-std=gnu11', '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wextra', '-Wno-unused-function',
           '-Wno-unused-parameter', '-Wno-sign-compare', '-I', src, os.path.join(HERE, 'ldr_host.c'), '-o', so]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError('build of ldr_host.c: ' + r.stderr)
    return so


class Loader:
    """Loader code on the model. After each call: bench.events — violations, bench.ops — bus exchanges."""

    def __init__(self, so: str, bench: M.Bench):
        self.lib = ctypes.CDLL(so)
        self.bench = bench
        self.regs = (ctypes.c_uint32 * 0x100).in_dll(self.lib, 'host_regs')
        self.mirror = {}
        self.multi = 0                     # writes that bypassed PE_BARRIER (more than one register changed)
        self.t_us = 0
        for r in M.PE_REGS:
            self._set(r, bench.regs[r])
            self.mirror[r] = bench.regs[r]
        self._sync_cb = ctypes.CFUNCTYPE(None)(self._sync)
        self._delay_cb = ctypes.CFUNCTYPE(None, ctypes.c_uint32)(self._delay)
        self.lib.h_set_cb(self._sync_cb, self._delay_cb)
        self.lib.h_reset_static()
        self._refresh()

    def _idx(self, reg):
        return (reg - 0x01C20800) // 4

    def _set(self, reg, v):
        self.regs[self._idx(reg)] = v & 0xFFFFFFFF

    def _get(self, reg):
        return self.regs[self._idx(reg)]

    def _refresh(self):
        v = self.bench.read(M.PE_DAT)
        self._set(M.PE_DAT, v)
        self.mirror[M.PE_DAT] = v

    def _sync(self):
        changed = [r for r in M.PE_REGS if self._get(r) != self.mirror[r]]
        if len(changed) > 1:
            self.multi += 1
        for r in changed:
            self.mirror[r] = self._get(r)
            self.bench.write(r, self._get(r))
        others = [i for i in range(0x100) if self.regs[i] and (0x01C20800 + 4 * i) not in M.PE_REGS]
        if others:
            self.bench.ev('OTHER_REG', f'write to registers outside port E: {[hex(0x01C20800 + 4 * i) for i in others]}')
        self._refresh()

    def _delay(self, us):
        self.bench.advance(us * 1000.0)
        self._refresh()

    # ---- fpga_id.c functions
    def _fid(self, fn, *args):
        id8, sig8, r = (ctypes.c_uint8 * 8)(), (ctypes.c_uint8 * 8)(), (ctypes.c_int * 4)()
        rc = fn(*args, id8, sig8, r)
        return rc, dict(id=bytes(id8), sig=bytes(sig8), kind=r[0], why=r[1], build=r[2] & 0xFFFF, map=r[3])

    def identify(self):
        return self._fid(lambda a, b, c: self.lib.h_identify(a, b, c))[1]

    def check_design(self, want=0):
        return self._fid(lambda a, b, c: self.lib.h_check_design(ctypes.c_uint32(want), a, b, c))

    def kind_now(self):
        return self.lib.h_kind_now()

    def lock_set(self, want=0):
        return self.lib.h_lock_set(ctypes.c_uint32(want))

    def lock_clear(self):
        return self.lib.h_lock_clear()

    def charge(self):
        return self.lib.h_charge()

    def power_off(self):
        return self.lib.h_power_off()

    def power_off_stock_a16(self):
        """Loader 2.4.0: 0x01 to 0x0003 with two address bytes (fid_power_off_stock_a16, to an unidentified FPGA design)."""
        return self.lib.h_power_off_stock_a16()

    def regr(self, addr, n):
        b = (ctypes.c_uint8 * n)()
        rc = self.lib.h_regr(ctypes.c_uint32(addr), b, ctypes.c_uint32(n))
        return rc, bytes(b)

    def handovers(self):
        return ctypes.c_uint32.in_dll(self.lib, 'host_n_handover').value

    def stock_var(self):
        return ctypes.c_uint8.in_dll(self.lib, 'host_stock_dir_var').value


# Constants of fpga_id.c (fpga_id.c:18-20) — repeated for the tests; checked against the source in test_loader_sig.py
FID_UNKNOWN, FID_STOCK, FID_S8, FID_S9 = 0, 1, 2, 3
WHY = dict(OK=0, BUS=1, ID=2, SUM=3, LETTERS=4, MAP=5, BUILD=6)


def mutant(outdir: str, file: str, old: str, new: str, name: str) -> str:
    """Copy of the loader sources with one edit (in a temporary folder; the sources are not touched) — to check that
    the test catches an error of this kind."""
    d = os.path.join(outdir, name)
    os.makedirs(d, exist_ok=True)
    for f in LDR_FILES:
        t = open(os.path.join(LDR_SRC, f), encoding='utf-8').read()
        if f == file:
            if old not in t:
                raise ValueError(f'{file}: "{old}" not found')
            t = t.replace(old, new, 1)
        open(os.path.join(d, f), 'w', encoding='utf-8').write(t)
    return build(d, src=d, name=name + '.so')
