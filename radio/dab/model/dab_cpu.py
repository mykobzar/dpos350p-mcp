"""CPU cost model for the C port (Cortex-A7 1152 MHz, NEON). Operation counts per second from the Mode I
numbers; cycles/op are assumptions (marked in 01_model.md). Also times faad2 on this PC for real AUs."""
import os
import sys, time, platform
import numpy as np
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '.')))
import dab_std as S, dab_ofdm as O, dab_plus as P, dab_run as R

F_CPU = 1152e6
FPS = 1 / 0.096                                     # frames per second


def table(nfft_sel, rate=88, cu=66):
    fic_steps = 4 * (768 + 6) * FPS                  # Viterbi trellis steps / s
    msc_steps = (24 * rate + 6) / 0.024
    rows = [  # block, ops/s, cycles/s scalar-ish, cycles/s NEON, note
        ('int16->float, |x|^2 null detector, CP corr', 2.048e6 * 8, 2.048e6 * 6, 2.048e6 * 3, 'all samples'),
        ('FFT 2048 (5 N log2N) all 76 symbols', 76 * 112640 * FPS, 76 * 300e3 * FPS, 76 * 150e3 * FPS, 'without saving'),
        (f'FFT 2048, selective ({nfft_sel}/frame)', nfft_sel * 112640 * FPS, nfft_sel * 300e3 * FPS, nfft_sel * 150e3 * FPS, 'FIC + 1 service'),
        ('CFO NCO + SCO ramp + D-QPSK + freq. deint.', nfft_sel * (2048 * 6 + 1536 * 14) * FPS,
         nfft_sel * 40e3 * FPS, nfft_sel * 15e3 * FPS, 'per FFT symbol'),
        ('Viterbi K=7 FIC + MSC', (fic_steps + msc_steps) * 420, (fic_steps + msc_steps) * 420,
         (fic_steps + msc_steps) * 80, f'{(fic_steps + msc_steps) / 1e3:.0f} k steps/s'),
        ('depuncture, time deint. 16 CIF, PRBS', (64 * cu * 4 * 4 * FPS + 3 * 3072 * FPS) * 6,
         (64 * cu * 4 * 4 * FPS + 3 * 3072 * FPS) * 6, (64 * cu * 4 * 4 * FPS + 3 * 3072 * FPS) * 3, 'per coded bit'),
        ('RS(120,110) + CRC + firecode', rate / 8 * 120 * 10 * 5 / 0.12 + 3e5, 1e6, 1e6, 'syndromes only if clean'),
    ]
    return rows


def faad_time():
    x = O.load(); acq = O.acquire(x)
    sc = dict(start=552, size=66, opt=0, level=2)
    soft, _, _ = O.demod_frames(x, acq, syms=P.needed_symbols(552, 66))
    aus = []
    _, hdr = R.decode_service(soft, sc, None, None, aus)
    dec = P.AAC(bytes.fromhex(hdr['asc']))
    t = time.process_time()
    n = sum(dec.decode(au)[0] is not None for au in aus)
    dt = time.process_time() - t
    return len(aus), n, dt, len(aus) * 0.040


if __name__ == '__main__':
    services = {'hr1 MH': (0, 66), 'hr1 NH': (66, 66), 'hr1 RM': (156, 66), 'hr3 NH': (222, 66), 'hr3 MH': (288, 66),
                'hr3 RM': (354, 66), 'hr4 MH': (420, 66), 'hr4 NH': (486, 66), 'hr4 RM': (552, 66), 'hr2': (618, 102),
                'DASDING': (720, 66), 'hr INFO': (786, 66)}
    for k, (a, n) in services.items():
        syms = P.needed_symbols(a, n)
        need = sorted(set(syms) | {l - 1 for l in syms})
        print(f'{k:8s} CU {a:3d}+{n:3d}: FFT/frame {len(need):2d}  symbols {need}')
    for name, ops, cyc, cyc_neon, note in table(16):
        print(f'{name:45s} {ops / 1e6:8.1f} Mop/s  {cyc / F_CPU * 100:5.1f} % scalar  {cyc_neon / F_CPU * 100:5.1f} % NEON  ({note})')
    na, n, dt, audio_s = faad_time()
    print(f'faad2 2.11.4 float on {platform.processor() or platform.machine()}: {n}/{na} AUs, {dt:.3f} s CPU for '
          f'{audio_s:.1f} s audio -> {dt / audio_s * 100:.2f} % of one PC core')
