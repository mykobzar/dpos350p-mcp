"""R4-e. The dab_pipe chain on A7 in the emulator (unicorn 2.1.4, Cortex-A7 model, FPU/NEON enabled as after dsp_fpu_enable()).
Not the device. Instruction count — basic block hook (ARM, size/4), as in fm/c/emu/fm_emu.py and dab/aac/test/aac_emu.py.

  python -I pipe_emu.py BUILD RAD FS R2 OUT [--sec S] [--sid HEX] [--flags F] [--hash N]
    BUILD — dab/pipe/build/emu (pipe_emu.bin/.syms); RAD — RADIO frames (mkradio); OUT — output prefix:
    OUT.pcm (mono 48 kHz, what dab_pipe_audio_read returned), OUT.units (kind, flags, instructions — for each call).
    flags: bit 0 — clock correction in the resampler, bit 1 — the same in the audio (default 1: audio without ppm resampling → comparison with the PC).
    --hash N: hash of the resampler outputs over the first N frames (compare with `t_pipe rshash`).
Each t_frame call (frame) and t_work call (one unit of work) is counted separately → the largest work per call."""
import bisect, random, struct, sys, time
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_BLOCK
from unicorn.arm_const import *

BASE, STK, STKSZ, IO, MAGIC = 0x43800000, 0x47000000, 0x40000, 0x48000000, 0x4f000000
KIND = {0: 'IDLE', 1: 'DAB', 2: 'AAC', 3: 'OPEN', 4: 'RESET'}


class Img:
    def __init__(self, stem):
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
        uc.mem_write(STK, b'\xa5' * STKSZ)
        uc.mem_map(IO, 0x200000)
        uc.mem_map(MAGIC, 0x1000)
        uc.mem_write(MAGIC, struct.pack('<I', 0xeafffffe))
        uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | 0xF00000)
        uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.uc, self.cnt, self.prof, self.h = uc, [0], {}, None
        cnt, prof = self.cnt, self.prof

        def hb(u, a, size, d):
            n = size >> 2
            cnt[0] += n
            prof[a] = prof.get(a, 0) + n
        self.hb = hb

    def hook(self, on):
        """the block hook is installed only for counted calls (otherwise emulation is ~7 times slower); unicorn inserts the hook
        at translation time — after a change the translation cache is flushed"""
        if on and self.h is None:
            self.h = self.uc.hook_add(UC_HOOK_BLOCK, self.hb)
            self.uc.ctl_flush_tb()
        elif not on and self.h is not None:
            self.uc.hook_del(self.h)
            self.h = None
            self.uc.ctl_flush_tb()

    def call(self, fn, *args, count=True):
        uc = self.uc
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            uc.reg_write(r, v & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_SP, STK + STKSZ)
        uc.reg_write(UC_ARM_REG_LR, MAGIC)
        if count:
            self.hook(True)
        c0 = self.cnt[0]
        try:
            uc.emu_start(self.syms[fn], MAGIC)
        except Exception:
            pc = uc.reg_read(UC_ARM_REG_PC)
            i = bisect.bisect_right(self.faddr, pc) - 1
            print(f'fault in {fn}: pc {pc:08x} ({self.funcs[i][1]})')
            raise
        return uc.reg_read(UC_ARM_REG_R0), (self.cnt[0] - c0) if count else 0

    def profile(self, top=14):
        tot = {}
        for a, n in self.prof.items():
            i = bisect.bisect_right(self.faddr, a) - 1
            nm = self.funcs[i][1] if i >= 0 else '?'
            tot[nm] = tot.get(nm, 0) + n
        s = sum(tot.values()) or 1
        return [(nm, 100 * n / s) for nm, n in sorted(tot.items(), key=lambda x: -x[1])[:top]]


def flags_str(w):
    f = [('FIC', 0x100), ('CIF', 0x200), ('SF', 0x400), ('frame end', 0x800), ('AU', 0x1000), ('PRS', 0x2000)]
    return '+'.join(n for n, b in f if w & b)


