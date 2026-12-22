"""DDC analysis: alias rejection in a narrow channel, half-band filters, frequency coverage, resource estimate."""
import os
import sys
import numpy as np
from scipy import signal as ss

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../dab/tools')))
import freqplan  # noqa: E402  (read-only: STRONG, check)

# ETSI EN 300 401, table "Band III" (block centres, MHz)
DAB_ALL = {"5A": 174.928, "5B": 176.640, "5C": 178.352, "5D": 180.064, "6A": 181.936, "6B": 183.648, "6C": 185.360,
           "6D": 187.072, "7A": 188.928, "7B": 190.640, "7C": 192.352, "7D": 194.064, "8A": 195.936, "8B": 197.648,
           "8C": 199.360, "8D": 201.072, "9A": 202.928, "9B": 204.640, "9C": 206.352, "9D": 208.064, "10A": 209.936,
           "10N": 210.096, "10B": 211.648, "10C": 213.360, "10D": 215.072, "11A": 216.928, "11N": 217.088,
           "11B": 218.640, "11C": 220.352, "11D": 222.064, "12A": 223.936, "12N": 224.096, "12B": 225.648,
           "12C": 227.360, "12D": 229.072, "13A": 230.784, "13B": 232.496, "13C": 234.208, "13D": 235.776,
           "13E": 237.488, "13F": 239.200}


def hcic(f, fs, R, N):
    x = np.asarray(f, float) / fs
    den = R * np.sin(np.pi * x)
    num = np.sin(np.pi * x * R)
    with np.errstate(invalid="ignore", divide="ignore"):
        h = np.where(np.abs(den) < 1e-12, 1.0, num / np.where(den == 0, 1, den))
    return np.abs(h) ** N


def alias_rej(H, fs_in, Fo, B, d=0.0, nb=41):
    """Worst ratio (dB) of alias to wanted in the band ±B: max_{b,k≠0} |H(d+b+kFo)| / |H(d+b)|.
    H(f) — response of the whole chain vs frequency relative to the COARSE centre (for R the centre = target, d = 0)."""
    b = np.linspace(-B, B, nb)
    kmax = int(fs_in / Fo) + 1
    k = np.arange(-kmax, kmax + 1)
    k = k[k != 0]
    f = d + b[:, None] + k[None, :] * Fo
    ok = np.abs(f) <= fs_in / 2
    r = np.where(ok, H(f), 0) / H(d + b)[:, None]
    i = np.unravel_index(np.argmax(r), r.shape)
    return 20 * np.log10(r[i] + 1e-30), f[i] - d


def chain_R(fs_in, P, N1, R2, N2):
    F = fs_in / P
    return lambda f: hcic(f, fs_in, P, N1) * hcic(f, F, R2, N2)


def chain_A(fs_in, P, N1, R2, N2, d, H1=None):
    """Variant A: H1 around the coarse centre, CIC2 around the target (after the fine NCO at d)."""
    F = fs_in / P
    H1 = H1 or (lambda f: hcic(f, fs_in, P, N1))
    return lambda f: H1(f) * hcic(f - d, F, R2, N2)


def dmax_A(fs_in, P, N1, R2, N2, B, need_db, H1=None):
    """Largest |d|/F at which variant A still gives rejection ≥ need_db."""
    F = fs_in / P
    best = 0.0
    for x in np.arange(0, 0.5, 0.005):
        if alias_rej(chain_A(fs_in, P, N1, R2, N2, x * F, H1), fs_in, F / R2, B, d=x * F)[0] <= -need_db and \
           alias_rej(chain_A(fs_in, P, N1, R2, N2, -x * F, H1), fs_in, F / R2, B, d=-x * F)[0] <= -need_db:
            best = x
        else:
            break
    return best


# ---------------------------------------------------------------- half-band cascade (instead of CIC1 in variant A)
def csd_digits(v):
    """Number of non-zero digits in the canonical signed-digit representation (CSD)."""
    v, n = abs(int(v)), 0
    while v:
        if v & 1:
            v -= 2 - (v & 3)
            n += 1
        v >>= 1
    return n


