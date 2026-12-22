"""DAB Mode I constants, tables and channel coding helpers (own code, per ETSI EN 300 401 V2.1.1).

Clause references in comments: EN 300 401 = "EN", TS 102 563 = "TS".
"""
import numpy as np

# ---- Mode I parameters (EN §14.2, table 38) ----
FS = 2_048_000
TU, TG = 2048, 504                 # useful part, guard interval (samples)
TS_ = TU + TG                      # 2552
TNULL = 2656
TF = 196_608                       # frame 96 ms
L_SYM = 76                         # PRS + 75 data symbols
K = 1536                           # used carriers, k = -768..768 without 0
CIF_BITS = 55_296                  # EN §11 / §14.4: 18 symbols x 3072
FIC_SYMS = (2, 3, 4)               # l = 2..4 (l = 1 is PRS)
MSC_SYM0 = 5

# ---- Phase reference symbol (EN §14.3.2, tables 39/40 for Mode I) ----
_H = [[0,2,0,0,0,0,1,1,2,0,0,0,2,2,1,1,0,2,0,0,0,0,1,1,2,0,0,0,2,2,1,1],
      [0,3,2,3,0,1,3,0,2,1,2,3,2,3,3,0,0,3,2,3,0,1,3,0,2,1,2,3,2,3,3,0],
      [0,0,0,2,0,2,1,3,2,2,0,2,2,0,1,3,0,0,0,2,0,2,1,3,2,2,0,2,2,0,1,3],
      [0,1,2,1,0,3,3,2,2,3,2,1,2,1,3,2,0,1,2,1,0,3,3,2,2,3,2,1,2,1,3,2]]
_PRS_I = [0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3,   # k' = -768..-32
          0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1,0,3,2,1]   # k' = 1..737
_PRS_N = [1,2,0,1,3,2,2,3,2,1,2,3,1,2,3,3,2,2,2,1,1,3,1,2,
          3,1,1,1,2,2,1,0,2,2,3,3,0,2,1,3,3,3,3,0,3,0,1,1]


def prs_phase():
    """Return complex PRS value z_{1,k} for k = -768..768 (index k+768; k=0 -> 0)."""
    z = np.zeros(2 * 768 + 1, complex)
    for blk in range(48):
        kp = -768 + 32 * blk if blk < 24 else 1 + 32 * (blk - 24)
        for j in range(32):
            k = kp + j
            z[k + 768] = np.exp(1j * np.pi / 2 * (_H[_PRS_I[blk]][j] + _PRS_N[blk]))
    return z


def freq_interleave_map():
    """EN §14.6.1: q_{l,n} goes to carrier k = F(n) = d_n - 1024. Returns FFT-bin per n."""
    a, d = 0, []
    for _ in range(2048):
        if 256 <= a <= 1792 and a != 1024:
            d.append(a - 1024)
        a = (13 * a + 511) % 2048
    k = np.array(d)
    assert len(k) == K
    return k                      # carrier index (-768..768)


# ---- Convolutional code (EN §11.1.1): K=7, octal 133 171 145 133 ----
G = (0o133, 0o171, 0o145, 0o133)
_PAR = np.array([bin(i).count('1') & 1 for i in range(128)], np.uint8)
OUT = np.array([[_PAR[r & g] for g in G] for r in range(128)], np.uint8)   # r = a_i<<6 | state


def conv_encode(bits):
    """Mother code with 6 zero tail bits -> 4*(n+6) bits."""
    bits = np.concatenate([np.asarray(bits, np.uint8), np.zeros(6, np.uint8)])
    st, out = 0, np.empty((len(bits), 4), np.uint8)
    for i, b in enumerate(bits):
        r = (int(b) << 6) | st
        out[i] = OUT[r]
        st = r >> 1
    return out.ravel()


def viterbi(soft):
    """Batched soft Viterbi. soft: (B, 4*(n+6)) float, >0 means bit 0, 0 = erasure.
    Returns decoded bits (B, n). Tail forces end state 0."""
    soft = np.atleast_2d(soft).astype(np.float32)
    B, T = soft.shape[0], soft.shape[1] // 4
    sgn = (1 - 2 * OUT.astype(np.float32)).T              # (4,128)
    ns = np.arange(64)
    s0 = (ns & 31) << 1
    r0 = ((ns >> 5) << 6) | s0
    pm = np.full((B, 64), -1e9, np.float32); pm[:, 0] = 0
    dec = np.empty((T, B, 64), bool)
    for t in range(T):
        bm = soft[:, 4 * t:4 * t + 4] @ sgn                # (B,128)
        c0 = pm[:, s0] + bm[:, r0]
        c1 = pm[:, s0 | 1] + bm[:, r0 | 1]
        d = c1 > c0
        dec[t] = d
        pm = np.where(d, c1, c0)
        pm -= pm.max(1, keepdims=True)
    st = np.zeros(B, int)
    bits = np.empty((B, T), np.uint8)
    rows = np.arange(B)
    for t in range(T - 1, -1, -1):
        bits[:, t] = st >> 5
        st = ((st & 31) << 1) | dec[t, rows, st]
    return bits[:, :T - 6]


# ---- Puncturing (EN §11.1.2, table 29) ----
_ORDER = (0, 4, 2, 6, 1, 5, 3, 7)


