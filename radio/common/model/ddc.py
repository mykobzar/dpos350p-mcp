"""DDC fnirsi-fm: integer model (bit-exact reference for Verilog) and a floating-point twin.

Variant R (recommended):
  x[t,k]  — P samples per SCLK clock (P = 8: CH2 in two-channel mode, bytes 8..15 of the w128 word; P = 16: one channel),
            signed 8 bits: x = code - 128 (inversion of the top bit).
  NCO     — 32-bit phase, per sample; cos / -sin table 1024 points of 9 bits (BSRAM 1Kx18, two reads per clock).
  mixer   — 2P multiplications 9x9 (DSP MULT9X9): pI = x*COS[a], pQ = x*NSIN[a] (16 bits), D1 low bits dropped (floor).
  CIC1    — order N1, /P, polyphase: log2(P) stages (1+z^-1)^N1 with /2; 1 complex sample per clock.
  rounding — +BIAS1 (removes the mixer floor offset) + half, D2 low bits dropped.
  CIC2    — order N2, /R2 (R2 set by a register), integrators modulo 2^W2.
  output  — shift S with rounding, saturation to 16 bits.
Variant A (original proposal, for comparison): coarse shift m*fs_in/P with constants {0, ±1, ±181/256}, CIC1 /P,
  fine NCO at F (table 1024 x 16 bits, 4 MULT18), CIC2.
"""
from dataclasses import dataclass, field
import numpy as np

M32 = (1 << 32) - 1


# ---------------------------------------------------------------- common building blocks
def lo_tables(abits=10, amp=255):
    """COS[a] = round(amp*cos(2πa/2^abits)), NSIN[a] = round(-amp*sin(...)); round half up."""
    a = np.arange(1 << abits)
    th = 2 * np.pi * a / (1 << abits)
    return (np.floor(amp * np.cos(th) + 0.5).astype(np.int64),
            np.floor(-amp * np.sin(th) + 0.5).astype(np.int64))


def ftw_of(f_hz, fs_in_hz):
    """Phase step per input sample: round(f/fs_in * 2^32) mod 2^32 (a frequency above fs_in/2 — as is, the shift is correct)."""
    return int(round(f_hz / fs_in_hz * 2 ** 32)) % 2 ** 32


def binom_kernel(P, N):
    """Response of CIC ((1-z^-P)/(1-z^-1))^N — integer coefficients."""
    h = np.ones(1, dtype=np.int64)
    for _ in range(N):
        h = np.convolve(h, np.ones(P, dtype=np.int64))
    return h


def poly_decim(u, h, R):
    """y[t] = sum_j h[j] u[R t + R-1 - j], zero initial state (= chain of CIC/stages from zero)."""
    full = np.convolve(u, h)[:len(u)]
    return full[R - 1::R]


def cic1_cascade(u, P, N):
    """The same CIC1 as in the FPGA design: log2(P) stages w[n] = sum_i C(N,i) w_prev[2n+1-i] (bit-exact = poly_decim)."""
    c = binom_kernel(2, N)
    w = u
    for _ in range(int(np.log2(P))):
        w = poly_decim(w, c, 2)
    return w


def rshift_round(v, s):
    return v if s == 0 else (v + (1 << (s - 1))) >> s


def sat(v, bits):
    lim = 1 << (bits - 1)
    return np.clip(v, -lim, lim - 1)


