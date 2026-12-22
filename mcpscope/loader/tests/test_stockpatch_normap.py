"""Stock-patch folders with NOR redirection (tools/stockpatch.py --nor-map, mcpscope/tools/stockpatch/redirect.py, norread.S).
Only OUR code runs in unicorn (the read routine norread.S, the loader C model and its restart routine) on SYNTHETIC data. The
generator tests need your own factory and base .iso and are skipped without them.

  R1  norread: the bytes held by the generator are norread.S assembled
  R2  norread static gate: Thumb only, one store (strb to dst), loads only pc-relative literals and the source, no system
      instruction, no branch out of the routine except bx lr
  R3  norread on unicorn: in-map requests copy exactly, out-of-map / overflowing requests write nothing and return nonzero;
      no access to device registers, nothing written outside dst, callee-saved registers and sp kept
  G1  generator on a synthetic target: base + rows = target EXE + exactly the redirect edits; block 0 = the NOR map
  G2  refusals: unknown build, sites other than recorded, another NOR routine referenced, reader place used or referenced,
      sums / lengths / map of the build differ, a NOR difference outside the map
  L1  loader C model starts the synthetic folder (block of odd length at 0x43100000); the built restart routine moves it
"""
import os
import random
import struct
import subprocess
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import apply as P  # noqa: E402
import redirect as R  # noqa: E402
import stockpatch as S  # noqa: E402

BASE_ISO = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2-UNTESTED.iso')
STOCK_ISO = os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
NORREAD_S = os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch', 'norread.S')
TC = os.path.expanduser('~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-')
# record of a synthetic build (the shape of redirect.NOR_BUILDS entries)
BD = dict(
    title='synthetic',
    nor_map=(0x71000, 0x2A1F9),
    sites=((0x400950C6, 'thumb_bl'), (0x4009514A, 'thumb_bl'), (0x400951B4, 'literal')),
    reads=((0x77000, 0x20), (0x77020, 0x2000), (0x71000, 0x2A1F9)),
    reader=0x40093F08, reader_room=56,
    runtime_written=((0x40093F00, 8),),
    crc_literal=0x400951BC,
    len_literal=0x40094EE8,
    magic=(0x77000, b'TEST'),
)
READER = BD['reader']
BLOCK = 0x43100000


def need(p):
    if not os.path.exists(p):
        pytest.skip('missing ' + p)
    return open(p, 'rb').read()


# ---------------------------------------------------------------- synthetic target (no third-party byte)
def thumb_blx(addr, target):
    """Thumb-2 BLX (immediate, to ARM) at addr."""
    off = target - ((addr + 4) & ~3)
    s, i1, i2 = (off >> 24) & 1, (off >> 23) & 1, (off >> 22) & 1
    hw1 = 0xF000 | s << 10 | (off >> 12) & 0x3FF
    hw2 = 0xC000 | ((~i1 ^ s) & 1) << 13 | ((~i2 ^ s) & 1) << 11 | (off >> 1) & 0x7FE
    return struct.pack('<HH', hw1, hw2)


def footer(d):
    p = np.frombuffer(d[0x1000:len(d) - 36], np.uint8)
    idx = np.arange(len(p), dtype=np.int64)
    cd = [int(p.sum())] + [int(idx[(p & (0x80 >> b)) != 0].sum()) for b in range(8)]
    return bytes(d[:-36]) + struct.pack('>9I', *[v & 0xFFFFFFFF for v in cd])


def put(t, addr, b):
    o = P.ISO_EXE + addr - P.EXE_LOAD
    t[o:o + len(b)] = b


def synthetic(stock, edit=None):
    """Stock image + a random NOR region + a start-up stub shape with three reads. edit(t, mapdata) may damage it. -> (.iso bytes, map bytes)."""
    rnd = random.Random(3)
    lo, ln = BD['nor_map']
    m = bytearray(rnd.getrandbits(8) for _ in range(ln))
    at, sig = BD['magic']
    m[at - lo:at - lo + len(sig)] = sig
    t = bytearray(stock)
    t[lo - P.NOR_ISO_DELTA:lo - P.NOR_ISO_DELTA + ln] = m
    (a1, _), (a2, _), (a3, _) = BD['sites']
    put(t, a1, thumb_blx(a1, R.SPI_FLASH_READ))
    put(t, a2, thumb_blx(a2, R.SPI_FLASH_READ))
    put(t, a3, struct.pack('<I', R.SPI_FLASH_READ))
    put(t, BD['crc_literal'], struct.pack('<I', R.crc32(bytes(m))))
    put(t, BD['len_literal'], struct.pack('<I', ln))
    if edit:
        edit(t, m)
    return footer(t), bytes(m)


