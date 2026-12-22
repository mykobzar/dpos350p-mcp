"""R4-g. Run of the trial A7 image (build/arm/aac_test.bin) in the unicorn emulator (PC, not the device).

  .venv/bin/python -I aac_emu.py BUILD_DIR AUS.bin OUT.pcm [--count N] [--asc HEX]

Counts instructions per AU (basic block hook, ARM mode: size/4) for the first N AUs, per-function profile,
maximum stack depth (the stack is pre-filled with 0xA5) and the arena report. The PCM result is for comparison with the PC (aac_ref cmp).
The unicorn CPU model is Cortex-A7, FPU/NEON enabled (CPACR/FPEXC), as after the app's dsp_fpu_enable().
"""
import bisect, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK
from unicorn.arm_const import *

def main():
    a = sys.argv[1:]
    bdir, aus_fn, out_fn = a[0], a[1], a[2]
    ncount = int(a[a.index('--count') + 1]) if '--count' in a else 0
    asc = bytes.fromhex(a[a.index('--asc') + 1] if '--asc' in a else '2b118a00')
    syms = {}
    funcs = []
    for line in open(bdir + '/aac_test.syms'):
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
            if p[1] in 'tT':
                funcs.append((int(p[0], 16), p[2]))
    funcs.sort()
    faddr = [f[0] for f in funcs]
    img = open(bdir + '/aac_test.bin', 'rb').read()
    BASE = 0x43800000
    end = syms['__bss_end']
    STK, STKSZ = 0x47000000, 0x40000            # 256 KB
    IO, MAGIC = 0x48000000, 0x49000000
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    try:
        from unicorn import UC_CTL_CPU_MODEL  # noqa: F401
        from unicorn.arm_const import UC_CPU_ARM_CORTEX_A7
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
    except Exception as e:
        print('default CPU model:', e)
    uc.mem_map(BASE, (end - BASE + 0xFFFFF) & ~0xFFFFF)
    uc.mem_write(BASE, img)
    uc.mem_map(STK, STKSZ)
    uc.mem_write(STK, b'\xa5' * STKSZ)
    uc.mem_map(IO, 0x100000)
    uc.mem_map(MAGIC, 0x1000)
    uc.mem_write(MAGIC, struct.pack('<I', 0xeafffffe))
    uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | 0xF00000)
    uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    cnt = [0]
    prof = {}
    counting = [False]

    def hb(u, addr, size, ud):
        if counting[0]:
            n = size >> 2
            cnt[0] += n
            prof[addr] = prof.get(addr, 0) + n
    uc.hook_add(UC_HOOK_BLOCK, hb)

    def call(fn, *args):
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_SP, STK + STKSZ)
        uc.reg_write(UC_ARM_REG_LR, MAGIC)
        try:
            uc.emu_start(syms[fn], MAGIC)
        except Exception:
            pc = uc.reg_read(UC_ARM_REG_PC)
            i = bisect.bisect_right(faddr, pc) - 1
            print(f'fault in {fn}: pc {pc:08x} ({funcs[i][1]}), sp {uc.reg_read(UC_ARM_REG_SP):08x}, lr {uc.reg_read(UC_ARM_REG_LR):08x}')
            raise
        return uc.reg_read(UC_ARM_REG_R0)

    A_ASC, A_RC, A_AU, A_FL, A_OUT, A_ST = IO, IO + 0x100, IO + 0x1000, IO + 0x200, IO + 0x10000, IO + 0x300
    uc.mem_write(A_ASC, asc)
    if '--arena-limit' in a:                       # failure check: expect code 200 (AAC_DAB_E_ARENA), then 202
        call('aac_t_limit', int(a[a.index('--arena-limit') + 1]))
    r = call('aac_t_open', A_ASC, len(asc), A_RC)
    rate, ch = struct.unpack('<II', uc.mem_read(A_RC, 8))
    print(f'open: {r} ({rate} Hz, {ch} ch.)')
    data = open(aus_fn, 'rb').read()
    pos, k, ok = 0, 0, 0
    per = []
    errs = {}
    fo = open(out_fn, 'wb')
    t0 = time.time()
    while pos + 2 <= len(data):
        n = data[pos] | data[pos + 1] << 8
        au = data[pos + 2:pos + 2 + n]
        pos += 2 + n
        uc.mem_write(A_AU, au)
        counting[0] = k < ncount
        c0 = cnt[0]
        ns = call('aac_t_decode', A_AU, n, A_OUT, A_FL)
        fl = struct.unpack('<I', uc.mem_read(A_FL, 4))[0] & 0xff
        if fl and fl not in errs:
            errs[fl] = k
        if counting[0]:
            per.append(cnt[0] - c0)
        if ns:
            ok += 1
            fo.write(bytes(uc.mem_read(A_OUT, 2 * ns)))
        k += 1
    fo.close()
    call('aac_t_stats', A_ST)
    st = struct.unpack('<8I', uc.mem_read(A_ST, 32))
    stk = bytes(uc.mem_read(STK, STKSZ))
    used = STKSZ - next(i for i in range(STKSZ) if stk[i] != 0xa5)
    print(f'AU {ok}/{k} with PCM in {time.time() - t0:.1f} s of emulation; error codes (code: first AU): {errs}')
    print(f'arena {st[0]} B: HWM {st[1]} B, peak in use {st[3]} B, in use {st[2]} B ({st[5]} blocks), allocations {st[4]}, failures {st[6]}')
    print(f'stack: decoder own stack (aac_stack) {st[7]} B; caller stack {used} B (including the aac_t_decode call)')
    if per:
        steady = per[1:] if len(per) > 1 else per
        mean = sum(steady) / len(steady)
        print(f'instructions per AU (AU 1..{len(per) - 1}, excluding the first): mean {mean:.0f}, min {min(steady)}, max {max(steady)}; '
              f'AU 0 (with SBR initialisation): {per[0]}')
        tot = {}
        for addr, n in prof.items():
            i = bisect.bisect_right(faddr, addr) - 1
            name = funcs[i][1] if i >= 0 else '?'
            tot[name] = tot.get(name, 0) + n
        allc = sum(tot.values())
        print('profile (functions, % of instructions):')
        for name, n in sorted(tot.items(), key=lambda x: -x[1])[:15]:
            print(f'  {100 * n / allc:5.1f}  {name}')

main()
