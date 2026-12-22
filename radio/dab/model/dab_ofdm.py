"""OFDM front end for DAB Mode I: null detection, timing, CFO, SCO, FFT, D-QPSK soft bits (EN §14)."""
import numpy as np
import dab_std as S

REC = os.path.join(os.environ.get('REC', 'recordings'), 'dab_7B_190640.cs16')
PRS = S.prs_phase()                        # index k+768
KIDX = np.r_[-768:0, 1:769]                # used carriers
BIN = KIDX % S.TU                          # FFT bin of each used carrier
PRS_K = PRS[KIDX + 768]
FMAP = S.freq_interleave_map()             # carrier for q_n
FMAP_POS = np.searchsorted(KIDX, FMAP)     # position in KIDX order


def load(path=REC, n=None):
    raw = np.memmap(path, np.int16, 'r')
    if n is not None:
        raw = raw[:2 * n]
    x = np.asarray(raw, np.float32).reshape(-1, 2) / 2048
    return x[:, 0] + 1j * x[:, 1]


def find_nulls(x, fold=10):
    """Null symbol detection (EN §14.1). Block power (256 samples) of the first `fold` frames is folded with
    the frame period -> coarse null position (works far below the SNR where a fixed threshold fails);
    then every frame: predicted position from the previous one, refined to the argmin of the energy over
    T_null within +-512 samples. Returns PRS start indices and null depth (dB, whole 2.048 MHz band)."""
    nb = S.TF // 256
    bp = (np.abs(x[:len(x) // 256 * 256].reshape(-1, 256)) ** 2).mean(1)
    nf = min(fold, len(bp) // nb)
    prof = bp[:nf * nb].reshape(nf, nb).mean(0)
    w = S.TNULL // 256
    e = np.array([prof[(j + np.arange(w)) % nb].sum() for j in range(nb)])
    cs = np.concatenate([[0], np.cumsum(np.abs(x) ** 2, dtype=np.float64)])   # float64: float32 loses precision over 4e7 samples
    pos, starts, depth = int(np.argmin(e)) * 256, [], []
    while pos + S.TNULL + S.TS_ * S.L_SYM + 512 <= len(x):
        lo = max(0, pos - 512)
        en = cs[lo + S.TNULL:pos + 512 + S.TNULL] - cs[lo:pos + 512]
        pos = lo + int(np.argmin(en))
        starts.append(pos + S.TNULL)
        depth.append(en.min() / S.TNULL)
        pos += S.TF
    depth = 10 * np.log10(np.median(bp) / np.median(depth))
    return np.array(starts), depth


def cp_corr(x, start, nsym=S.L_SYM):
    """Sum over the CP of conj(x[n]) x[n+Tu] for all symbols of a frame starting at PRS `start`."""
    acc = 0
    for l in range(nsym):
        s = start + l * S.TS_
        seg = x[s:s + S.TG]
        acc += np.vdot(seg, x[s + S.TU:s + S.TU + S.TG])
    return acc


def fft_sym(x, s, adv=0):
    """FFT of the useful part of a symbol whose CP starts at s; window advanced `adv` samples into CP."""
    a = s + S.TG - adv
    Y = np.fft.fft(x[a:a + S.TU])
    return Y * np.exp(-2j * np.pi * np.arange(S.TU) * adv / S.TU)   # undo the advance (linear phase)


def integer_cfo(Y, span=20):
    """Integer CFO in carriers: differential correlation with the PRS, robust to timing (EN §14.3.2)."""
    ref = PRS_K[1:] * np.conj(PRS_K[:-1])
    best = (0, 0)
    for m in range(-span, span + 1):
        y = Y[(BIN + m) % S.TU]
        v = abs(np.vdot(ref, y[1:] * np.conj(y[:-1])))
        best = max(best, (v, m))
    return best[1]


def cir(Y):
    """Channel impulse response from the PRS: IFFT(Y * conj(PRS)) (only used carriers)."""
    H = np.zeros(S.TU, complex)
    H[BIN] = Y[BIN] * np.conj(PRS_K)
    return np.fft.ifft(H), H


def dqpsk_soft(Yprev, Ycur):
    """D-QPSK (EN §14.5): y = z_l conj(z_{l-1}); deinterleave (EN §14.6); return soft bits p_n (3072),
    positive = bit 0, and the complex points (for MER)."""
    d = Ycur[BIN] * np.conj(Yprev[BIN])
    q = d[FMAP_POS]
    q = q / (np.mean(np.abs(q)) + 1e-12)
    return np.concatenate([q.real, q.imag]), q


def peak_frac(a, i):
    """Parabolic interpolation of |CIR| peak around index i (cyclic)."""
    y0, y1, y2 = a[(i - 1) % len(a)], a[i], a[(i + 1) % len(a)]
    den = y0 - 2 * y1 + y2
    return i + (0.5 * (y0 - y2) / den if den else 0.0)


def acquire(x):
    """Pass 1 (sync, EN §14): per-frame PRS start, CFO (fractional from CP, integer from PRS),
    fine timing from the CIR peak; fit the sample-clock offset. Returns dict."""
    starts, depth = find_nulls(x)
    frac = np.array([np.angle(cp_corr(x, s)) / (2 * np.pi) * 1000 for s in starts])   # Hz, 1 carrier = 1 kHz
    f0 = float(np.median(frac))
    n = np.arange(S.TU)
    m_int = None
    tfine = []
    for s in starts:
        seg = x[s + S.TG:s + S.TG + S.TU] * np.exp(-2j * np.pi * f0 / S.FS * (s + S.TG + n))
        Y = np.fft.fft(seg)
        if m_int is None:
            m_int = integer_cfo(Y)
        h, _ = cir(np.roll(Y, -m_int))
        a = np.abs(h)
        i = int(np.argmax(a))
        p = peak_frac(a, i)
        tfine.append(p if p < S.TU / 2 else p - S.TU)
    tpos = starts + np.array(tfine)                   # exact (fractional) PRS start
    fr = np.round((tpos - tpos[0]) / S.TF)
    A = np.vstack([fr * S.TF, np.ones_like(fr)]).T
    (slope, icpt), *_ = np.linalg.lstsq(A, tpos - tpos[0], rcond=None)
    sco_ppm = (slope - 1) * 1e6
    cfo = f0 + 1000 * m_int
    return dict(starts=starts, tpos=tpos, frame_no=fr, depth_db=depth, cfo_hz=cfo, cfo_frac_hz=frac,
                cfo_ppm=cfo / 190.640e6 * 1e6, sco_ppm=sco_ppm, t0=tpos[0] + icpt, slope=slope,
                timing_resid=tpos - (tpos[0] + icpt + fr * S.TF * slope))


def demod_frames(x, acq, syms=None, adv=24):
    """Pass 2: FFT the requested symbols l (1 = PRS ... 76) of every frame and D-QPSK them.
    syms: set of data symbols l>=2 needed; the previous symbol is FFT'd too (differential reference).
    Returns soft[frame][l] -> 3072 soft bits, pts[frame][l] -> 1536 points, n_fft per frame."""
    if syms is None:
        syms = range(2, S.L_SYM + 1)
    need = sorted(set(syms) | {l - 1 for l in syms})
    cfo = acq['cfo_hz']
    nn = np.arange(S.TU)
    soft, pts = [], []
    for f in acq['frame_no']:
        t = acq['t0'] + f * S.TF * acq['slope']        # tracked PRS start (fractional)
        Ys = {}
        for l in need:
            ts = t + (l - 1) * S.TS_ * acq['slope'] + S.TG - adv
            a = int(np.floor(ts)); fr = ts - a
            seg = x[a:a + S.TU] * np.exp(-2j * np.pi * cfo / S.FS * (a + nn))
            Y = np.fft.fft(seg)
            Ys[l] = Y * np.exp(2j * np.pi * (np.fft.fftfreq(S.TU) * S.TU) * (fr - adv) / S.TU)
        sf, pf = {}, {}
        for l in syms:
            sf[l], pf[l] = dqpsk_soft(Ys[l - 1], Ys[l])
        sf['Y1'] = Ys.get(1)
        soft.append(sf); pts.append(pf)
    return soft, pts, len(need)