@pytest.fixture(scope='module')
def isos():
    return need(BASE_ISO), need(STOCK_ISO)


@pytest.fixture
def syn(isos, monkeypatch):
    """A synthetic target registered as a supported build (record BD) for this test only."""
    def make(edit=None, register=True):
        t, m = synthetic(isos[1], edit)
        if register:
            monkeypatch.setitem(R.NOR_BUILDS, R.sha(t), BD)
        return t, m
    return make


# ---------------------------------------------------------------- R1, R2: the routine's bytes
def test_r1_reader_bytes_are_norread_s(tmp_path):
    if not os.path.exists(TC + 'as'):
        pytest.skip('no toolchain')
    o, b = str(tmp_path / 'n.o'), str(tmp_path / 'n.bin')
    subprocess.run([TC + 'as', '-mcpu=cortex-a7', '-mthumb', NORREAD_S, '-o', o], check=True)
    subprocess.run([TC + 'objcopy', '-O', 'binary', o, b], check=True)
    assert open(b, 'rb').read() == R.NORREAD_CODE + bytes(12)
    assert R.NORREAD_LEN <= BD['reader_room']


def test_r2_reader_static_gate():
    cs = pytest.importorskip('capstone')
    md = cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_THUMB)
    md.detail = True
    code = R.make_reader(0x71000, 0x2A1F9, BLOCK)
    ins = list(md.disasm(code[:len(R.NORREAD_CODE)], READER))
    assert sum(i.size for i in ins) == len(R.NORREAD_CODE)
    allowed = {'ldr', 'ldr.w', 'subs', 'adds', 'cmp', 'bhs', 'bhi', 'blo', 'b', 'ldrb', 'strb', 'movs', 'bx', 'nop'}
    assert {i.mnemonic for i in ins} <= allowed, {i.mnemonic for i in ins}
    stores = [i for i in ins if i.mnemonic.startswith('str')]
    assert [(s.mnemonic, s.op_str) for s in stores] == [('strb', 'r0, [r2, r3]')]       # the only store: to dst
    for i in ins:
        if i.mnemonic in ('ldr', 'ldr.w'):
            assert '[pc' in i.op_str                                                   # own literals only
            lit = (i.address + 4 & ~3) + i.operands[1].mem.disp
            assert READER + len(R.NORREAD_CODE) <= lit < READER + R.NORREAD_LEN
        if i.mnemonic == 'ldrb':
            assert i.op_str == 'r0, [r1, r3]'                                          # the source in the block
        if i.mnemonic == 'bx':
            assert i.op_str == 'lr'
        if i.mnemonic in ('b', 'bhs', 'bhi', 'blo'):
            assert READER <= i.operands[0].imm < READER + len(R.NORREAD_CODE)


# ---------------------------------------------------------------- R3: the routine on unicorn (synthetic data)
STOP = 0x40090000
DEV = (0x01C00000, 0x00100000)       # every device register page of the SoC: mapped only to catch an access


def run_reader(nor_addr, length, map_lo=0x71000, map_len=0x2A1F9, dst=0x42000000):
    uc = pytest.importorskip('unicorn')
    from unicorn import arm_const as A_
    u = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_THUMB)
    u.mem_map(0x40090000, 0x10000)
    u.mem_map(BLOCK, 0x40000)
    u.mem_map(0x42000000, 0x40000)
    u.mem_map(*DEV)
    u.mem_map(0x4FFF0000, 0x10000)
    u.mem_write(STOP, b'\xfe\xe7')                                          # b .
    u.mem_write(READER, R.make_reader(map_lo, map_len, BLOCK))
    blk = bytes(random.Random(nor_addr ^ length).getrandbits(8) for _ in range(map_len))
    u.mem_write(BLOCK, blk)
    log = {'w': [], 'r': [], 'dev': []}

    def hw(_u, acc, a, n, v, _d):
        (log['dev'] if DEV[0] <= a < DEV[0] + DEV[1] else log['w' if acc == uc.UC_MEM_WRITE else 'r']).append((a, n))
    u.hook_add(uc.UC_HOOK_MEM_WRITE | uc.UC_HOOK_MEM_READ, hw)
    regs = [getattr(A_, 'UC_ARM_REG_R%d' % k) for k in range(4, 12)]
    for k, r in enumerate(regs):
        u.reg_write(r, 0x11110000 + k)
    u.reg_write(A_.UC_ARM_REG_SP, 0x4FFF8000)
    for r, v in zip((A_.UC_ARM_REG_R0, A_.UC_ARM_REG_R1, A_.UC_ARM_REG_R2, A_.UC_ARM_REG_R3), (0, nor_addr, dst, length)):
        u.reg_write(r, v)
    u.reg_write(A_.UC_ARM_REG_LR, STOP | 1)
    u.emu_start(READER | 1, STOP, count=20 * max(length, 1) + 100)
    assert u.reg_read(A_.UC_ARM_REG_PC) == STOP
    assert [u.reg_read(r) for r in regs] == [0x11110000 + k for k in range(8)]
    assert u.reg_read(A_.UC_ARM_REG_SP) == 0x4FFF8000
    assert log['dev'] == []
    return u.reg_read(A_.UC_ARM_REG_R0), log, blk, u


