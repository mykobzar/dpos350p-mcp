"""Loader 2.5.0: restart of a stock-patch variant on unicorn (the stock-patch design §8.2, tests E1-E6).

Emulator facts (probed for this stand, unicorn 2.1.4, CPU model Cortex-A7): the MMU is honoured — with SCTLR.M = 1 a load from a
virtual address goes through the short-descriptor section table at TTBR0, and an access through a zero (fault) entry raises an
exception. There are NO caches: cache maintenance instructions are accepted and do nothing, so the cache reasoning of §5.3
(B5-B9) is not checked here.

  E1  the reference state is produced by BT0's own code (bt0.bin 0x61C0, cache invalidate helper 0x4F40 stubbed)
  E2  the restart routine of the BUILT loader image (sp_rr_start..sp_rr_end of mcpscope/ref/l60; 2.6.0 — byte for byte the 2.5.0 routine) from a "loader is running"
      state: image, table, CP15, mode; every write to a device register and to DRAM is logged and compared with the list
  E3  continue into the factory program: reset code and scatter loader to main 0x40034700 without a fault
  E4  the plain re-entry (stock table 0x42E38000 live) — what the routine is for
  E5  variant (1): from main, every callee stubbed, 200 main-loop passes: stage 0 is never entered, no f_open of /DPOSMCP.BIN
  E6  the same on the unpatched base: f_open("/DPOSMCP.BIN") at pass 60 — the loop variant (1) removes
Nothing of the factory program is run beyond its reset code and scatter loader (E3/E4) and main's own loop (E5/E6).
"""
import hashlib
import os
import struct
import sys

import pytest

unicorn = pytest.importorskip('unicorn')
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ, UC_HOOK_CODE, UC_HOOK_INTR  # noqa
from unicorn.arm_const import (UC_ARM_REG_CP_REG, UC_ARM_REG_PC, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,  # noqa
                               UC_ARM_REG_CPSR, UC_CPU_ARM_CORTEX_A7)

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch'))
import apply as P  # noqa: E402

REF = os.environ.get('SP_LDR_DIR') or os.path.join(ROOT, 'mcpscope', 'ref', 'l60')
BT0 = os.path.join(ROOT, 'dpos350p', 'ref', 'boot', 'bt0.bin')
BASE_ISO = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2-UNTESTED.iso')
STOCK_ISO = os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
TC = os.path.expanduser('~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-')
MAIN = 0x40034700
STOCK_TABLE = 0x42E38000
ZERO_LO, ZERO_HI = 0x400954A4, 0x42E68D24
SENT = 0x00007000                         # BT0 run: a "b ." in SRAM as the return address


def need(p):
    if not os.path.exists(p):
        pytest.skip('missing ' + p)
    return open(p, 'rb').read()


def asm(src, tmp):
    import subprocess
    s, o, b = (os.path.join(tmp, n) for n in ('p.s', 'p.o', 'p.bin'))
    open(s, 'w').write('.arm\n.syntax unified\n.fpu vfpv4\n' + src + '\n')
    subprocess.run([TC + 'as', '-mcpu=cortex-a7', s, '-o', o], check=True)
    subprocess.run([TC + 'objcopy', '-O', 'binary', o, b], check=True)
    return open(b, 'rb').read()


CP15_READ = '''
 mrc p15, 0, r0, c1, c0, 0
 mrc p15, 0, r1, c2, c0, 0
 mrc p15, 0, r2, c3, c0, 0
 b .
'''


def cp15(u, at, tmp):
    """SCTLR, TTBR0, DACR read by real mrc instructions (the code at `at` writes nothing)."""
    code = asm(CP15_READ, tmp)
    u.mem_write(at, code)
    u.emu_start(at, at + 12)
    return tuple(u.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))


def routine():
    """The restart routine bytes from the built image (loader.bin + loader.syms of mcpscope/ref/l60)."""
    img = need(os.path.join(REF, 'loader.bin'))
    syms = {}
    for ln in need(os.path.join(REF, 'loader.syms')).decode().splitlines():
        a, _, n = ln.split()
        syms[n] = int(a, 16)
    s, e = syms['sp_rr_start'], syms['sp_rr_end']
    assert 0 < e - s <= 0x1000
    return img[s - 0x43100000:e - 0x43100000]


@pytest.fixture(scope='module')
def tmp(tmp_path_factory):
    return str(tmp_path_factory.mktemp('emu'))


