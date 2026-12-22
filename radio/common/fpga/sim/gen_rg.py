"""Vectors of variant RG (CH2 lane gain correction, ddc.run_RG) for tb_ddc.v — with the same reference and scenarios as model/vectors.py.
Run: python3 -I gen_rg.py <dir>   (writes to <dir>, not to common/model/vectors)
Sets: rgdab (DAB, R2 8, S 9; d = 255 −256 200 −200), rgedge2 (edges, R2 13, S 4; d = +61 −37 +12 −90 ≈ +1.5/−0.9/+0.3/−2.2 %), rgedge (edges, R2 4, S 0; d = 255, −256, 1, −1 —
range edges and saturation of x' at full scale), rgzero (FM, d = 0: must match fm_out.txt of variant R — checked here)."""
import json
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

O = sys.argv[1]
os.makedirs(O, exist_ok=True)


def write(name, x, c, dg, ref=None):
    out, st = ddc.run_RG(x, c, dg, stages=True)
    if ref:
        r = np.loadtxt(os.path.join(MD, 'vectors', ref), dtype=np.int64, comments='#')
        assert np.array_equal(r[:, 2], st['oI'][:len(r)]) and np.array_equal(r[:, 3], st['oQ'][:len(r)]), name
        print(f'{name}: d = 0 → output = {ref} (variant R) bit for bit')
    w = rfsig.pack_w128(x.ravel(), ch1=((np.arange(x.size) * 7) % 256 - 128), P=c.P)
    K = [((k * c.ftw) & ddc.M32) >> 16 for k in range(c.P)]
    cfg = dict(note=name, P=c.P, ftw=c.ftw, phi0=c.phi0, K=K, abits=c.abits, amp=c.amp, D1=c.D1, N1=c.N1, D2=c.D2,
               bias1=c.bias1, N2=c.N2, R2=c.R2, S=c.S, OB=c.OB, nwords=int(x.shape[0]), nout=int(len(out)), dg=list(dg))
    json.dump(cfg, open(os.path.join(O, f'{name}_cfg.json'), 'w'))
    with open(os.path.join(O, f'{name}_in.hex'), 'w') as f:
        f.writelines(''.join(f'{b:02x}' for b in row[::-1]) + '\n' for row in w)
    with open(os.path.join(O, f'{name}_stage.txt'), 'w') as f:
        f.write('# t y1I y1Q vI vQ\n')
        f.writelines(f'{t} {a} {b} {cc} {d}\n' for t, (a, b, cc, d) in enumerate(zip(st['y1I'], st['y1Q'], st['vI'], st['vQ'])))
    with open(os.path.join(O, f'{name}_out.txt'), 'w') as f:
        f.write('# n t oI oQ\n')
        f.writelines(f'{n} {c.R2 * n + c.R2 - 1} {int(a)} {int(b)}\n' for n, (a, b) in enumerate(zip(st['oI'], st['oQ'])))
    xg = ddc.lane_gain(x, dg)
    print(f'{name}: words {x.shape[0]}, outputs {len(out)}, x samples changed by the correction {int((xg != x).sum())}, '
          f'saturated x\' {int(((xg == 127) | (xg == -128)).sum() - ((x == 127) | (x == -128)).sum())}')


fs = 848.0
x = vectors.scenario(fs, 190.64e6, 'dab')[: 8 * 4096].reshape(-1, 8)
write('rgdab', x, ddc.CfgR(ftw=ddc.ftw_of(190.64e6, fs / 2 * 1e6), R2=8, S=9), [255, -256, 200, -200])
write('rgedge2', vectors.edge_input(1024), ddc.CfgR(ftw=0x40000000 + 12345, R2=13, S=4), [61, -37, 12, -90])
write('rgedge', vectors.edge_input(1024), ddc.CfgR(ftw=1 << 31, R2=4, S=0), [255, -256, 1, -1])
fs, fc = 873.6, 94.4e6
x = vectors.scenario(fs, fc, 'fm')[: 8 * 6144].reshape(-1, 8)
write('rgzero', x, ddc.CfgR(ftw=ddc.ftw_of(fc, fs / 2 * 1e6), R2=48, S=20), [0, 0, 0, 0], ref='fm_out.txt')
