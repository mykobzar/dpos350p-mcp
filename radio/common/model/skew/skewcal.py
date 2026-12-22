"""R1-Z. Calibration of the ADC lane delays (CH2, 4 lanes) from the antenna signal — PC model.

Method "V" (recommended): the CPU takes short raw CH2 blocks (Nb consecutive samples, block start — lane 0),
computes the FFT and the cross-spectrum "image × strong carrier" at offsets k·Nb/4 (k = 1, 2, 3) separately for the positive and
the negative carrier frequency:
    c+_k = G_k + j·2πf·D_k,   c−_k = G_k − j·2πf·D_k
(G_k, D_k — DFT over lanes of the gains and delays, /4). Hence D_k = (c+ − c−)/(j·4πf), G_k = (c+ + c−)/2 — delay and
gain are separated using a single carrier. Lane delays δ_l = Σ_k D_k·e^{j2πkl/4}; 0x0104 steps: t_l = round(−δ_l / 29 ps).
Repeat 2–3 rounds (IODELAY step non-uniformity).

Method "A" (for comparison): minimisation of the image power measured with a narrow band (like a DDC at the image frequency),
coordinate descent over the 0x0104 steps.

Run: python3 -I radio/common/model/skew/skewcal.py [--fast]
Deterministic (fixed seeds); result — stdout and results_skew.json next to it.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import numpy as np  # noqa: E402
import rfsig  # noqa: E402  (read-only: ADC and R1-A on-air model)
import study  # noqa: E402  (read-only: on-air composition band())

FS_IN = 436.8e6            # CH2 channel at fs 873.6 (as R1-A)
N = study.N                # 786 432 — model recording
STEP = 29e-12              # IODELAY step (R1-A; on the device K3: 0.0246/0.0276/0.0290 samples at 850/950/1000 = 28.9–29.1 ps)
L = 4
RES = {}
FAST = "--fast" in sys.argv


# ------------------------------------------------------------------ images (exact, for a tone)
def image_dbc(lanes, f):
    """Strongest image of tone f (true frequency) over k = 1..3, dBc; exact formula without small-angle approximations."""
    l = np.arange(L)
    v = lanes.gain * np.exp(2j * np.pi * f * lanes.skew)
    c0 = abs(v.mean())
    return 20 * np.log10(max(abs((v * np.exp(-2j * np.pi * k * l / L)).mean()) for k in (1, 2, 3)) / c0)


def rel(sk):
    return sk - sk.mean()


# ------------------------------------------------------------------ on-air signal
def make_band(lvl=0.0, seed=11, only=None):
    """R1-A on-air signal (study.band): 7 FM −25…−33, 15 DAB −30, 11 DVB-T −15 dBFS; lvl — common level shift, dB.
    only='fm1' — a single FM station 98.3 (−25+lvl), nothing else."""
    b = rfsig.Band(FS_IN, N, seed=seed)
    if only == "fm1":
        b.fm(98.3e6, -25 + lvl, name="FM 98.3")
        return b
    for f, lv in zip(study.an.freqplan.FM, (-30, -33, -25, -30, -33, -25, -30)):
        b.fm(f * 1e6, lv + lvl, name=f"FM {f}")
    for k, f in study.an.freqplan.DAB.items():
        b.block(f * 1e6, 1.536e6, -30 + lvl, name=f"DAB {k}")
    for f in study.an.freqplan.DVBT:
        b.block(f * 1e6, 7.61e6, -15 + lvl, name=f"DVB-T {f}")
    return b


# ------------------------------------------------------------------ method V: what the CPU does
def bh4(n):
    a = (0.35875, 0.48829, 0.14128, 0.01168)
    t = 2 * np.pi * np.arange(n) / n
    return a[0] - a[1] * np.cos(t) + a[2] * np.cos(2 * t) - a[3] * np.cos(3 * t)


def blocks_from(x, Nb, M, rng):
    """M raw blocks of Nb samples, start a multiple of 8 (w128 word: byte 8 — CH2 lane 0)."""
    starts = rng.choice(np.arange(0, len(x) - Nb, 8), size=M, replace=False)
    return [x[s:s + Nb] for s in starts]


def find_carriers(blocks, Nb, fs, fmin=87.5e6, fmax=108e6, top=4, thr_db=25, snr_db=10):
    """Strong carriers in the FM band from the mean spectrum: up to top peaks, not lower than (peak − thr_db) and > snr_db above the median."""
    w = bh4(Nb)
    P = np.mean([abs(np.fft.fft(w * (b - b.mean()))) ** 2 for b in blocks], axis=0)
    k0, k1 = int(fmin / fs * Nb), int(fmax / fs * Nb)
    seg = P[k0:k1]
    floor = np.median(P[1:Nb // 2])
    out = []
    order = np.argsort(seg)[::-1]
    for i in order:
        m = k0 + i
        if any(abs(m - o) < 8 for o in out):
            continue
        if seg[i] < seg[order[0]] * 10 ** (-thr_db / 10) or seg[i] < floor * 10 ** (snr_db / 10):
            break
        out.append(m)
        if len(out) == top:
            break
    return out


def estimate(blocks, Nb, fs, carriers, hw=3):
    """Estimate of D_k, G_k from the blocks. Returns (relative δ_l, s; relative g_l − 1; number of equations)."""
    w = bh4(Nb)
    q = Nb // L
    A, y, wt = [], {k: [] for k in (1, 2, 3)}, []
    acc = {}
    for b in blocks:
        X = np.fft.fft(w * (b - b.mean()))
        for m0 in carriers:
            m = np.arange(m0 - hw, m0 + hw + 1)
            for k in (1, 2, 3):
                for sgn in (1, -1):
                    mm = (sgn * m) % Nb
                    num = np.sum(X[(mm + k * q) % Nb] * np.conj(X[mm]))
                    den = np.sum(abs(X[mm]) ** 2)
                    a = acc.setdefault((m0, k, sgn), [0j, 0.0])
                    a[0] += num
                    a[1] += den
    D, G = {}, {}
    for k in (1, 2, 3):
        rows, rhs, ww = [], [], []
        for m0 in carriers:
            f = m0 * fs / Nb
            for sgn in (1, -1):
                num, den = acc[(m0, k, sgn)]
                rows.append([1, sgn * 2j * np.pi * f])
                rhs.append(num / den)
                ww.append(den)
        Am, bm, Wm = np.array(rows), np.array(rhs), np.sqrt(np.array(ww))
        sol = np.linalg.lstsq(Am * Wm[:, None], bm * Wm, rcond=None)[0]
        G[k], D[k] = sol
    D1 = (D[1] + np.conj(D[3])) / 2
    G1 = (G[1] + np.conj(G[3])) / 2
    l = np.arange(L)
    dl = 2 * np.real(D1 * np.exp(2j * np.pi * l / L)) + np.real(D[2]) * np.cos(np.pi * l)
    gl = 2 * np.real(G1 * np.exp(2j * np.pi * l / L)) + np.real(G[2]) * np.cos(np.pi * l)
    return dl, gl


def taps_for(dl, step=STEP, lim=40):
    t = np.round(-dl / step)
    t -= np.round(t.mean())                 # a common shift is not needed: keep the lanes around the previous mean
    return np.clip(t, -lim, lim).astype(int)


def run_B(lanes0, band, rounds=3, M=16, Nb=4096, seed=0, step_err=0.1, verbose=False):
    """Full cycle of method V on the model. IODELAY step of each lane — 29 ps·(1+e), e ~ U(±step_err)."""
    r = np.random.default_rng(seed)
    step_true = STEP * (1 + r.uniform(-step_err, step_err, L))
    lanes = rfsig.Lanes(lanes0.off.copy(), lanes0.gain.copy(), lanes0.skew.copy())
    taps = np.zeros(L, int)
    hist = []
    carriers = None
    for it in range(rounds):
        x = band.sample(lanes, seed=int(r.integers(1 << 30))).astype(float)
        bl = blocks_from(x, Nb, M, r)
        if carriers is None:
            carriers = find_carriers(bl, Nb, FS_IN)
            if not carriers:
                return dict(ok=False, why="no carrier", hist=hist, lanes=lanes)
        dl, gl = estimate(bl, Nb, FS_IN, carriers)
        t = taps_for(dl)
        taps += t
        lanes.skew = lanes.skew + t * step_true
        hist.append(dict(it=it, est_ps=(dl * 1e12).round(1).tolist(), true_before_ps=None,
                         taps=t.tolist(), resid_ps=(rel(lanes.skew) * 1e12).round(1).tolist()))
        if verbose:
            print(f"   round {it + 1}: steps {t.tolist()}, residual delays {np.round(rel(lanes.skew) * 1e12, 1).tolist()} ps")
        if it > 0 and not np.any(t):
            break
    return dict(ok=True, hist=hist, lanes=lanes, taps=taps, carriers=[c * FS_IN / Nb / 1e6 for c in carriers],
                gl=gl)


# ------------------------------------------------------------------ method A: minimisation of the image power
def image_power(lanes, band, fc, bw=200e3, seed=0):
    """Power in the image bands of carrier fc (k = 1..3, ±fc), as a DDC with a channel of bw; sum, codes²."""
    x = band.sample(lanes, seed=seed).astype(float)
    X = np.fft.fft(x - x.mean())
    df = FS_IN / N
    p = 0.0
    for k in (1, 2, 3):
        for s in (1, -1):
            fi = (s * fc + k * FS_IN / 4) % FS_IN
            m = (np.arange(int((fi - bw / 2) / df), int((fi + bw / 2) / df)) % N)
            p += np.sum(abs(X[m]) ** 2)
    return p


def run_A(lanes0, band, fc=98.3e6, max_rounds=4, seed=0):
    lanes = rfsig.Lanes(lanes0.off.copy(), lanes0.gain.copy(), lanes0.skew.copy())
    r = np.random.default_rng(seed)
    n_eval = [0]

    def cost():
        n_eval[0] += 1
        return image_power(lanes, band, fc, seed=int(r.integers(1 << 30)))

    best = cost()
    for _ in range(max_rounds):
        moved = False
        for l in range(1, L):                      # lane 0 — the reference
            for d in (+1, -1):
                while True:
                    lanes.skew[l] += d * STEP
                    c = cost()
                    if c < best:
                        best, moved = c, True
                    else:
                        lanes.skew[l] -= d * STEP
                        break
        if not moved:
            break
    return lanes, n_eval[0]


# ------------------------------------------------------------------ study parts
def md(rows, head):
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for r in rows:
        print("| " + " | ".join(str(c) for c in r) + " |")
    print()


def part_check():
    print("## 1. Check against R1-A and the quantization limit\n")
    ln = rfsig.Lanes.make()
    rows = [["R1-A lanes (seed 7), σ 0.28 ns", f"{image_dbc(ln, 100e6):.1f}", f"{image_dbc(ln, 190e6):.1f}"]]
    # check of the formula by a direct ADC run: tone −6 dBFS
    for f in (100e6, 190e6):
        b = rfsig.Band(FS_IN, N, seed=1)
        b.tone(f, -6)
        x = b.sample(ln, order=0, noise_rms=0.0, quantize=False)
        X = abs(np.fft.fft(x - x.mean()))
        m = int(round(b.grid(f) / (FS_IN / N)))
        imgs = [X[(s * m + k * N // 4) % N] for k in (1, 2, 3) for s in (1, -1)]
        rows.append([f"direct ADC run, tone {f / 1e6:.0f} MHz", f"{20 * np.log10(max(imgs) / X[m]):.1f}", ""])
    # ideal estimate + rounding to the 29 ps step (many random sets)
    r = np.random.default_rng(5)
    q100, q190 = [], []
    qg100, qg190 = [], []
    for i in range(2000):
        sk = r.uniform(-STEP / 2, STEP / 2, L)
        q100.append(image_dbc(rfsig.Lanes(np.zeros(L), np.ones(L), sk), 100e6))
        q190.append(image_dbc(rfsig.Lanes(np.zeros(L), np.ones(L), sk), 190e6))
        g = 1 + r.uniform(-0.015, 0.015, L)
        qg100.append(image_dbc(rfsig.Lanes(np.zeros(L), g, sk), 100e6))
        qg190.append(image_dbc(rfsig.Lanes(np.zeros(L), g, sk), 190e6))
    for name, a, b2 in (("rounding only ±14.5 ps (σ 8.4 ps)", q100, q190),
                        ("rounding + gains ±1.5 %", qg100, qg190)):
        rows.append([name + ": median / 95 %", f"{np.median(a):.1f} / {np.percentile(a, 95):.1f}",
                     f"{np.median(b2):.1f} / {np.percentile(b2, 95):.1f}"])
    # different lane input bandwidth (1st order, 475 MHz ± e): calibration at 95 MHz removes the phase at 95 MHz, residual at f
    for e in (0.05, 0.10):
        a1, a2 = [], []
        for i in range(2000):
            fc = 475e6 * (1 + r.uniform(-e, e, L))
            H = lambda f: 1 / (1 + 1j * f / fc)
            tau = -np.angle(H(95e6)) / (2 * np.pi * 95e6)          # the calibration aligns the phase at 95 MHz
            for f, acc in ((100e6, a1), (190e6, a2)):
                v = abs(H(f)) / abs(H(f)).mean() * np.exp(1j * (np.angle(H(f)) + 2 * np.pi * f * tau))
                ll = np.arange(L)
                acc.append(20 * np.log10(max(abs((v * np.exp(-2j * np.pi * k * ll / L)).mean()) for k in (1, 2, 3))
                                         / abs(v.mean())))
        rows.append([f"lane input bandwidth 475 MHz ±{e * 100:.0f} % after calibration at 95 MHz (no other errors): median / 95 %",
                     f"{np.median(a1):.1f} / {np.percentile(a1, 95):.1f}", f"{np.median(a2):.1f} / {np.percentile(a2, 95):.1f}"])
    md(rows, ["case", "image 100 MHz, dBc", "image 190 MHz, dBc"])
    RES["check"] = rows


def part_B_demo():
    print("## 2. Method V on the R1-A on-air signal, seed 7 lanes (in detail)\n")
    ln = rfsig.Lanes.make()
    band = make_band()
    t = time.time()
    res = run_B(ln, band, rounds=4, M=16, verbose=True)
    print(f"   carriers: {[round(c, 2) for c in res['carriers']]} MHz; model time {time.time() - t:.1f} s")
    print(f"   lane gain estimate (−1), %: {np.round(res['gl'] * 100, 2).tolist()}; "
          f"true (from the mean): {np.round((ln.gain - ln.gain.mean()) * 100, 2).tolist()}")
    print(f"   image before: 100 MHz {image_dbc(ln, 100e6):.1f}, 190 MHz {image_dbc(ln, 190e6):.1f} dBc; "
          f"after: {image_dbc(res['lanes'], 100e6):.1f}, {image_dbc(res['lanes'], 190e6):.1f} dBc; "
          f"total steps {res['taps'].tolist()}\n")
    RES["B_demo"] = dict(carriers=res["carriers"], taps=res["taps"].tolist(), hist=res["hist"],
                         before=[image_dbc(ln, 100e6), image_dbc(ln, 190e6)],
                         after=[image_dbc(res['lanes'], 100e6), image_dbc(res['lanes'], 190e6)])


def mc(nrun, lvl=0.0, M=16, Nb=4096, rounds=3, only=None, step_err=0.1, gain_max=0.015, fs_in=436.8e6):
    global FS_IN
    FS_IN = fs_in
    band = make_band(lvl, only=only)
    out = []
    for i in range(nrun):
        ln = rfsig.Lanes.make(seed=100 + i, gain_max=gain_max)
        res = run_B(ln, band, rounds=rounds, M=M, Nb=Nb, seed=1000 + i, step_err=step_err)
        if not res["ok"]:
            out.append(None)
            continue
        lc = res["lanes"]
        lg = rfsig.Lanes(lc.off, lc.gain / (1 + res["gl"]), lc.skew)     # gain correction from the estimate (DDC table)
        out.append((np.std(rel(lc.skew)) * 1e12, image_dbc(lc, 100e6), image_dbc(lc, 190e6), len(res["hist"]),
                    image_dbc(lg, 100e6), image_dbc(lg, 190e6)))
    FS_IN = 436.8e6
    return out


def summ(o):
    ok = [x for x in o if x is not None]
    if not ok:
        return ["—", "—", "—", "—", f"0/{len(o)}", "—"]
    a = np.array(ok)
    return [f"{np.median(a[:, 0]):.1f} / {np.percentile(a[:, 0], 95):.1f}",
            f"{np.median(a[:, 1]):.1f} / {np.percentile(a[:, 1], 95):.1f}",
            f"{np.median(a[:, 2]):.1f} / {np.percentile(a[:, 2], 95):.1f}",
            f"{np.mean(a[:, 3]):.1f}", f"{len(ok)}/{len(o)}",
            f"{np.median(a[:, 4]):.1f} / {np.median(a[:, 5]):.1f}"]


def part_B_mc():
    n = 8 if FAST else 30
    print(f"## 3. Method V, {n} random devices (σ 0.28 ns, gains ±1.5 %, offsets ±2 codes, IODELAY step ±10 %)\n")
    rows = []
    cases = [("R1-A on-air, M 16, Nb 4096", dict()),
             ("same, M 4", dict(M=4)),
             ("same, M 64", dict(M=64)),
             ("Nb 1024, M 16", dict(Nb=1024)),
             ("Nb 1024, M 64", dict(Nb=1024, M=64)),
             ("Nb 1024, M 64, on-air −15 dB", dict(Nb=1024, M=64, lvl=-15)),
             ("on-air −15 dB (strongest FM −40 dBFS)", dict(lvl=-15)),
             ("on-air −25 dB (strongest FM −50 dBFS)", dict(lvl=-25)),
             ("on-air −25 dB, M 256 (blocks overlap: model recording 1.8 ms)", dict(lvl=-25, M=256, nrun=10)),
             ("on-air −35 dB (strongest FM −60 dBFS)", dict(lvl=-35)),
             ("on-air −35 dB, M 64", dict(lvl=-35, M=64)),
             ("single FM 98.3, −25 dBFS, nothing else", dict(only="fm1")),
             ("single FM 98.3, −55 dBFS", dict(only="fm1", lvl=-30)),
             ("gains ±5 %", dict(gain_max=0.05)),
             ("IODELAY step ±25 %", dict(step_err=0.25)),
             ("fs 1000 (channel 500), R1-A on-air", dict(fs_in=500e6)),
             ("fs 800 (channel 400), R1-A on-air", dict(fs_in=400e6))]
    for name, kw in cases:
        kw = dict(kw)
        rows.append([name] + summ(mc(min(n, kw.pop("nrun", n)), **kw)))
    md(rows, ["case", "residual delay σ, ps: median / 95 %", "image 100 MHz, dBc", "image 190 MHz, dBc",
              "rounds", "converged", "with gain correction from the estimate: 100 / 190, median"])
    RES["B_mc"] = rows


def part_A():
    print("## 4. Method A (image power with a narrow band, coordinate-wise) — for comparison\n")
    rows = []
    for name, band in (("R1-A on-air", make_band()), ("single FM 98.3 −25 dBFS", make_band(only="fm1"))):
        for i in range(2 if FAST else 4):
            ln = rfsig.Lanes.make(seed=100 + i)
            la, ne = run_A(ln, band, seed=i)
            rows.append([name, i, f"{np.std(rel(la.skew)) * 1e12:.0f}", f"{image_dbc(la, 100e6):.1f}",
                         f"{image_dbc(la, 190e6):.1f}", ne])
    md(rows, ["on-air", "device", "residual σ, ps", "image 100 MHz, dBc", "image 190 MHz, dBc", "power measurements"])
    RES["A"] = rows


if __name__ == "__main__":
    t0 = time.time()
    part_check()
    part_B_demo()
    part_B_mc()
    part_A()
    with open(os.path.join(HERE, "results_skew.json"), "w") as fh:
        json.dump(RES, fh, ensure_ascii=False, indent=1, default=lambda o: o.tolist() if hasattr(o, "tolist") else str(o))
    print(f"run time {time.time() - t0:.0f} s")