# ---------------------------------------------------------------- E1
@pytest.fixture(scope='module')
def e1(tmp):
    bt0 = need(BT0)
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0, 0x10000)
    u.mem_map(0x40000000, 0x04000000)
    u.mem_write(0, bt0)
    u.mem_write(0x4F40, struct.pack('<I', 0xE12FFF1E))          # 0x4F40 cache invalidate (set/way loop) -> bx lr
    u.mem_write(SENT, struct.pack('<I', 0xEAFFFFFE))
    u.reg_write(UC_ARM_REG_SP, 0x9000)
    u.reg_write(UC_ARM_REG_LR, SENT)
    u.emu_start(0x61C0, SENT, count=200000)
    table = bytes(u.mem_read(P.TABLE, 16384))
    regs = cp15(u, 0x7100, tmp)
    return table, regs


def test_e1_bt0_table_and_state(e1):
    table, (sctlr, ttbr0, dacr) = e1
    assert table == P.bt0_table()                                # the formula used by the routine = what BT0 builds
    assert sctlr & 0x1005 == 0x1005 and ttbr0 == P.TABLE and dacr == 3


# ---------------------------------------------------------------- E2
PREAMBLE = '''
 mrc p15, 0, r0, c1, c0, 2
 orr r0, r0, #0xF00000
 mcr p15, 0, r0, c1, c0, 2
 isb
 mov r0, #0x40000000
 vmsr fpexc, r0
 ldr r0, =0x42E38000
 mcr p15, 0, r0, c2, c0, 0
 mov r0, #3
 mcr p15, 0, r0, c3, c0, 0
 mrc p15, 0, r0, c1, c0, 0
 orr r0, r0, #0x1000
 orr r0, r0, #0x5
 mcr p15, 0, r0, c1, c0, 0
 isb
 cps #0x1f
 ldr sp, =0x430FF000
 cpsie i
 ldr r0, =0x43FF8000
 bx r0
 .ltorg
'''
PRE_AT = 0x43E00000                       # preamble: sets the state the loader runs in (BT0-like CP15, stock table live)
DEV_PAGES = ((0x01C20000, 0x1000), (0x01C80000, 0x3000), (0x01CB4000, 0x1000))


def machine(exe_live, staged, tmp, with_routine=True):
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0, 0x10000)
    u.mem_map(0x40000000, 0x04000000)
    for a, n in DEV_PAGES:
        u.mem_map(a, n)
    u.mem_write(0x40000000, exe_live)
    u.mem_write(STOCK_TABLE, P.bt0_table())                       # the stock program's own flat table (FUN_40042A60)
    u.mem_write(0x01C20C00, struct.pack('<5I', 0x1, 0x1, 0, 0, 0x7))   # timer 0: IRQ enabled, pending, running
    u.mem_write(0x01CB4000, struct.pack('<I', 0x7))                     # CSI1 enabled
    if staged is not None:
        u.mem_write(P.STAGE_BASE, staged)
        u.mem_write(P.RR_MOVES, struct.pack('<4I', 1, P.STAGE_BASE, P.EXE_LOAD, len(staged)))
    if with_routine:
        u.mem_write(P.RR_CODE, routine())
    u.mem_write(PRE_AT, asm(PREAMBLE, tmp))
    return u


@pytest.fixture(scope='module')
def isos():
    return need(BASE_ISO), need(STOCK_ISO)


@pytest.fixture(scope='module')
def e2(isos, tmp):
    base, stock = isos
    u = machine(P.iso_exe(base), P.iso_exe(stock), tmp)
    regw, regr, dram = [], [], []
    state = {'on': False}

    def w(uc, access, addr, size, value, _):
        if not state['on']:
            return
        if addr < 0x40000000:
            regw.append((addr, size, value & 0xFFFFFFFF))
        else:
            dram.append((addr, size))

    def r(uc, access, addr, size, value, _):
        if state['on'] and addr < 0x40000000:
            regr.append(addr)

    sctlr_at_clean = []

    def code(uc, addr, size, _):
        if addr == P.RR_CODE:
            state['on'] = True

    def clean(uc, addr, size, _):                                            # SCTLR at each entry of dcache_clean_all
        if state['on']:
            sctlr_at_clean.append(uc.reg_read(UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 0)))

    u.hook_add(UC_HOOK_MEM_WRITE, w)
    u.hook_add(UC_HOOK_MEM_READ, r)
    u.hook_add(UC_HOOK_CODE, code, begin=P.RR_CODE, end=P.RR_CODE)
    u.hook_add(UC_HOOK_CODE, clean, begin=0x4006A550, end=0x4006A550)
    u.emu_start(PRE_AT, P.EXE_LOAD, count=20000000)
    assert u.reg_read(UC_ARM_REG_PC) == P.EXE_LOAD
    cpsr, lr = u.reg_read(UC_ARM_REG_CPSR), u.reg_read(UC_ARM_REG_LR)
    state['on'] = False
    regs = cp15(u, P.RR_CODE + 0xF00, tmp)
    state['sctlr_at_clean'] = sctlr_at_clean
    return u, regw, regr, dram, cpsr, lr, regs, sctlr_at_clean


