"""Cable reflectometer (TDR, 24 item 4) from a CH1 recording at the point where the cable connects to the generator output (tee).

The generator produces a step (square-wave edge, ~15 ns 10–90 % together with the 10X probe — device 2026-10-28); it travels into the cable,
reflects from a discontinuity and returns after t = 2·L / (c·VF). At the connection point: the level before the edge V0, the plateau
of the incident wave V1 (the "generator output — cable" divider), then after t — the reflection step to V2.
Reflection coefficient ρ = (V2 − V1) / (V1 − V0): +1 open, −1 short, 0 matched; load impedance
Z = Z0·(1 + ρ)/(1 − ρ) (Z0 — characteristic impedance of the cable)."""
import numpy as np

C = 299792458.0
VF = {'coax': 0.66, 'coax_foam': 0.82, 'twisted': 0.64, 'ribbon': 0.7}


def _cross(v, th, start):
    """The first crossing of level th after start (fractional index) or None."""
    s = v[start:] >= th if v[start] < th else v[start:] <= th
    k = np.flatnonzero(s)
    if not len(k):
        return None
    i = start + int(k[0])
    if i == 0:
        return 0.0
    a, b = v[i - 1], v[i]
    return i - 1 + (th - a) / (b - a) if b != a else float(i)


def analyze(v, fs, vf=0.66, z0=50.0, rise_s=15e-9, min_rel=0.04):
    """Recording (volts, incident wave edge in the window) → dictionary: incident step, reflections (time, distance, ρ, Z)."""
    v = np.asarray(v, dtype=float)
    n = len(v)
    rise = max(3, int(rise_s * fs))
    k = max(3, rise // 2)
    sm = np.convolve(v, np.ones(k) / k, mode='same')
    # incident edge: the first place where the slope reaches 70 % of the maximum (on an open the level later doubles —
    # the middle of the whole recording is no good for this)
    d = np.diff(sm)
    d[:k] = d[-k:] = 0
    peak = d.max()
    if peak <= 0:
        return dict(ok=False, error='no generator edge in the recording')
    i_edge = int(np.flatnonzero(d >= 0.7 * peak)[0])
    pre = v[max(0, i_edge - 20 * rise):max(1, i_edge - 2 * rise)]
    v0 = float(np.median(pre)) if len(pre) else float(v[0])
    # incident wave plateau: 1.5…2.5 rise times after the edge (the nearest distinguishable reflection is further away)
    a, b = i_edge + int(1.5 * rise), i_edge + int(2.5 * rise)
    if b >= n:
        return dict(ok=False, error='too little recording after the edge')
    v1 = float(np.median(v[a:b]))
    step = v1 - v0
    if abs(step) < 1e-3:
        return dict(ok=False, error='the generator step is not visible')
    e = _cross(sm, (v0 + v1) / 2, max(0, i_edge - 2 * rise))
    if e is None:
        e = float(i_edge)
    # reflections: where the smoothed signal departs from the current level by more than min_rel of the step and stays there
    refl, level, i = [], v1, b
    while i < n - 2 * rise:
        dev = (sm[i] - level) / step
        if abs(dev) >= min_rel:
            j0 = i
            j1 = min(n - 1, i + 3 * rise)
            new = float(np.median(v[j1:min(n, j1 + 2 * rise)])) if j1 + 2 < n else float(sm[-1])
            if abs(new - level) / abs(step) < min_rel:          # a spike, not a step
                i += rise
                continue
            t_mid = _cross(sm, (level + new) / 2, max(j0 - 2 * rise, 0))
            t = ((t_mid if t_mid is not None else j0) - e) / fs
            refl.append(dict(t_ns=round(float(t) * 1e9, 2), dist_m=round(float(C * vf * t / 2), 3), level_v=round(new, 4),
                             rho=round(float((new - v1) / step), 3)))
            level = new
            i = j1 + 2 * rise
            continue
        i += 1
    out = dict(ok=True, v0=round(v0, 4), v1=round(v1, 4), step_v=round(step, 4), edge_index=round(float(e), 2), vf=vf, z0=z0,
               resolution_m=round(C * vf * rise_s / 2, 2), min_dist_m=round(C * vf * 2.5 * rise_s / 2, 2), sample_ns=round(1e9 / fs, 3), reflections=refl)
    if refl:
        r = refl[0]['rho']
        first = refl[0]
        first['kind'] = 'open / above Z0' if r > 0.5 else 'short / below Z0' if r < -0.5 else \
            ('above Z0' if r > 0 else 'below Z0')
        if abs(r) < 0.98:
            first['z_ohm'] = round(z0 * (1 + r) / (1 - r), 1)
        out['verdict'] = '%s at %.2f m (ρ = %.2f)' % (first['kind'], first['dist_m'], r)
    else:
        win = (n - b) / fs
        out['verdict'] = 'no reflections within %.1f m: the cable is matched or longer than the window' % (C * vf * win / 2)
    return out