@pytest.mark.parametrize('off,n', [(0, 0x20), (0x6000, 0x20), (0x6020, 0x2000), (0, 0x2A1F9), (0x2A1F8, 1), (0x2A1F9, 0),
                                   (0x1234, 777), (0x29000, 0x11F9)])
def test_r3_reader_copies_inside_the_map(off, n):
    r0, log, blk, u = run_reader(0x71000 + off, n)
    assert r0 == 0
    assert bytes(u.mem_read(0x42000000, n)) == blk[off:off + n]
    assert all(0x42000000 <= a and a + s <= 0x42000000 + n for a, s in log['w']) and sum(s for _, s in log['w']) == n
    lit = (READER + len(R.NORREAD_CODE), READER + R.NORREAD_LEN)
    assert all(BLOCK + off <= a and a + s <= BLOCK + off + n or lit[0] <= a < lit[1] for a, s in log['r'])


@pytest.mark.parametrize('addr,n', [(0x70FFF, 1), (0x70000, 0x2000), (0x71000, 0x2A1FA), (0x9B1F9, 1), (0x9B000, 0x200),
                                    (0x71000, 0xFFFFFFFF), (0xFFFFFFF0, 0x20), (0, 0x20), (0x77000, 0x80000000)])
def test_r3_reader_refuses_outside_the_map_and_writes_nothing(addr, n):
    r0, log, _, _ = run_reader(addr, n)
    assert r0 != 0 and log['w'] == []


# ---------------------------------------------------------------- G1, G2: generator on synthetic data
def gen(args):
    return S.main(args)


def build(isos, tgt, out, extra=()):
    tp = str(out) + '.iso'
    open(tp, 'wb').write(tgt)
    return gen(['build', '--base', BASE_ISO, '--stock', STOCK_ISO, '--target', tp, '--out', str(out), '--name', 'Test build',
                '--text', 'x', '--version', '1', '--nor-map', 'auto'] + list(extra))


def edit_ranges():
    return [(READER, R.NORREAD_LEN)] + [(a, 4) for a, _ in BD['sites']]


def test_g1_round_trip_and_only_the_redirect_edits(isos, syn, tmp_path):
    t, m = syn()
    assert build(isos, t, tmp_path / 'F') == 0
    sc = P.scan(S.read_dir(str(tmp_path / 'F')))
    exe, blk = P.apply_rows(sc, P.iso_exe(isos[0]))
    assert blk == {BLOCK: m} and sc['blobs'][0] == (BLOCK, m)
    te = P.iso_exe(t)
    diff = np.flatnonzero(np.frombuffer(exe, np.uint8) != np.frombuffer(te, np.uint8)) + P.EXE_LOAD
    assert diff.size and all(any(a <= x < a + n for a, n in edit_ranges()) for x in diff.tolist())
    assert exe[READER - P.EXE_LOAD:READER - P.EXE_LOAD + R.NORREAD_LEN] == R.make_reader(0x71000, 0x2A1F9, BLOCK)
    for a, kind in BD['sites']:
        w = exe[a - P.EXE_LOAD:a - P.EXE_LOAD + 4]
        if kind == 'literal':
            assert struct.unpack('<I', w)[0] == READER | 1
        else:
            assert R.thumb_bl_target(*struct.unpack('<HH', w), a) == (READER, False)


def _refused(isos, tgt, tmp_path, text, extra=()):
    with pytest.raises(SystemExit) as e:
        build(isos, tgt, tmp_path / 'F', extra)
    assert text in str(e.value), str(e.value)
    assert not os.path.exists(str(tmp_path / 'F'))


def test_g2_unknown_build_refused(isos, syn, tmp_path):
    _refused(isos, syn(register=False)[0], tmp_path, 'supported only for known builds')


def _thumb_call(addr, target):
    return lambda t, m: put(t, addr, thumb_blx(addr, target))


