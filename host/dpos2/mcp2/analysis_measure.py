"""Measurements over a record on the PC (parity with the old MCP's dpos_measure, docs/60): levels, peak-to-peak, mean, RMS, frequency and
period with spread, duty cycle, pulse widths, 10–90 % rise/fall (with sub-sample interpolation), overshoots;
two channels — delay and phase of the second relative to the first. Fully vectorised (numpy): a chunk up to MAX_N samples in a fraction of a second.

Pure functions of an array and the sample rate; the record wrapper is analysis_tools.scope_analyze."""
import numpy as np

MAX_N = 8_000_000


def levels(v):
    """Low/high: mode of the lower and upper 40 % of the histogram for a two-level signal, otherwise min/max. → (low, high, how)."""
    lo, hi = float(v.min()), float(v.max())
    if hi - lo <= 0:
        return lo, hi, 'flat'
    hist, edges = np.histogram(v, bins=100, range=(lo, hi))
    c = (edges[:-1] + edges[1:]) / 2
    low, high, mid = hist[:40], hist[60:], hist[40:60].mean()
    if low.sum() + high.sum() >= 0.2 * len(v) and low.max() > 3 * mid and high.max() > 3 * mid:
        return float(c[np.argmax(low)]), float(c[60 + np.argmax(high)]), 'histogram'
    return lo, hi, 'min/max'


def schmitt(v, lo, hi):
    """Logic level with hysteresis: 1 at v ≥ hi, 0 at v ≤ lo, in between — the previous one. → int8 array (0/1)."""
    n = len(v)
    s = np.full(n, -1, np.int8)
    s[v >= hi] = 1
    s[v <= lo] = 0
    known = s >= 0
    if not known.any():
        return np.zeros(n, np.int8)
    idx = np.where(known, np.arange(n), 0)
    np.maximum.accumulate(idx, out=idx)
    out = s[idx]
    first = int(np.argmax(known))
    out[:first] = s[first]
    return out


def transitions(st):
    """→ (rise indices, fall indices) of a logic signal (index — first sample of the new level)."""
    d = np.diff(st.astype(np.int8))
    return np.flatnonzero(d > 0) + 1, np.flatnonzero(d < 0) + 1


def _cross(v, i, level):
    """Fractional index of the level crossing between samples i−1 and i (vectorised)."""
    a, b = v[i - 1].astype(np.float64), v[i].astype(np.float64)
    den = np.where(b != a, b - a, 1.0)
    return (i - 1) + np.clip((level - a) / den, 0, 1)


def edge_times(v, base, top):
    """10–90 % rise and fall (in samples, medians with interpolation) and their count."""
    a = top - base
    if a <= 0:
        return None, None, 0, 0
    l10, l90 = base + 0.1 * a, base + 0.9 * a
    lab = np.where(v <= l10, 0, np.where(v >= l90, 2, 1)).astype(np.int8)
    idx = np.flatnonzero(lab != 1)
    if len(idx) < 2:
        return None, None, 0, 0
    lv = lab[idx]
    ch = np.flatnonzero(lv[1:] != lv[:-1]) + 1
    i0, i1 = idx[ch - 1], idx[ch]                 # last sample at the old level, first at the new one
    up = lv[ch] == 2
    rise = fall = None
    if up.any():
        t10 = _cross(v, np.maximum(i0[up] + 1, 1), l10)
        t90 = _cross(v, i1[up], l90)
        rise = float(np.median(t90 - t10))
    if (~up).any():
        t90 = _cross(v, np.maximum(i0[~up] + 1, 1), l90)
        t10 = _cross(v, i1[~up], l10)
        fall = float(np.median(t10 - t90))
    return rise, fall, int(up.sum()), int((~up).sum())