def expected_reg_writes():
    w = [(0x01C81000, 0), (0x01C82000, 0)]
    for i in range(5):
        w += [(0x01C81180 + 4 * i, 0xFFFFFFFF), (0x01C81280 + 4 * i, 0xFFFFFFFF), (0x01C81380 + 4 * i, 0xFFFFFFFF)]
    w += [(0x01C20C00, 0x0), (0x01C20C10, 0x6), (0x01C20C04, 1), (0x01CB4008, 0), (0x01CB4070, 0), (0x01CB4074, 0xFF),
          (0x01CB4000, 0x6)]                                                  # CSI_EN off (+0x00 bit 0)
    return w


def test_e2_image_table_and_cp15_as_bt0(e2, e1, isos):
    u, _, _, _, cpsr, lr, (sctlr, ttbr0, dacr), _ = e2
    exe = bytes(u.mem_read(P.EXE_LOAD, P.EXE_LEN))
    assert hashlib.sha256(exe).hexdigest() == '8eeb56ba00865d7bacde2d56c006c57cc8284d22bd26b24fcf0e3cf4defbca19'
    assert bytes(u.mem_read(P.TABLE, 16384)) == e1[0]
    e_sctlr, e_ttbr0, e_dacr = e1[1]
    assert (sctlr & 0x1005, ttbr0, dacr) == (e_sctlr & 0x1005, e_ttbr0, e_dacr)
    assert cpsr & 0x1F == 0x13 and cpsr & 0x1C0 == 0x1C0                     # SVC; A, I, F masked
    assert u.mem_read(lr, 4) == b'\xfe\xff\xff\xea'                          # return address = "b ."
    assert P.RR_CODE <= lr < P.RR_CODE + 0x1000


def test_e2_cache_cleaned_twice_second_with_caches_off(e2):
    """B5 with MMU and caches on; the second clean+invalidate after the moves runs with M, C, I off."""
    sc = e2[-1]
    assert len(sc) == 2 and sc[0] & 0x1005 == 0x1005 and sc[1] & 0x1005 == 0


def test_e2_register_writes_exactly_the_list(e2):
    _, regw, regr, _, _, _, _, _ = e2
    assert [(a, v) for a, s, v in regw] == expected_reg_writes()
    assert all(s == 4 for _, s, _ in regw)
    assert sorted(set(regr)) == [0x01C20C00, 0x01C20C10, 0x01CB4000]
    for a, _, _ in regw:
        assert not 0x01C20800 <= a < 0x01C20C00                              # PIO
        assert not 0x01C20000 <= a < 0x01C20400                              # clock unit
        assert not 0x01C68000 <= a < 0x01C69000                              # SPI0


def test_e2_dram_writes_only_destinations_table_stack(e2):
    _, _, _, dram, _, _, _, _ = e2
    stack = [a for a, s in dram if P.RR_STACK - 0x100 <= a < P.RR_STACK]
    other = [(hex(a), s) for a, s in dram if not (P.EXE_LOAD <= a < P.EXE_LOAD + P.EXE_LEN or
                                                   P.TABLE <= a < P.TABLE + 16384 or P.RR_STACK - 0x100 <= a < P.RR_STACK)]
    assert other == []
    assert min(stack) >= P.RR_STACK - 32 and len(stack) == 16                # push {r4-r11} of both dcache_clean_all calls (B5, R2)


# ---------------------------------------------------------------- E3, E4
def _to_main(u, start, limit=120_000_000):
    exc = []

    def intr(uc, intno, _):
        exc.append((intno, uc.reg_read(UC_ARM_REG_PC)))
        uc.emu_stop()
    u.hook_add(UC_HOOK_INTR, intr)
    try:
        u.emu_start(start, MAIN, timeout=limit)                             # microseconds (a count would stop a second run)
    except UcError as e:
        exc.append((str(e), u.reg_read(UC_ARM_REG_PC)))
    return exc


