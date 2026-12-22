"""R4-g. NEON Viterbi in the unicorn emulator (Cortex-A7, NEON enabled).
   python -I vit_emu.py BUILD_DIR DUMP.bin [--count N]
DUMP — all chain calls from the PC (vit_both.c): {int32 ns, int8 mother[4ns], uint32 crc32(dec), uint8 out[(ns-6+7)/8]}.
Each call: NEON on ARM → dec (crc32) and bits are compared with the expected ones (PC scalar, = model scalar per the R4-a tests).
--count N: on the first N calls of each kind (FIC/MSC) also the scalar on ARM + instruction count (block hook; slow)."""
import struct, sys, zlib
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK
from unicorn.arm_const import *

a = sys.argv[1:]
bdir, inp = a[0], a[1]
ncount = int(a[a.index('--count') + 1]) if '--count' in a else 0
syms = {}
for line in open(bdir + '/vit.syms'):
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
img = open(bdir + '/vit.bin', 'rb').read()
BASE, STK, IO, MAGIC = 0x43800000, 0x47000000, 0x48000000, 0x49000000

def make():
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    from unicorn.arm_const import UC_CPU_ARM_CORTEX_A7
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
    uc.mem_map(BASE, (syms['__bss_end'] - BASE + 0xFFFFF) & ~0xFFFFF)
    uc.mem_write(BASE, img)
    uc.mem_map(STK, 0x10000)
    uc.mem_map(IO, 0x400000)
    uc.mem_map(MAGIC, 0x1000)
    uc.mem_write(MAGIC, struct.pack('<I', 0xeafffffe))
    uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | 0xF00000)
    uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    return uc

def call(uc, fn, *args):
    sp = STK + 0x10000
    if len(args) > 4:
        sp -= 8
        uc.mem_write(sp, struct.pack('<I', args[4]))
    for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
        uc.reg_write(r, v)
    uc.reg_write(UC_ARM_REG_SP, sp)
    uc.reg_write(UC_ARM_REG_LR, MAGIC)
    uc.emu_start(syms[fn], MAGIC)

fast = make()                                     # no hooks — fast run over all calls
call(fast, 'vt_init')
slow = None
cnt, on = [0], [False]
if ncount:
    slow = make()
    def hb(u, ad, size, d):                       # the hook is installed before the first block translation
        if on[0]:
            cnt[0] += size >> 2
    slow.hook_add(UC_HOOK_BLOCK, hb)
    call(slow, 'vt_init')
data = open(inp, 'rb').read()
M, D1, D2, O1, O2 = IO, IO + 0x10000, IO + 0x30000, IO + 0x50000, IO + 0x58000
pos = 0
n = {'fic': 0, 'msc': 0}
steps = {'fic': 0, 'msc': 0}
bad = {'fic': 0, 'msc': 0}
cst = {'fic': 0, 'msc': 0}
ins = {('fic', 0): 0, ('fic', 1): 0, ('msc', 0): 0, ('msc', 1): 0}
cbad = 0
while pos < len(data):
    ns = struct.unpack_from('<i', data, pos)[0]
    nb = (ns - 6 + 7) // 8
    m = data[pos + 4:pos + 4 + 4 * ns]
    crc, = struct.unpack_from('<I', data, pos + 4 + 4 * ns)
    out = data[pos + 8 + 4 * ns:pos + 8 + 4 * ns + nb]
    pos += 8 + 4 * ns + nb
    kind = 'fic' if ns == 774 else 'msc'
    fast.mem_write(M, m)
    call(fast, 'vt_run', M, ns, D2, O2, 1)
    ok = zlib.crc32(bytes(fast.mem_read(D2, 8 * ns))) == crc and bytes(fast.mem_read(O2, nb)) == out
    bad[kind] += not ok
    n[kind] += 1
    steps[kind] += ns
    if slow is not None and cst[kind] < ncount:
        slow.mem_write(M, m)
        for neon, d, o in ((0, D1, O1), (1, D2, O2)):
            on[0] = True
            c0 = cnt[0]
            call(slow, 'vt_run', M, ns, d, o, neon)
            on[0] = False
            ins[(kind, neon)] += cnt[0] - c0
        cbad += slow.mem_read(D1, 8 * ns) != slow.mem_read(D2, 8 * ns) or slow.mem_read(O1, nb) != slow.mem_read(O2, nb)
        cst[kind] += 1
        ins[(kind, 'steps')] = ins.get((kind, 'steps'), 0) + ns
print(f'ARM NEON (A7 emulator) vs PC scalar: FIC calls {n["fic"]} ({steps["fic"]} steps), mismatches {bad["fic"]}; '
      f'MSC calls {n["msc"]} ({steps["msc"]} steps), mismatches {bad["msc"]}')
for kind in ('fic', 'msc'):
    st = ins.get((kind, 'steps'))
    if st:
        x, y = ins[(kind, 0)] / st, ins[(kind, 1)] / st
        print(f'  {kind.upper()}: {cst[kind]} calls, ARM scalar = NEON: {"yes" if not cbad else "NO"}; instructions per step scalar {x:.1f}, NEON {y:.1f} → ×{x / y:.2f}')
sys.exit(1 if sum(bad.values()) or cbad else 0)