def measure(v, fs=None):
    """Parameters of one channel. fs — sample rate (Hz) or None (then times are in samples)."""
    v = np.asarray(v, np.float64)
    n = len(v)
    if n < 4:
        raise ValueError('too few samples: %d' % n)
    k = fs or 1.0
    unit = 's' if fs else 'samples'
    base, top, how = levels(v)
    amp = top - base
    vmin, vmax = float(v.min()), float(v.max())
    out = dict(n=n, time_unit=unit, min=vmin, max=vmax, pp=vmax - vmin, mean=float(v.mean()),
               rms=float(np.sqrt(np.mean(v * v))), ac_rms=float(v.std()), base=base, top=top, amplitude=amp,
               levels_by=how)
    if amp <= 0:
        out.update(frequency=None, period=None, periods=0)
        return out
    mid, h = (top + base) / 2, 0.1 * amp
    st = schmitt(v, mid - h, mid + h)
    ups, downs = transitions(st)
    if len(ups) >= 2:
        tu = _cross(v, ups, mid)
        per = np.diff(tu)
        p = float(tu[-1] - tu[0]) / (len(tu) - 1)
        out.update(period=p / k, frequency=k / p, periods=len(tu) - 1, period_std=float(per.std() / k),
                   period_min=float(per.min() / k), period_max=float(per.max() / k))
        seg = st[ups[0]:ups[-1]]
        out['duty_pct'] = float(seg.mean() * 100)
    else:
        out.update(frequency=None, period=None, periods=0)
    if len(ups) and len(downs):                   # pulse widths: + from rise to fall, − the other way round
        d = downs[np.searchsorted(downs, ups[0]):]
        m = min(len(ups), len(d))
        if m:
            pos = d[:m] - ups[:m]
            out['pulse_pos'] = dict(median=float(np.median(pos) / k), min=float(pos.min() / k), max=float(pos.max() / k),
                                    count=int(m))
        u = ups[np.searchsorted(ups, downs[0]):]
        m = min(len(downs), len(u))
        if m:
            neg = u[:m] - downs[:m]
            out['pulse_neg'] = dict(median=float(np.median(neg) / k), min=float(neg.min() / k), max=float(neg.max() / k),
                                    count=int(m))
    rise, fall, nr, nf = edge_times(v, base, top)
    out.update(rise_time=None if rise is None else rise / k, fall_time=None if fall is None else fall / k,
               rising_edges=nr, falling_edges=nf,
               overshoot_pct=float((vmax - top) / amp * 100), undershoot_pct=float((base - vmin) / amp * 100))
    return out


def phase_delay(v1, v2, fs, f0):
    """Delay of v2 relative to v1 by the phase of the fundamental f0 (DFT over a whole number of periods). → (delay, degrees);
    + — the second one lags. fs and f0 in the same units (Hz or 1/sample)."""
    if not f0:
        return None, None
    n = min(len(v1), len(v2))
    periods = int(n * f0 / fs)
    if periods < 1:
        return None, None
    m = int(round(periods * fs / f0))
    e = np.exp(-2j * np.pi * f0 * np.arange(m) / fs)
    a = np.asarray(v1[:m], np.float64)
    b = np.asarray(v2[:m], np.float64)
    p1 = np.angle(np.sum((a - a.mean()) * e))
    p2 = np.angle(np.sum((b - b.mean()) * e))
    d = (p1 - p2 + np.pi) % (2 * np.pi) - np.pi
    return float(d / (2 * np.pi * f0)), float(np.degrees(d))


def edge_delay(v1, v2, fs=None):
    """Delay by the first edge through the midpoint (for non-periodic signals): from an edge of v1 to the nearest following edge of v2."""
    def first_rise(v):
        base, top, _ = levels(v)
        if top <= base:
            return None
        mid, h = (top + base) / 2, 0.1 * (top - base)
        ups, _ = transitions(schmitt(v, mid - h, mid + h))
        return _cross(v, ups, mid) if len(ups) else None
    a, b = first_rise(np.asarray(v1, np.float64)), first_rise(np.asarray(v2, np.float64))
    if a is None or b is None:
        return None
    j = np.searchsorted(b, a[0])
    if j >= len(b):
        return None
    return float((b[j] - a[0]) / (fs or 1.0))