# ---------------------------------------------------------------- variant R
@dataclass
class CfgR:
    P: int = 8            # samples per clock
    ftw: int = 0          # phase step per sample (32 bits)
    phi0: int = 32 << 16  # initial phase; +32 in the 16-bit phase = rounding of the address 16 -> 10 bits
    abits: int = 10       # table address
    amp: int = 255        # table amplitude (9 bits signed)
    D1: int = 0           # drop after the mixer (floor). 0: full 16 bits into CIC1 (D1 > 0 gives an offset at the channel centre!)
    N1: int = 2
    D2: int = 8           # drop after CIC1 (round half up, with BIAS1)
    N2: int = 4
    R2: int = 48
    S: int = 21           # output shift
    OB: int = 16          # output width
    R2MAX: int = 64

    @property
    def bias1(self):
        """Correction of the mean floor error of the mixer * P^N1 (only when D1 > 0; when D1 = 0 it equals 0).
        Exact only on average over the table: E[(x*c) mod 2^D1] = (2^D1 - gcd(c, 2^D1))/2 depends on c, the remainder is a constant
        at the channel centre (model: -13 dB to the noise in the FM channel at D1 = 4). Therefore D1 = 0 is recommended."""
        return (self.P ** self.N1 * ((1 << self.D1) - 1)) >> (self.D1 + 1)

    @property
    def widths(self):
        wp = 16 if self.amp <= 255 else int(np.ceil(np.log2(128 * self.amp))) + 1
        w1i = wp - self.D1
        w1o = w1i + self.N1 * int(np.log2(self.P))
        w2i = w1o - self.D2
        w2 = w2i + int(np.ceil(self.N2 * np.log2(self.R2MAX)))
        return dict(prod=wp, cic1_in=w1i, cic1_out=w1o, cic2_in=w2i, cic2_acc=w2, out=self.OB)

    def gain(self):
        """Gain of the chain for DC (input in codes -> output in output units), for a complex e^{-jθ}."""
        return self.amp * 2.0 ** -self.D1 * self.P ** self.N1 * 2.0 ** -self.D2 * self.R2 ** self.N2 * 2.0 ** -self.S


def nco_addr(nwords, c: CfgR):
    """Table addresses [t, k]: θ = ((φ_t >> 16) + K_k) mod 2^16, a = θ >> (16 - abits); φ_{t+1} = φ_t + P*ftw."""
    K = np.array([((k * c.ftw) & M32) >> 16 for k in range(c.P)], dtype=np.uint64)
    step = np.uint64((c.P * c.ftw) & M32)
    phi = (np.uint64(c.phi0) + np.arange(nwords, dtype=np.uint64) * step) & np.uint64(M32)
    th = ((phi >> np.uint64(16))[:, None] + K[None, :]) & np.uint64(0xFFFF)
    return (th >> np.uint64(16 - c.abits)).astype(np.int64)


def run_R(x, c: CfgR, stages=False):
    """x: (nwords, P) int64 signed samples. Returns the output (complex int: I + jQ) and, optionally, the stages."""
    COS, NSIN = lo_tables(c.abits, c.amp)
    a = nco_addr(x.shape[0], c)
    pI, pQ = x * COS[a], x * NSIN[a]
    uI, uQ = (pI >> c.D1).ravel(), (pQ >> c.D1).ravel()
    h1 = binom_kernel(c.P, c.N1)
    y1I, y1Q = poly_decim(uI, h1, c.P), poly_decim(uQ, h1, c.P)
    vI, vQ = rshift_round(y1I + c.bias1, c.D2), rshift_round(y1Q + c.bias1, c.D2)
    h2 = binom_kernel(c.R2, c.N2)
    y2I, y2Q = poly_decim(vI, h2, c.R2), poly_decim(vQ, h2, c.R2)
    oI, oQ = sat(rshift_round(y2I, c.S), c.OB), sat(rshift_round(y2Q, c.S), c.OB)
    out = oI + 1j * oQ
    if not stages:
        return out
    return out, dict(addr=a, pI=pI, pQ=pQ, y1I=y1I, y1Q=y1Q, vI=vI, vQ=vQ, y2I=y2I, y2Q=y2Q, oI=oI, oQ=oQ)


# ---------------------------------------------------------------- variant RG (R3-b round 4): R + CH2 lane gain correction
GAIN_F = 12          # fractional bits of the correction
GAIN_DMAX = 255      # d — 9 bits signed: −256…255 (step 2^-12 = 244 ppm, ±6.2 %)


def lane_gain(x, dg, f=GAIN_F):
    """x: (nwords, P) int64 samples (−128…127); dg: lane corrections d_j (j = 0…3), sample k of the word — lane k mod 4
    (CH2 position layout as in the skew calibration). x' = sat8(x + ((x·d + 2^(f−1)) >> f)) (>> — floor, as >>> in Verilog).
    d = 0 → x' = x: variant R is a special case."""
    x = np.asarray(x, dtype=np.int64)
    d = np.asarray([dg[k % 4] for k in range(x.shape[1])], dtype=np.int64)[None, :]
    assert all(-256 <= v <= GAIN_DMAX for v in dg)
    return np.clip(x + ((x * d + (1 << (f - 1))) >> f), -128, 127)


