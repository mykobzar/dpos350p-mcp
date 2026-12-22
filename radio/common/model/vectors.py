"""Test vectors for the Verilog testbench (R3): input — w128 words, output — stages of variant R, bit-exact.
Run: python3 -I radio/common/model/vectors.py
Writes vectors/<name>_{cfg.json,in.hex,stage.txt,out.txt} and vectors/all.npz. Format — README.md.
"""
import json
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import numpy as np  # noqa: E402
import ddc  # noqa: E402
import rfsig  # noqa: E402

OUT = os.path.join(HERE, "vectors")
N = 786432


def scenario(fs, fc, kind):
    fs_in = fs / 2 * 1e6
    b = rfsig.Band(fs_in, N, seed=21)
    for f, lv in ((88.2, -30), (91.5, -25), (98.3, -25), (101.3, -30)):
        b.fm(f * 1e6, lv)
    b.block(190.64e6, 1.536e6, -30)
    b.block(666e6, 7.61e6, -15)
    if kind == "fm":
        b.fm(fc + 1.1e6, -20)
        b.fm(fc, -45)
    return b.sample(rfsig.Lanes.make())


def edge_input(nw, P=8):
    """Edges: full scale (codes 0/255), square wave, random codes, silence (-128..127 after inversion)."""
    r = np.random.default_rng(5)
    x = np.empty((nw, P), np.int64)
    q = nw // 4
    x[:q] = np.where((np.arange(q * P) // 3) % 2, 127, -128).reshape(q, P)
    x[q:2 * q] = r.integers(-128, 128, (q, P))
    x[2 * q:3 * q] = 0
    x[3 * q:] = np.where(np.arange((nw - 3 * q) * P) % 2, 127, -128).reshape(-1, P)
    return x


def write(name, x, c: ddc.CfgR, note):
    out, st = ddc.run_R(x, c, stages=True)
    # self-checks: CIC1 stages = convolution; CIC2 modulo 2^W2 = exact result
    u = (st["pI"] >> c.D1).ravel()
    assert np.array_equal(ddc.cic1_cascade(u, c.P, c.N1), st["y1I"])
    assert np.array_equal(ddc.cic2_hw(st["vI"], c.R2, c.N2, c.widths["cic2_acc"]), st["y2I"])
    w = rfsig.pack_w128(x.ravel(), ch1=((np.arange(x.size) * 7) % 256 - 128), P=c.P)
    K = [((k * c.ftw) & ddc.M32) >> 16 for k in range(c.P)]
    cfg = dict(note=note, P=c.P, ftw=c.ftw, phi0=c.phi0, K=K, abits=c.abits, amp=c.amp, D1=c.D1, N1=c.N1, D2=c.D2,
               bias1=c.bias1, N2=c.N2, R2=c.R2, S=c.S, OB=c.OB, widths=c.widths, nwords=int(x.shape[0]),
               nout=int(len(out)))
    with open(os.path.join(OUT, f"{name}_cfg.json"), "w") as f:
        json.dump(cfg, f, ensure_ascii=False, indent=1)
    with open(os.path.join(OUT, f"{name}_in.hex"), "w") as f:     # line = w128, byte 15 on the left (Verilog [127:0])
        f.writelines("".join(f"{b:02x}" for b in row[::-1]) + "\n" for row in w)
    with open(os.path.join(OUT, f"{name}_stage.txt"), "w") as f:  # per word t: y1I y1Q vI vQ (after CIC1 and rounding)
        f.write("# t y1I y1Q vI vQ\n")
        f.writelines(f"{t} {a} {b} {cc} {d}\n" for t, (a, b, cc, d) in
                     enumerate(zip(st["y1I"], st["y1Q"], st["vI"], st["vQ"])))
    with open(os.path.join(OUT, f"{name}_out.txt"), "w") as f:    # output n — after word t = R2*n + R2 - 1
        f.write("# n t oI oQ\n")
        f.writelines(f"{n} {c.R2 * n + c.R2 - 1} {int(a)} {int(b)}\n" for n, (a, b) in enumerate(zip(st["oI"], st["oQ"])))
    return dict(w128=w, addr=st["addr"], y1I=st["y1I"], y1Q=st["y1Q"], vI=st["vI"], vQ=st["vQ"],
                oI=st["oI"], oQ=st["oQ"])


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    allv = {}
    fs = 873.6
    fc = 94.4e6
    x = scenario(fs, fc, "fm")[: 8 * 6144].reshape(-1, 8)
    v = write("fm", x, ddc.CfgR(ftw=ddc.ftw_of(fc, fs / 2 * 1e6), R2=48, S=20),
              f"FM: fs {fs} MS/s, target {fc / 1e6} MHz, R2 48 (Fo {fs / 16 / 48:.4f} MS/s)")
    allv.update({f"fm_{k}": a for k, a in v.items()})
    fs = 848.0
    x = scenario(fs, 190.64e6, "dab")[: 8 * 4096].reshape(-1, 8)
    v = write("dab", x, ddc.CfgR(ftw=ddc.ftw_of(190.64e6, fs / 2 * 1e6), R2=8, S=9),
              f"DAB 7B: fs {fs} MS/s, R2 8 (Fo {fs / 16 / 8:.4f} MS/s)")
    allv.update({f"dab_{k}": a for k, a in v.items()})
    for i, (ftw, R2, S) in enumerate(((0, 64, 12), (1 << 31, 4, 0), (0x40000000 + 12345, 13, 4), (0xFFFFFFFF, 64, 30))):
        v = write(f"edge{i}", edge_input(1024), ddc.CfgR(ftw=ftw, R2=R2, S=S),
                  "edges: full scale, square wave, random codes, silence; output saturation, R2 at the edges, special ftw")
        allv.update({f"edge{i}_{k}": a for k, a in v.items()})
    np.savez_compressed(os.path.join(OUT, "all.npz"), **allv)
    tot = sum(os.path.getsize(os.path.join(OUT, f)) for f in os.listdir(OUT))
    print("vectors:", sorted(os.listdir(OUT)), f"total {tot / 1e6:.2f} MB")