def main():
    a = sys.argv[1:]
    bdir, rad, fs, r2, out = a[0], a[1], int(float(a[2])), int(a[3]), a[4]
    opt = lambda k, d: type(d)(a[a.index(k) + 1]) if k in a else d
    sec, sid, flags, nhash = opt('--sec', 1e9), int(opt('--sid', 'D864'), 16), opt('--flags', 1), opt('--hash', 0)
    im = Img(bdir + '/pipe_emu')
    fo = fs / (16.0 * r2)
    tblk = 1532.0 / fo
    r, c_init = im.call('t_init', fs, r2, sid, flags)
    sz, _ = im.call('t_sizeof', count=False)
    print(f'image: dab_pipe_t {sz} bytes; t_init (dab_pipe_init + select): {c_init / 1e6:.2f} M instructions, select → {r}')
    # NEON resampling kernel against the scalar one (int16 extreme values)
    random.seed(5)
    n = 300
    x = [random.choice((-32768, 32767, random.randint(-32768, 32767))) for _ in range(2 * (n + 32))]
    im.uc.mem_write(IO, struct.pack('<%dh' % len(x), *x))
    im.hook(False)
    bad, _ = im.call('t_rs_check', IO, n, count=False)
    im.prof.clear()                            # profile — stream only
    print(f'dp_rs_dot NEON vs scalar: {n} windows × 257 phases, mismatches {bad}')
    f = open(rad, 'rb')
    units = []                     # (t, kind|flags, instr)
    fr_cnt = []
    pcm = bytearray()
    nfr, t_aud, h = 0, 0.0, 0
    t0 = time.time()
    A_FR, A_AUD, A_ST = IO + 0x10000, IO + 0x20000, IO + 0x30000
    tick, T, k_fr = 1e-3, 0.0, 16                 # main loop every 1 ms; frame instructions counted on every 16th frame
    while True:
        T += tick
        eof = False
        while nfr * tblk <= T:
            b = f.read(6144)
            if len(b) < 6144 or nfr * tblk > sec:
                eof = True
                break
            im.uc.mem_write(A_FR, b)
            if nfr < nhash:
                im.hook(False)
                h, _ = im.call('t_rs_hash', A_FR, count=False)
            cnt = nfr % k_fr == 0
            im.hook(cnt)
            _, c = im.call('t_frame', A_FR, count=cnt)
            if cnt:
                fr_cnt.append(c)
            nfr += 1
        if eof:
            break
        im.hook(True)
        while True:
            w, c = im.call('t_work')
            if w & 0xff == 0:
                if c:
                    units.append((T, 0, c))
                break
            units.append((T, w, c))
        if T >= t_aud:                         # the app takes audio every 5 ms
            t_aud = T + 5e-3
            im.hook(False)
            k, _ = im.call('t_read', A_AUD, 8192, count=False)
            pcm += im.uc.mem_read(A_AUD, 2 * k)
        if nfr // 5800 != (nfr - 3) // 5800:
            print(f'  {T:.1f} s of signal, {time.time() - t0:.0f} s of emulation', flush=True)
    im.hook(False)
    if nhash:
        print(f'A7 resampler hash ({min(nhash, nfr)} frames): {h:08x}')
    # status, then select and reset (retune) — separately
    im.hook(False)
    im.call('t_status', A_ST, count=False)
    st = im.uc.mem_read(A_ST, 160)
    r, c_sel = im.call('t_select', sid)
    im.hook(False)
    im.call('t_retune', count=False)
    w, c_reset = im.call('t_work')
    stack = next(i for i in range(0, STKSZ, 4) if im.uc.mem_read(STK + i, 4) != b'\xa5\xa5\xa5\xa5')
    open(out + '.pcm', 'wb').write(pcm)
    with open(out + '.units', 'w') as fu:
        for t, w, c in units:
            fu.write(f'{t:.6f} {w:#x} {c}\n')
    dur = T
    print(f'signal {dur:.2f} s, frames {nfr}, emulation {time.time() - t0:.0f} s; audio {len(pcm) // 2} smp. → {out}.pcm')
    fr_mean = sum(fr_cnt) / len(fr_cnt)
    tot = fr_mean * nfr + sum(c for _, _, c in units)
    print(f'\nframe (dab_pipe_frame: parsing + resampling ≈ {1532 / (fo / 2.048e6):.0f} outputs; counted on {len(fr_cnt)} of {nfr}): '
          f'mean {fr_mean:.0f}, max {max(fr_cnt)} instructions; total {fr_mean * nfr / dur / 1e6:.1f} M/s')
    print('dab_pipe_work units by kind (instructions): count, mean, max; M instructions/s of signal')
    for k in (1, 2, 3, 0):
        cs = [c for _, w, c in units if (w & 0xff) == k]
        if cs:
            print(f'  {KIND[k]:5s} {len(cs):6d}  {sum(cs) / len(cs):10.0f}  {max(cs):9d}   {sum(cs) / dur / 1e6:6.2f}')
    print('  DAB by flags (max / mean):')
    groups = {}
    for _, w, c in units:
        if w & 0xff == 1:
            groups.setdefault(flags_str(w) or 'symbol', []).append(c)
    for g, cs in sorted(groups.items(), key=lambda x: -max(x[1])):
        print(f'    {g:28s} {len(cs):6d}  max {max(cs):9d}  mean {sum(cs) / len(cs):9.0f}')
    top = sorted(units, key=lambda u: -u[2])[:8]
    print('  heaviest calls: ' + '; '.join(f'{t:.2f} s {KIND[w & 0xff]} {flags_str(w)} {c}' for t, w, c in top))
    print(f'  t_select (programme change, app call): {c_sel} instructions; reset (retune, RESET unit): {c_reset} instructions')
    print(f'\ntotal {tot / dur / 1e6:.1f} M instructions/s of signal (frames + work); at 1152 MHz: CPI 1.0 → {tot / dur / 1152e6 * 100:.1f} %, '
          f'CPI 1,5 → {tot / dur * 1.5 / 1152e6 * 100:.1f} %')
    # largest work per 1 ms of signal (frames + units, if the app does everything at once)
    win = {}
    for t, w, c in units:
        win[int(t * 1000)] = win.get(int(t * 1000), 0) + c
    print(f'largest unit work in one 1 ms main loop tick (all in a row): {max(win.values())} instructions '
          f'(+ frames ≈ {fr_mean * tblk ** -1 * 1e-3:.0f} instructions)')
    print(f'caller stack (main): {STKSZ - stack} bytes')
    print('profile (% of instructions): ' + ', '.join(f'{nm} {p:.1f}' for nm, p in im.profile(16)))
    fr_, = struct.unpack_from('<I', st, 0)
    rdrop, syncf = struct.unpack_from('<2I', st, 52)
    cfo, sco, snr = struct.unpack_from('<3f', st, 64)
    au_in, au_drop, au_dec, au_err = struct.unpack_from('<4I', st, 76)
    print(f'A7 status: RADIO frames {fr_}, did not fit into the ring {rdrop}, DAB frames {syncf}, CFO {cfo:+.1f} Hz, clock {sco:+.3f} ppm, '
          f'SNR {snr:.1f} dB; AU accepted {au_in}, dropped {au_drop}, decoded {au_dec}, errors {au_err}')


if __name__ == '__main__':
    main()