def run_RG(x, c: CfgR, dg, stages=False):
    """Variant RG: lane gain correction before the mixer, then exactly run_R."""
    return run_R(lane_gain(x, dg), c, stages=stages)


def run_R_float(x, c: CfgR):
    """Twin of R without quantization: exact e^{-j 2π ftw/2^32 n}, the same CICs; output in codes (gain 1)."""
    n = np.arange(x.size, dtype=np.float64)
    ph = 2 * np.pi * ((c.ftw / 2 ** 32) * n % 1.0)
    u = x.ravel() * np.exp(-1j * ph)
    h1 = binom_kernel(c.P, c.N1).astype(float)
    h2 = binom_kernel(c.R2, c.N2).astype(float)
    y = poly_decim(u, h1, c.P) / h1.sum()
    return poly_decim(y, h2, c.R2) / h2.sum()


def cic2_hw(v, R, N, W):
    """CIC2 as in the FPGA design: N integrators and N combs modulo 2^W (check that W is sufficient)."""
    m = (1 << W) - 1
    acc = [0] * N
    out = []
    d = [0] * N
    for t, s in enumerate(v.tolist()):
        s &= m
        for i in range(N):
            acc[i] = (acc[i] + s) & m
            s = acc[i]
        if t % R == R - 1:
            z = acc[-1]
            for i in range(N):
                z, d[i] = (z - d[i]) & m, z
            out.append(z - (1 << W) if z >> (W - 1) else z)
    return np.array(out, dtype=np.int64)


# ---------------------------------------------------------------- variant A (comparison)
@dataclass
class CfgA:
    P: int = 8
    m: int = 2            # coarse shift m*fs_in/P
    ftw2: int = 0         # fine NCO at F = fs_in/P, step per clock
    N1: int = 4
    D2: int = 11          # drop after CIC1 -> 18 bits for MULT18
    lo2_amp: int = 32767  # fine NCO table 1024 x 16 bits
    D3: int = 16          # drop after the fine mixer
    N2: int = 4
    R2: int = 48
    S: int = 18
    OB: int = 16


def run_A(x, c: CfgA):
    k = np.arange(c.P)
    ang = 2 * np.pi * c.m * k / c.P
    q = lambda v: np.where(np.isclose(np.abs(v), np.sqrt(0.5)), np.sign(v) * 181, np.round(v * 256)).astype(np.int64)
    cI, cQ = q(np.cos(ang)), q(-np.sin(ang))
    uI, uQ = (x * cI[None, :]).ravel(), (x * cQ[None, :]).ravel()
    h1 = binom_kernel(c.P, c.N1)
    yI = rshift_round(poly_decim(uI, h1, c.P), c.D2)
    yQ = rshift_round(poly_decim(uQ, h1, c.P), c.D2)
    COS, NSIN = lo_tables(10, c.lo2_amp)
    phi = (np.uint64(32 << 16) + np.arange(len(yI), dtype=np.uint64) * np.uint64(c.ftw2)) & np.uint64(M32)
    a = (phi >> np.uint64(22)).astype(np.int64)
    zI = rshift_round(yI * COS[a] - yQ * NSIN[a], c.D3)
    zQ = rshift_round(yI * NSIN[a] + yQ * COS[a], c.D3)
    h2 = binom_kernel(c.R2, c.N2)
    oI = sat(rshift_round(poly_decim(zI, h2, c.R2), c.S), c.OB)
    oQ = sat(rshift_round(poly_decim(zQ, h2, c.R2), c.S), c.OB)
    return oI + 1j * oQ


def run_A_float(x, c: CfgA):
    n = np.arange(x.size, dtype=np.float64)
    u = x.ravel() * np.exp(-2j * np.pi * c.m * n / c.P)
    h1 = binom_kernel(c.P, c.N1).astype(float)
    y = poly_decim(u, h1, c.P) / h1.sum()
    t = np.arange(len(y), dtype=np.float64)
    y = y * np.exp(-2j * np.pi * ((c.ftw2 / 2 ** 32) * t % 1.0))
    h2 = binom_kernel(c.R2, c.N2).astype(float)
    return poly_decim(y, h2, c.R2) / h2.sum()


def gain_A(c: CfgA):
    return 256 * c.P ** c.N1 * 2.0 ** -c.D2 * c.lo2_amp * 2.0 ** -c.D3 * c.R2 ** c.N2 * 2.0 ** -c.S