@pytest.mark.parametrize('edit,text', [
    (_thumb_call(0x40095000, R.SPI_FLASH_READ), 'differ from the recorded'),                 # a fourth read
    (_thumb_call(0x40095000, 0x40043874), 'references the NOR routine 0x40043874'),          # spi_flash_write
    (lambda t, m: put(t, 0x40095000, struct.pack('<I', 0x400447C8)), 'references the NOR routine'),  # a *_save literal
    (lambda t, m: put(t, READER + 16, b'\x01'), 'is not zero'),                              # reader place in use
    (_thumb_call(0x40095000, READER), 'references the reader place'),
    (lambda t, m: put(t, BD['crc_literal'], b'\0\0\0\0'), 'differs from the build literal'),
    (lambda t, m: put(t, BD['len_literal'], b'\0\0\0\0'), 'length literal'),
    (lambda t, m: (t.__setitem__(slice(0x20000, 0x20004), b'XXXX'), m.__setitem__(slice(0x6000, 0x6004), b'XXXX'),
                   put(t, BD['crc_literal'], struct.pack('<I', R.crc32(bytes(m))))), 'signature at NOR'),
])
def test_g2_refusals(isos, syn, tmp_path, edit, text):
    _refused(isos, syn(edit)[0], tmp_path, text)


def test_g2_nor_difference_outside_the_map_and_wrong_map_refused(isos, syn, tmp_path):
    t, _ = syn(lambda t, m: t.__setitem__(0x44400, 0x5A))                                    # NOR 0x9B400: past the map
    _refused(isos, t, tmp_path, 'reads data from NOR that this device does not have')
    t, _ = syn()
    with pytest.raises(SystemExit) as e:
        tp = str(tmp_path / 'G.iso')
        open(tp, 'wb').write(t)
        gen(['build', '--base', BASE_ISO, '--stock', STOCK_ISO, '--target', tp, '--out', str(tmp_path / 'G'), '--name', 'x',
             '--text', 'x', '--version', '1', '--nor-map', '0x71000:0x1000'])
    assert 'differs from the map recorded' in str(e.value)
    with pytest.raises(SystemExit) as e:                                                      # the build needs the map
        gen(['build', '--base', BASE_ISO, '--stock', STOCK_ISO, '--target', tp, '--out', str(tmp_path / 'G'), '--name', 'x',
             '--text', 'x', '--version', '1'])
    assert '--nor-map' in str(e.value)
    assert not os.path.exists(str(tmp_path / 'G'))


# ---------------------------------------------------------------- L1: loader (C model, restart routine) on the folder
def test_l1_loader_stages_and_restart_moves_odd_block(isos, syn, tmp_path):
    import test_stockpatch as T
    import appsmodel as A
    t, m = syn()
    assert build(isos, t, tmp_path / 'F') == 0
    files = S.read_dir(str(tmp_path / 'F'))
    exe, _ = P.apply_rows(P.scan(files), P.iso_exe(isos[0]))
    disk = A.AppsDisk()
    disk.new(65536)
    disk.mkfs()
    assert disk.mount() == 0
    disk.mkdir('/apps')
    disk.reset()
    disk.set_batt(7)
    disk.set_now(1000)
    disk.esp(A.E_SILENT)
    T.load_nor(disk, isos[0])
    T.install(disk, files, 'TEST')
    g = disk.get('TEST')
    assert g['state'] == A.AS_OK and g['flags'] & T.AF_STOCK_PATCH, g
    disk.launch('TEST')
    assert T.restarted(disk)[0] == 1, disk.msg()
    assert disk.ram(P.STAGE_BASE, P.EXE_LEN) == exe
    assert struct.unpack('<7I', disk.ram(P.RR_MOVES, 28)) == (2, P.STAGE_BASE, P.EXE_LOAD, P.EXE_LEN, P.STAGE_BLOBS,
                                                              BLOCK, len(m))
    assert len(m) & 3 and disk.ram(P.STAGE_BLOBS, len(m)) == m
    E = pytest.importorskip('test_stockpatch_emu')
    from unicorn.arm_const import UC_ARM_REG_PC
    u = E.machine(P.iso_exe(isos[0]), exe, str(tmp_path))
    u.mem_write(P.STAGE_BLOBS, m + b'\xAA\xAA\xAA')
    u.mem_write(P.RR_MOVES, struct.pack('<7I', 2, P.STAGE_BASE, P.EXE_LOAD, len(exe), P.STAGE_BLOBS, BLOCK, len(m)))
    u.emu_start(E.PRE_AT, P.EXE_LOAD, count=60_000_000)
    assert u.reg_read(UC_ARM_REG_PC) == P.EXE_LOAD
    assert bytes(u.mem_read(P.EXE_LOAD, len(exe))) == exe
    assert bytes(u.mem_read(BLOCK, len(m) + 3)) == m + bytes(3)                     # exactly len bytes, the tail byte-wise