def pi_vec(x):
    """Puncturing vector PI_x (1..24): 32 bits, 8+x ones."""
    v = np.zeros((8, 4), np.uint8); v[:, 0] = 1
    for j in range(x):
        v[_ORDER[j % 8], 1 + j // 8] = 1
    return v.ravel()


PI_X = np.array([1, 1, 0, 0] * 6, np.uint8)               # tail, 24 -> 12 bits


def punct_mask(blocks):
    """blocks: list of (n_128bit_blocks, PI index). Returns mother-code keep mask incl. tail."""
    parts = [np.tile(pi_vec(p), 4 * n) for n, p in blocks]
    return np.concatenate(parts + [PI_X]).astype(bool)


FIC_MASK = punct_mask([(21, 16), (3, 15)])                 # EN §11.2 Mode I: 3096 -> 2304


def eep_profile(opt, level, size_cu):
    """EEP L1/L2/PI1/PI2 (EN §11.3.2, tables 32/33). opt 0 = A, 1 = B; level 0..3 = 1..4."""
    if opt == 0:
        n = size_cu // (12, 8, 6, 4)[level]
        L1, L2 = [(6*n - 3, 3), (2*n - 3, 4*n + 3), (6*n - 3, 3), (4*n - 3, 2*n + 3)][level]
        P1, P2 = [(24, 23), (14, 13), (8, 7), (3, 2)][level]
        rate = 8 * n
    else:
        n = size_cu // (27, 21, 18, 15)[level]
        L1, L2 = 24 * n - 3, 3
        P1, P2 = [(10, 9), (6, 5), (4, 3), (2, 1)][level]
        rate = 32 * n
    return [(L1, P1), (L2, P2)], rate


# ---- Energy dispersal PRBS x^9+x^5+1, all ones (EN §10) ----
def prbs(n):
    s, out = [1] * 9, np.empty(n, np.uint8)
    for i in range(n):
        b = s[8] ^ s[4]
        out[i] = b
        s = [b] + s[:8]
    return out


# ---- CRCs ----
def crc16(data, poly=0x1021, init=0xFFFF, xorout=0xFFFF):
    c = init
    for byte in data:
        c ^= byte << 8
        for _ in range(8):
            c = ((c << 1) ^ poly) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c ^ xorout


def crc_ok(buf):
    """CRC-16 CCITT with inverted result in last two bytes (FIB EN §5.2.1, DAB+ AU TS §5.2, PAD)."""
    return len(buf) > 2 and crc16(buf[:-2]) == (buf[-2] << 8 | buf[-1])


def firecode_ok(sf):
    """TS 102 563 §5.2: CRC x^16+x^14+x^13+x^12+x^11+x^5+x^3+x^2+x+1 over bytes 2..10, init 0."""
    return crc16(sf[2:11], 0x782F, 0, 0) == (sf[0] << 8 | sf[1])


def bits2bytes(b):
    return np.packbits(np.asarray(b, np.uint8)).tobytes()


# ---- Reed-Solomon RS(120,110) shortened from RS(255,245), GF(2^8) 0x11D, roots a^0..a^9 (TS §6) ----
EXP = np.zeros(512, int); LOG = np.zeros(256, int)
_x = 1
for _i in range(255):
    EXP[_i] = _x; LOG[_x] = _i
    _x <<= 1
    if _x & 0x100:
        _x ^= 0x11D
EXP[255:510] = EXP[:255]


def _gmul(a, b):
    return 0 if a == 0 or b == 0 else int(EXP[LOG[a] + LOG[b]])


def rs_decode(cw, nroots=10):
    """Correct one 120-byte codeword (list of ints) in place. Returns n corrected, or -1 if failed."""
    n = len(cw)
    c = np.array(cw)
    nz = c != 0
    pos = np.arange(n - 1, -1, -1)                         # power of x for each byte
    synd = []
    for j in range(nroots):
        terms = EXP[(LOG[c[nz]] + j * pos[nz]) % 255]
        synd.append(int(np.bitwise_xor.reduce(terms)) if terms.size else 0)
    if not any(synd):
        return 0
    # Berlekamp-Massey
    lam, b, L, m, bb = [1], [1], 0, 1, 1
    for r in range(nroots):
        d = synd[r]
        for i in range(1, L + 1):
            if i < len(lam):
                d ^= _gmul(lam[i], synd[r - i])
        if d == 0:
            m += 1; continue
        coef = _gmul(d, EXP[255 - LOG[bb]])
        t = lam + [0] * max(0, len(b) + m - len(lam))
        for i, bi in enumerate(b):
            t[i + m] ^= _gmul(coef, bi)
        if 2 * L <= r:
            b, L, bb, m = lam, r + 1 - L, d, 1
        else:
            m += 1
        lam = t
    lam = lam[:L + 1]
    # Chien search over the 120 real positions
    errs = []
    for p in range(n):
        xinv = (255 - pos[p]) % 255
        v = 0
        for i, li in enumerate(lam):
            if li:
                v ^= int(EXP[(LOG[li] + i * xinv) % 255])
        if v == 0:
            errs.append(p)
    if len(errs) != L:
        return -1
    # Forney: omega = S(x)*lam(x) mod x^nroots
    om = [0] * nroots
    for i in range(nroots):
        for j, lj in enumerate(lam):
            if i + j < nroots:
                om[i + j] ^= _gmul(synd[i], lj)
    for p in errs:
        X = int(EXP[pos[p]]); xinv = int(EXP[(255 - pos[p]) % 255])
        num = 0
        for i, oi in enumerate(om):
            if oi:
                num ^= _gmul(oi, int(EXP[(i * LOG[xinv]) % 255]))
        den = 0
        for i in range(1, len(lam), 2):
            if lam[i]:
                den ^= _gmul(lam[i], int(EXP[((i - 1) * LOG[xinv]) % 255]))
        if den == 0:
            return -1
        e = _gmul(num, EXP[255 - LOG[den]])                 # fcr = 0  ->  e = X^(1-fcr) * om/lam' = X*om/lam'
        e = _gmul(e, X)
        cw[p] ^= e
    return len(errs)