def hb_cascade(win=0.30, atten=70, qbits=16):
    """Three half-band /2 stages for the window |d| ≤ win*F; returns responses, lengths, number of adders per output (CSD)."""
    out = []
    for s, rate in enumerate((8, 4, 2)):            # stage rate in fractions of F
        fp = win / rate
        fstop = (rate / 2 - win) / rate
        for n in range(3, 200, 4):                  # length 4j+3
            h = ss.remez(n, [0, fp, fstop, 0.5], [1, 0], fs=1.0)
            c = n // 2
            h[c] = 0.5
            h[[i for i in range(n) if i != c and (i - c) % 2 == 0]] = 0.0
            h[c] = 0.5
            w, H = ss.freqz(h, worN=4096, fs=1.0)
            if 20 * np.log10(np.max(np.abs(H[w >= fstop])) + 1e-12) <= -atten:
                break
        hq = np.round(h * 2 ** qbits)
        uniq = np.unique(np.abs(hq[: n // 2 + 1][hq[: n // 2 + 1] != 0]))
        adds = sum(max(csd_digits(abs(int(c))) - 1, 0) for c in uniq) + int(np.count_nonzero(hq)) - 1
        out.append(dict(rate=rate, taps=n, nonzero=int(np.count_nonzero(np.abs(hq) > 0)), adders=adds, h=h))
    return out


def hb_response(stages, F):
    def H(f):
        r = np.ones_like(np.asarray(f, float))
        for st in stages:
            fs = st["rate"] * F
            w = 2 * np.pi * np.asarray(f) / fs
            n = np.arange(len(st["h"]))
            r = r * np.abs(np.exp(-1j * np.multiply.outer(w, n)) @ st["h"])
        return r
    return H


# ---------------------------------------------------------------- frequency coverage
def clean_fs(fc, hbw, fs_list, lanes=4, scale=2):
    """fs (MS/s) at which freqplan.check(fc, hbw, fs/scale, lanes) is empty and the block does not cross k*fs_ch/2."""
    ok = []
    for fs0 in fs_list:
        fch = fs0 / scale
        if np.min(np.abs(fc - fch / 2 * np.arange(1, 6))) < hbw + 0.05:
            continue
        if not freqplan.check(fc, hbw, fch, lanes):
            ok.append(fs0)
    return np.array(ok)


def d_over_F(fc, fs0, P=8, scale=2):
    F = fs0 / scale / P
    return (fc - np.round(fc / F) * F) / F


# ---------------------------------------------------------------- resources
def res_R(P=8, N1=2, N2=4, w1=16, D2=8, R2max=64, nco_k_from_cpu=True):
    st = int(np.log2(P))
    rows = []
    rows.append(("NCO: accumulator 32 + position adders (P-1)x16 + address registers", 32 + 16 * (P - 1),
                 32 + 32 + 16 * (P - 1) + 10 * P, 0, 0))
    rows.append(("cos/-sin tables 1Kx18 (DPX9B, 2 reads)", 0, 0, P // 2, 0))
    rows.append(("mixer 2P x MULT9X9 + x delay to match the table (3 clocks)", 0, 8 * P * 3, 0, 2 * P))
    alu = ff = 0
    n_add = {2: 2, 3: 4, 4: 5, 5: 7}[N1]
    for s in range(st):
        nout = P >> (s + 1)
        w = w1 + N1 * (s + 1)
        alu += nout * n_add * w
        ff += nout * w + (N1 - 1) * (w - N1)
    rows.append((f"CIC1 N={N1} /{P}, {st} stages (1+z^-1)^N /2, I and Q", 2 * alu, 2 * ff, 0, 0))
    w1o = w1 + N1 * st
    rows.append(("BIAS1 + rounding D2 (I, Q)", 2 * w1o, 2 * (w1o - D2), 0, 0))
    W2 = w1o - D2 + int(np.ceil(N2 * np.log2(R2max)))
    rows.append((f"CIC2 N={N2} /R2≤{R2max}: integrators {W2} bits", 2 * N2 * W2, 2 * N2 * W2, 0, 0))
    rows.append(("CIC2 combs (direct, with clock enable)", 2 * N2 * W2, 2 * N2 * W2 + 2 * W2, 0, 0))
    rows.append(("output: shift S (5 bits), rounding, saturation 16, I and Q", 2 * (16 * 5 + 17 + 25), 2 * 16 + 8, 0, 0))
    rows.append(("control registers (ftw, K1..K7, R2, S, start) + readback", 100, 32 + 16 * (P - 1) + 24, 0, 0))
    return rows


def res_A(P=8, N1=4, N2=4, R2max=64):
    st = int(np.log2(P))
    rows = [("x*181/256 (4 adders per sample, shared for I, Q)", P * 4 * 14, P * 14, 0, 0),
            ("select 0/±x/±x√½ by m and position + sign (I, Q)", 2 * P * (16 + 16), 2 * P * 16, 0, 0)]
    alu = ff = 0
    n_add = {3: 4, 4: 5, 5: 7}[N1]
    for s in range(st):
        nout = P >> (s + 1)
        w = 17 + N1 * (s + 1)
        alu += nout * n_add * w
        ff += nout * w + (N1 - 1) * w
    rows.append((f"CIC1 N={N1} /{P} (I, Q)", 2 * alu, 2 * ff, 0, 0))
    rows.append(("fine NCO 32 bits + table 1Kx18 + 4 MULT18 + 2 adders 34 bits", 32 + 68, 32 + 36 + 72, 1, 4 * 2))
    W2 = 18 + int(np.ceil(N2 * np.log2(R2max)))
    rows.append((f"CIC2 N={N2} /R2≤{R2max} ({W2} bits) + combs + output", 4 * N2 * W2 + 2 * (16 * 5 + 42),
                 4 * N2 * W2 + 2 * W2 + 40, 0, 0))
    rows.append(("control registers", 80, 80, 0, 0))
    return rows


def res_sum(rows):
    a = np.array([r[1:] for r in rows])
    return a.sum(axis=0)
