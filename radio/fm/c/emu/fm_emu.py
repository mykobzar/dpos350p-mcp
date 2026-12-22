"""R4-g. Runs trial images of fm/c in the unicorn emulator (Cortex-A7 model, FPU/NEON enabled). Not the device.
  kt   BUILD            — fm_dsp kernels: NEON against the scalar copy (bit-exact / max difference), instructions per call
  run  IMAGE IQ.bin FS NHB STEREO OUT_PREFIX [--count N]
                        — the fm_rx chain (fe_main.c) on the whole IQ.bin → OUT.aud/.mpx/.res (as fe_host on PC);
                          --count N: separately the first N samples with a block hook → instructions per second of signal + profile."""
import bisect, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK
from unicorn.arm_const import *

BASE, STK, STKSZ, IO, MAGIC = 0x43800000, 0x47000000, 0x40000, 0x48000000, 0x4f000000
IOSZ = 0x6000000

class Img:
    def __init__(self, stem, hook=False):
        self.syms, self.funcs = {}, []
        for line in open(stem + '.syms'):
            p = line.split()
            if len(p) == 3:
                self.syms[p[2]] = int(p[0], 16)
                if p[1] in 'tT':
                    self.funcs.append((int(p[0], 16), p[2]))
        self.funcs.sort()
        self.faddr = [f[0] for f in self.funcs]
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        from unicorn.arm_const import UC_CPU_ARM_CORTEX_A7
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A7)
        uc.mem_map(BASE, (self.syms['__bss_end'] - BASE + 0xFFFFF) & ~0xFFFFF)
        uc.mem_write(BASE, open(stem + '.bin', 'rb').read())
        uc.mem_map(STK, STKSZ)
        uc.mem_map(IO, IOSZ)
        uc.mem_map(MAGIC, 0x1000)
        uc.mem_write(MAGIC, struct.pack('<I', 0xeafffffe))
        uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | 0xF00000)
        uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.uc, self.cnt, self.on, self.prof = uc, [0], [False], {}
        if hook:
            def hb(u, a, size, d):
                if self.on[0]:
                    n = size >> 2
                    self.cnt[0] += n
                    self.prof[a] = self.prof.get(a, 0) + n
            uc.hook_add(UC_HOOK_BLOCK, hb)

    def call(self, fn, *args, count=False):
        uc = self.uc
        sp = STK + STKSZ
        extra = args[4:]
        if extra:
            sp -= 4 * len(extra)
            sp &= ~7
            uc.mem_write(sp, struct.pack('<%dI' % len(extra), *extra))
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, MAGIC)
        self.on[0] = count
        c0 = self.cnt[0]
        uc.emu_start(self.syms[fn], MAGIC)
        self.on[0] = False
        return uc.reg_read(UC_ARM_REG_R0), self.cnt[0] - c0

    def profile(self, top=12):
        tot = {}
        for a, n in self.prof.items():
            i = bisect.bisect_right(self.faddr, a) - 1
            nm = self.funcs[i][1] if i >= 0 else '?'
            tot[nm] = tot.get(nm, 0) + n
        s = sum(tot.values()) or 1
        return [(nm, 100 * n / s) for nm, n in sorted(tot.items(), key=lambda x: -x[1])[:top]]

def kt(build):
    im = Img(build + '/kt')                       # no hook — fast
    ih = Img(build + '/kt', hook=True)            # with hook — instruction counting only
    names = ['fm_dot16', 'fm_dot16x2', 'fm_fir_run ch1', 'fm_fir_run ch2', 'fm_fir_run hb', 'fm_fir16_blk']
    for extreme in (0, 1):
        im.uc.mem_write(IO, b'\0' * 72)
        im.call('kt_run', IO, extreme, 4000)
        im.call('kt_blk', IO, extreme, 1000)
        r = struct.unpack('<18I', im.uc.mem_read(IO, 72))
        print(f'kernels, data {"extreme (full int16, overflow past 2^31)" if extreme else "real (Σ|h| ≤ 1)"}:')
        for k in range(6):
            print(f'  {names[k]:16s} calls {r[k]:5d}, not bit-exact {r[6 + k]}, max |Δ| {r[12 + k]}')
    print('ARM instructions per call (scalar → NEON):')
    for which, n in ((0, 15), (0, 63), (0, 65), (0, 104), (1, 31), (1, 63)):
        _, a = ih.call('kt_one', which, n, 0, count=True)
        _, b = ih.call('kt_one', which, n, 1, count=True)
        print(f'  {names[which]:10s} n={n:3d}: {a:5d} → {b:4d}  (×{a / b:.2f})')

def run(image, iqf, fs, nhb, st, pref, count):
    data = open(iqf, 'rb').read()
    n = len(data) // 4
    A_IQ, A_AUD, A_MPX, A_RES, A_G = IO, IO + 0x1000000, IO + 0x2000000, IO + 0x5f00000, IO + 0x5f01000
    acap, mcap = n // 4 + 100000, n
    assert len(data) <= 0x1000000 and acap * 4 <= 0x1000000 and mcap * 2 <= 0x3000000
    im = Img(image)
    im.uc.mem_write(A_IQ, data)
    r, _ = im.call('fe_init', fs, nhb, st)
    assert r == 0, 'fe_init'
    t0 = time.time()
    na, _ = im.call('fe_run', A_IQ, n, A_AUD, acap, A_MPX, mcap, A_G)
    mg = struct.unpack('<I', im.uc.mem_read(A_G, 4))[0]
    im.call('fe_result', A_RES)
    nch = 2 if st else 1
    open(pref + '.aud', 'wb').write(bytes(im.uc.mem_read(A_AUD, 2 * na * nch)))
    open(pref + '.mpx', 'wb').write(bytes(im.uc.mem_read(A_MPX, 2 * mg)))
    open(pref + '.res', 'wb').write(bytes(im.uc.mem_read(A_RES, 152)))
    pi = struct.unpack('<i', im.uc.mem_read(A_RES, 4))[0]
    print(f'{image.split("/")[-1]}: audio {na}, MPX {mg}, PI {pi & 0xffff:04X}, {time.time() - t0:.0f} s of emulation')
    if count:
        ih = Img(image, hook=True)
        m = min(count, n)
        ih.uc.mem_write(A_IQ, data[:4 * m])
        ih.call('fe_init', fs, nhb, st)
        _, c = ih.call('fe_run', A_IQ, m, A_AUD, acap, A_MPX, mcap, A_G, count=True)
        sec = m / fs
        print(f'  instructions: {c} per {m} samples ({sec:.3f} s of signal) → {c / sec / 1e6:.1f} M/s; profile: ' +
              ', '.join(f'{nm} {p:.1f}' for nm, p in ih.profile(10)))

if __name__ == '__main__':
    a = sys.argv[1:]
    if a[0] == 'kt':
        kt(a[1])
    else:
        count = int(a[a.index('--count') + 1]) if '--count' in a else 0
        run(a[1], a[2], int(a[3]), int(a[4]), int(a[5]), a[6], count)