def test_e3_factory_start_reaches_main(isos, tmp):
    base, stock = isos
    u = machine(P.iso_exe(base), P.iso_exe(stock), tmp)
    u.emu_start(PRE_AT, P.EXE_LOAD, count=20000000)
    u.mem_write(0x400954A4, b'\xA5' * 64)                                   # junk the scatter loader must clear
    u.mem_write(0x42000000, b'\xA5' * 64)
    u.mem_write(ZERO_HI - 64, b'\xA5' * 64)
    exc = _to_main(u, P.EXE_LOAD)
    assert exc == [] and u.reg_read(UC_ARM_REG_PC) == MAIN
    for a in (0x400954A4, 0x42000000, ZERO_HI - 64):
        assert bytes(u.mem_read(a, 64)) == bytes(64)
    assert bytes(u.mem_read(0, 64)) == bytes(u.mem_read(0x40000000, 64))  # vectors copied to 0 (SCTLR.V = 0)
    assert u.reg_read(UC_ARM_REG_CPSR) & 0x1F == 0x13 and u.reg_read(UC_ARM_REG_SP) == 0x42FE8D28


def test_e4_plain_reentry_with_stock_table(isos, tmp):
    """Entering 0x40000000 with the stock table 0x42E38000 live (no routine): the scatter loader zeroes the table under itself and
    the emulator raises a data abort (QEMU exception 4) inside the factory start code before main — the failure the restart
    routine exists to avoid. Shows that E3 could fail: the same machine, only the table differs."""
    _, stock = isos
    u = machine(P.iso_exe(stock), None, tmp, with_routine=False)
    u.mem_write(P.RR_CODE, asm('''
 ldr r0, =0x40000000
 bx r0
 .ltorg''', tmp))                                                          # in place of the routine: no table change
    exc = _to_main(u, PRE_AT)
    assert len(exc) == 1 and exc[0][0] == 4, exc
    assert 0x4008C000 <= exc[0][1] < 0x4008E000, hex(exc[0][1])            # stock reset / scatter-load code


# ---------------------------------------------------------------- E5, E6
def _callees():
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    exe = P.iso_exe(need(STOCK_ISO))
    out = set()
    for i in md.disasm(exe[MAIN - 0x40000000:MAIN - 0x40000000 + 0x94], MAIN):
        if i.mnemonic == 'bl':
            out.add(int(i.op_str.lstrip('#'), 16))
    return out


F_OPEN, F_READ, F_CLOSE, DCACHE = 0x40059B8C, 0x40059F7C, 0x4005A694, 0x4006A550
HOOK, CAVE = 0x4003477C, (0x40093F00, 0x40094EE0)


def main_loop(exe, passes=200):
    """main with every callee (and the file / cache calls of stage 0) as a return stub; stage 0 itself runs if it is called."""
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0x40000000, 0x04000000)
    u.mem_write(0x40000000, exe)
    stubs = (_callees() | {F_OPEN, F_READ, F_CLOSE, DCACHE, 0x40052098}) - {0x40093F00}
    log = {'pass': 0, 'cave': 0, 'opens': []}

    def code(uc, addr, size, _):
        if addr == HOOK:
            log['pass'] += 1
            if log['pass'] > passes:
                uc.emu_stop()
        if CAVE[0] <= addr < CAVE[1]:
            log['cave'] += 1
        if addr in stubs:
            if addr == F_OPEN:
                s = bytes(uc.mem_read(uc.reg_read(UC_ARM_REG_R1), 16)).split(b'\0')[0]
                log['opens'].append((log['pass'], s))
            uc.reg_write(UC_ARM_REG_R0, 1 if addr == F_OPEN else 0)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
    u.hook_add(UC_HOOK_CODE, code, begin=0x40000000, end=0x40096000)
    u.reg_write(UC_ARM_REG_SP, 0x42FE8D28)
    u.reg_write(UC_ARM_REG_LR, 0x40000000)
    u.emu_start(MAIN, 0x40000000, count=2_000_000)
    return log


def test_e5_variant1_stage0_not_called(isos, tmp):
    base, stock = isos
    exe = P.iso_exe(stock)
    assert struct.unpack_from('<I', exe, HOOK - 0x40000000)[0] == 0xEB007645    # bl 0x40052098 (ui_dispatch)
    log = main_loop(exe)
    assert log['pass'] == 201 and log['cave'] == 0 and log['opens'] == []


def test_e6_unpatched_base_loads_the_loader_at_pass_60(isos):
    base, _ = isos
    exe = P.iso_exe(base)
    assert struct.unpack_from('<I', exe, HOOK - 0x40000000)[0] != 0xEB007645
    log = main_loop(exe)
    assert log['cave'] > 0 and log['opens'] == [(60, b'/DPOSMCP.BIN')]
