"""LCR meter on the PC (29_lcr_meter.md, step L1): circuit GEN → Rref → part → GND, A = CH1 (generator output), B = CH2 (at the part).
Z = Rref · B / (A − B) in complex form; phasors A and B are a DFT at the generator frequency over an integer number of periods (the frequency is refined from A).
"Open / short" calibration: Z = (Zm − Zs) / (1 − (Zm − Zs) / (Zo − Zs))."""
import cmath
import math

import numpy as np


def est_freq(v, fs, f0):
    """Sine frequency near f0 from crossings of the mean (linear interpolation) → Hz; f0 if there are too few crossings."""
    x = np.asarray(v, dtype=float) - np.mean(v)
    s = np.signbit(x)
    idx = np.where(s[:-1] & ~s[1:])[0]                       # upward crossings
    if len(idx) < 3:
        return f0
    t = idx + x[idx] / (x[idx] - x[idx + 1])                  # fractional crossing position
    f = (len(t) - 1) / (t[-1] - t[0]) * fs
    return f if abs(f / f0 - 1) < 0.05 else f0


def phasor(v, fs, f):
    """Complex amplitude of the fundamental (peak) over an integer number of periods from the start of the recording."""
    v = np.asarray(v, dtype=float)
    k = int(len(v) * f / fs)
    if k < 1:
        raise ValueError('the recording is shorter than one period')
    m = int(round(k * fs / f))
    m = min(m, len(v))
    t = np.arange(m) / fs
    x = v[:m] - v[:m].mean()
    return 2 / m * np.sum(x * np.exp(-2j * math.pi * f * t)), k, m


def z_from(a, b, rref):
    if abs(a - b) < 1e-15:
        return complex(float('inf'), 0)
    return rref * b / (a - b)


def correct(zm, z_open=None, z_short=None):
    """Open / short compensation (if present)."""
    zs = z_short or 0
    if z_open is None:
        return zm - zs
    return (zm - zs) / (1 - (zm - zs) / (z_open - zs))


def eng(v, unit, digits=4):
    """1.0234e-7, 'F' → '102.3 nF'."""
    if v is None or not math.isfinite(v):
        return '—'
    if v == 0:
        return '0 %s' % unit
    pref = [(1e12, 'T'), (1e9, 'G'), (1e6, 'M'), (1e3, 'k'), (1, ''), (1e-3, 'm'), (1e-6, 'µ'), (1e-9, 'n'), (1e-12, 'p'),
            (1e-15, 'f')]
    for k, p in pref:
        if abs(v) >= k * 0.9995:
            return '%s %s%s' % (('%%.%dg' % digits) % (v / k), p, unit)
    return '%.3g %s' % (v, unit)


def describe(z, f, model='auto', kind='auto'):
    """Z → quantities: kind R/C/L/Z (auto by phase), series / parallel model (auto: |Z| > 10 kΩ → parallel)."""
    w = 2 * math.pi * f
    mag, ph = abs(z), math.degrees(cmath.phase(z))
    r, x = z.real, z.imag
    if kind == 'auto':
        kind = 'R' if abs(ph) < 10 else ('C' if ph < 0 else 'L')
    if model == 'auto':
        model = 'parallel' if mag > 1e4 else 'series'
    out = dict(z_ohm=mag, phase_deg=ph, r_ohm=r, x_ohm=x, kind=kind, model=model, freq_hz=f)
    if model == 'series':
        c = -1 / (w * x) if x < 0 else None
        l = x / w if x > 0 else None
        esr = r
        d = r / abs(x) if x else None
        out.update(c_f=c, l_h=l, esr_ohm=esr, d=d, q=(1 / d if d else None))
    else:
        y = 1 / z
        g, b = y.real, y.imag
        c = b / w if b > 0 else None
        l = -1 / (w * b) if b < 0 else None
        rp = 1 / g if g else None
        d = g / abs(b) if b else None
        out.update(c_f=c, l_h=l, rp_ohm=rp, d=d, q=(1 / d if d else None))
    main = {'R': (r, 'Ω'), 'C': (out.get('c_f'), 'F'), 'L': (out.get('l_h'), 'H'), 'Z': (mag, 'Ω')}[kind]
    out['main'] = '%s = %s' % (kind, eng(main[0], main[1]))
    return out


def estimate_error(a, b, lsb_a, lsb_b, m, spread_rel=0.0):
    """Estimate of the relative error of |Z| (fraction): 8-bit quantization noise in phasors A and B + spread between recordings."""
    sa = lsb_a / math.sqrt(12) * math.sqrt(2 / m)
    sb = lsb_b / math.sqrt(12) * math.sqrt(2 / m)
    e_b = sb / max(abs(b), 1e-15)
    e_ab = math.hypot(sa, sb) / max(abs(a - b), 1e-15)
    return math.sqrt(e_b ** 2 + e_ab ** 2 + spread_rel ** 2)


def quality(a, b):
    """Where |B|/|A|: 0.1…0.9 — good (|Z| close to Rref), 0.03…0.97 — fair, otherwise — poor."""
    r = abs(b) / max(abs(a), 1e-15)
    if 0.1 <= r <= 0.9:
        return 'good', r
    if 0.03 <= r <= 0.97:
        return 'fair', r
    return 'poor', r


def suggest_rref(z_mag, rrefs=(10, 100, 1e3, 1e4, 1e5)):
    """The reference closest to |Z| in the logarithmic sense."""
    return min(rrefs, key=lambda r: abs(math.log10(max(z_mag, 1e-6) / r)))
