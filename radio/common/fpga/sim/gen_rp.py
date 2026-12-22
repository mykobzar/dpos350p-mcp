"""Vectors for the testbench of the RADIO-specific part (tb_rad.v): long sets from the same reference ddc.run_R and the same scenarios as
common/model/vectors (vectors.py: scenario, edge_input, rfsig.pack_w128) — an IQ frame = 1 532 samples, the model/vectors sets are shorter.

Run: python3 -I gen_rp.py <dir>
Writes to <dir> (not to common/model): <name>_in.hex (one w128 word per line, byte 15 on the left), <name>_exp.txt (per sample: oI oQ sat —
sat = 1 if before saturation I or Q is outside −32768…32767), <name>_cfg.vh (FTW, PHI0, KV, R2, S, NW, NO).
Link to the common/model/vectors vectors (bit for bit): the first outputs of dabL = dab_out.txt, fmL = fm_out.txt (same input — a prefix) —
checked here, a mismatch is a failure.
Sets: dabL — DAB 7B, fs 848, R2 8, S 9, 8 blocks; fmL — FM 94.4 MHz, fs 873.6, R2 48, S 20, 1 block; e4 — edges (full scale,
square wave, random codes, silence), ftw 2^31, R2 4, S 0 (saturation), 6 blocks.
"""
import os
import sys

sys.dont_write_bytecode = True
H = os.path.dirname(os.path.abspath(__file__))
MD = os.path.join(H, '..', '..', 'model')
sys.path.insert(0, MD)
import numpy as np  # noqa: E402
import ddc  # noqa: E402
import rfsig  # noqa: E402
import vectors  # noqa: E402

NSMP = 1532
O = sys.argv[1]
os.makedirs(O, exist_ok=True)


def write(name, x, c, ref=None, dg=None):
    out, st = ddc.run_R(x, c, stages=True) if dg is None else ddc.run_RG(x, c, dg, stages=True)
    lim = 1 << 15
    rI, rQ = ddc.rshift_round(st['y2I'], c.S), ddc.rshift_round(st['y2Q'], c.S)
    sat = ((rI < -lim) | (rI >= lim) | (rQ < -lim) | (rQ >= lim)).astype(int)
    oI, oQ = st['oI'].astype(int), st['oQ'].astype(int)
    if ref is not None:                                      # prefix against common/model/vectors
        r = np.loadtxt(os.path.join(MD, 'vectors', ref), dtype=np.int64, comments='#')
        n = len(r)
        assert np.array_equal(r[:, 2], oI[:n]) and np.array_equal(r[:, 3], oQ[:n]), f'{name}: prefix is not equal to {ref}'
        print(f'{name}: first {n} outputs = {ref} bit for bit')
    w = rfsig.pack_w128(x.ravel(), ch1=((np.arange(x.size) * 7) % 256 - 128), P=c.P)
    with open(os.path.join(O, f'{name}_in.hex'), 'w') as f:
        f.writelines(''.join(f'{b:02x}' for b in row[::-1]) + '\n' for row in w)
    with open(os.path.join(O, f'{name}_exp.txt'), 'w') as f:
        f.writelines(f'{a} {b} {s}\n' for a, b, s in zip(oI, oQ, sat))
    K = [((k * c.ftw) & ddc.M32) >> 16 for k in range(c.P)]
    with open(os.path.join(O, f'{name}_cfg.vh'), 'w') as f:
        f.write(f'// {name} (gen_rp.py)\n')
        f.write(f"localparam [31:0] FTW = 32'd{c.ftw};\nlocalparam [31:0] PHI0 = 32'd{c.phi0};\n")
        f.write('localparam [127:0] KV = {%s};\n' % ', '.join("16'd%d" % K[k] for k in reversed(range(8))))
        f.write(f'localparam integer R2 = {c.R2};\nlocalparam integer S = {c.S};\n')
        f.write(f'localparam integer NW = {x.shape[0]};\nlocalparam integer NO = {len(oI)};\n')
        f.write(f'localparam integer GAIN = {0 if dg is None else 1};\n')
        f.write('localparam [35:0] DG = {%s};\n' % ', '.join("9'h%03x" % (d & 0x1FF) for d in reversed(dg or [0, 0, 0, 0])))
    print(f'{name}: words {x.shape[0]}, samples {len(oI)} ({len(oI) / NSMP:.2f} blocks), saturated {sat.sum()}, '
          f'R2 {c.R2} S {c.S} ftw {c.ftw}')


fs = 848.0
x = vectors.scenario(fs, 190.64e6, 'dab')[: 8 * (8 * NSMP * 8 + 64)].reshape(-1, 8)
write('dabL', x, ddc.CfgR(ftw=ddc.ftw_of(190.64e6, fs / 2 * 1e6), R2=8, S=9), 'dab_out.txt')
fs, fc = 873.6, 94.4e6
x = vectors.scenario(fs, fc, 'fm')[: 8 * (48 * NSMP + 64)].reshape(-1, 8)
write('fmL', x, ddc.CfgR(ftw=ddc.ftw_of(fc, fs / 2 * 1e6), R2=48, S=20), 'fm_out.txt')
write('e4', vectors.edge_input(4 * NSMP * 6 + 64), ddc.CfgR(ftw=1 << 31, R2=4, S=0))
# R3-b round 4: variant RG (GAIN = 1) — DAB with lane corrections (ddc.run_RG), 3 blocks
fs = 848.0
x = vectors.scenario(fs, 190.64e6, 'dab')[: 8 * (8 * NSMP * 3 + 64)].reshape(-1, 8)
write('dabG', x, ddc.CfgR(ftw=ddc.ftw_of(190.64e6, fs / 2 * 1e6), R2=8, S=9), dg=[255, -256, 200, -200])
