"""Transfer function from a two-channel record (replacement for the device's built-in FRA for queue 1, docs/60): input — the first
channel (generator/source signal), output — the second. Welch method: Hann window, 50 % overlap, H = Sxy / Sxx,
coherence γ² = |Sxy|² / (Sxx·Syy). Points — in logarithmic bands, only where the input is present (power ≥ threshold) and
γ² ≥ coh_min. The −3 dB bandwidth is relative to the gain at the lowest valid point. A single tone at the input — gain and phase
at it separately (DFT over a whole number of periods). Frequency sweep (generator) — queue 2; here — any broadband or
multitone signal, step, noise."""
import numpy as np


def welch_tf(x, y, fs=None, nseg=None, overlap=0.5):
    """→ (f, H, coh, Sxx). fs None — frequencies as fractions of the sample rate."""
    x = np.asarray(x, np.float64)
    y = np.asarray(y, np.float64)
    n = min(len(x), len(y))
    if nseg is None:
        nseg = int(min(1 << 16, max(256, 2 ** int(np.log2(max(n // 8, 256))))))
    nseg = min(nseg, n)
    step = max(1, int(nseg * (1 - overlap)))
    w = np.hanning(nseg)
    sxx = syy = 0.0
    sxy = 0.0j
    k = 0
    for s in range(0, n - nseg + 1, step):
        X = np.fft.rfft((x[s:s + nseg] - x[s:s + nseg].mean()) * w)
        Y = np.fft.rfft((y[s:s + nseg] - y[s:s + nseg].mean()) * w)
        sxx = sxx + (X.real ** 2 + X.imag ** 2)
        syy = syy + (Y.real ** 2 + Y.imag ** 2)
        sxy = sxy + np.conj(X) * Y
        k += 1
    if k == 0:
        raise ValueError('too few samples')
    f = np.fft.rfftfreq(nseg, 1.0 / (fs or 1.0))
    with np.errstate(divide='ignore', invalid='ignore'):
        H = sxy / sxx
        coh = np.abs(sxy) ** 2 / (sxx * syy)
    return f, H, np.nan_to_num(coh), sxx / k, k


def transfer(x, y, fs=None, points=60, coh_min=0.9, rel_power=1e-4, nseg=None):
    """Summary: points (f, gain dB, phase °, γ²), maximum, −3 dB bandwidth, number of segments."""
    f, H, coh, sxx, segs = welch_tf(x, y, fs, nseg)
    good = (coh >= coh_min) & (sxx >= rel_power * sxx[1:].max()) & (f > 0)
    out = dict(segments=segs, resolution=float(f[1]) if len(f) > 1 else None, freq_unit='Hz' if fs else 'fs',
               coh_min=coh_min)
    if not good.any():
        out.update(points=[], note='no frequencies where the input is strong and γ² ≥ %.2f: need a signal with energy in the band '
                                   '(noise, step, multitone, chirp) and an input→output link' % coh_min)
        return out
    fg = f[good]
    edges = np.geomspace(fg.min(), fg.max() * 1.0001, points + 1)
    pts = []
    for a, b in zip(edges[:-1], edges[1:]):
        m = good & (f >= a) & (f < b)
        if not m.any():
            continue
        wgt = sxx[m]
        h = np.sum(H[m] * wgt) / wgt.sum()
        pts.append(dict(f=float(np.sum(f[m] * wgt) / wgt.sum()), gain_db=float(20 * np.log10(max(abs(h), 1e-15))),
                        phase_deg=float(np.degrees(np.angle(h))), coherence=float(coh[m].mean()), bins=int(m.sum())))
    g = np.array([p['gain_db'] for p in pts])
    out['points'] = pts
    out['max'] = dict(f=pts[int(np.argmax(g))]['f'], gain_db=float(g.max()))
    ref = g[0]
    below = np.flatnonzero(g <= ref - 3)
    out['ref_gain_db'] = float(ref)
    out['bandwidth_3db'] = None
    if len(below):
        i = int(below[0])
        if i > 0:                                  # interpolation over log frequency
            f0, f1, g0, g1 = pts[i - 1]['f'], pts[i]['f'], g[i - 1], g[i]
            t = (ref - 3 - g0) / (g1 - g0) if g1 != g0 else 0
            out['bandwidth_3db'] = float(np.exp(np.log(f0) + t * (np.log(f1) - np.log(f0))))
        else:
            out['bandwidth_3db'] = pts[0]['f']
    return out


def tone(x, y, fs=None):
    """Single tone at the input: the fundamental (by the spectrum peak), output gain and phase at it. → dict or None if there is no tone."""
    x = np.asarray(x, np.float64)
    y = np.asarray(y, np.float64)
    n = min(len(x), len(y))
    w = np.hanning(n)
    X = np.abs(np.fft.rfft((x[:n] - x[:n].mean()) * w))
    if len(X) < 8:
        return None
    k0 = int(np.argmax(X[2:])) + 2
    rest = np.delete(X ** 2, range(max(k0 - 3, 0), min(k0 + 4, len(X))))
    if X[k0] ** 2 < 100 * rest.max():               # tone 20 dB above the rest
        return None
    a, b, c = np.log(X[k0 - 1:k0 + 2] + 1e-30)
    d = 0.5 * (a - c) / (a - 2 * b + c) if (a - 2 * b + c) != 0 else 0
    f0 = (k0 + d) / n                               # as a fraction of fs
    periods = int(n * f0)
    if periods < 1:
        return None
    m = int(round(periods / f0))
    e = np.exp(-2j * np.pi * f0 * np.arange(m))
    hx = np.sum((x[:m] - x[:m].mean()) * e)
    hy = np.sum((y[:m] - y[:m].mean()) * e)
    h = hy / hx
    k = fs or 1.0
    return dict(f=float(f0 * k), gain=float(abs(h)), gain_db=float(20 * np.log10(max(abs(h), 1e-15))),
                phase_deg=float(np.degrees(np.angle(h))), periods=periods)
