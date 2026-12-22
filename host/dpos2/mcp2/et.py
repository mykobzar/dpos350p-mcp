"""Equivalent-time sampling and averaging by precise time on the PC (stages 1.7/1.8 without the FPGA, docs/59 "ET on the PC").

From a series of P1 frames (mcp2/p1.py: NAME.npz, series (N, M) — a 950 MS/s series in codes) for each segment the
fractional level-crossing time is computed in software, the frames are aligned by it and:
  (a) averaged with sub-sample precision (fractional shift via FFT or linearly) — noise ↓ ≈ √N without losing bandwidth;
  (b) placed on a grid K times finer (ET, K ≤ 32) — for a repetitive signal.
Jitter estimate: σ of the time difference at two levels of the same edge / √2 — the noise of the time estimate itself (the "< 100 ps" metric);
σ relative to the FPGA trigger sample — reference only (scope8 gives it to within one sample).
No MCP dependencies: register() adds the scope_equivalent_time tool."""
import json
import os

import numpy as np

FS_DEFAULT = 950e6


class EtError(ValueError):
    pass


# ---------- crossing time ----------
def est_freq(x, fs=1.0):
    """Sine frequency from a series (samples^-1 at fs=1): FFT peak with a window + three-point refinement (parabola on the log magnitude)."""
    y = np.asarray(x, float) - np.mean(x)
    n = len(y)
    s = np.abs(np.fft.rfft(y * np.hanning(n)))
    k = int(np.argmax(s[2:])) + 2
    if 1 <= k < len(s) - 1:
        a, b, c = np.log(s[k - 1] + 1e-12), np.log(s[k] + 1e-12), np.log(s[k + 1] + 1e-12)
        k = k + 0.5 * (a - c) / (a - 2 * b + c)
    f = k / n
    # refinement by fitting over a frequency grid around the peak
    t = np.arange(n)
    best = None
    lo, hi = f * 0.995, f * 1.005
    for _ in range(3):
        for g in np.linspace(lo, hi, 41):
            A = np.c_[np.sin(2 * np.pi * g * t), np.cos(2 * np.pi * g * t), np.ones(n)]
            c, r, *_ = np.linalg.lstsq(A, y, rcond=None)
            r = float(r[0]) if len(r) else float(((A @ c - y) ** 2).sum())
            if best is None or r < best[0]:
                best = (r, g)
        step = (hi - lo) / 40
        lo, hi = best[1] - step, best[1] + step
    return best[1] * fs


def cross_linear(x, level, hyst, start=0, rising=True):
    """First level crossing after arming by hysteresis (↑: was below level − hyst) — linear interpolation.
    → fractional index or None."""
    x = np.asarray(x, float)
    if not rising:
        x, level = -x, -level
    armed = False
    for i in range(max(start, 1), len(x)):
        if x[i - 1] < level - hyst:
            armed = True
        if armed and x[i - 1] < level <= x[i]:
            return i - 1 + (level - x[i - 1]) / (x[i] - x[i - 1])
    return None


def cross_fit(x, level, hyst, start=0, rising=True, half=3):
    """Like cross_linear, but by a line through 2·half points around the crossing (least squares) — more robust to noise."""
    t0 = cross_linear(x, level, hyst, start, rising)
    if t0 is None:
        return None
    i = int(t0)
    a, b = max(i - half + 1, 0), min(i + half + 1, len(x))
    t = np.arange(a, b)
    k, c = np.polyfit(t, np.asarray(x[a:b], float), 1)
    if k == 0 or (k > 0) != rising:
        return t0
    return (level - c) / k


def cross_sine(x, level, f, near, rising=True):
    """Crossing by fitting a sine of known frequency f (samples^-1) to the whole segment: A·sin(ωt+φ)+c = level on
    the rising (or falling) branch, nearest to near. Most accurate for a clean sine."""
    x = np.asarray(x, float)
    t = np.arange(len(x))
    w = 2 * np.pi * f
    A = np.c_[np.sin(w * t), np.cos(w * t), np.ones(len(t))]
    (a, b, c), *_ = np.linalg.lstsq(A, x, rcond=None)
    amp, ph = np.hypot(a, b), np.arctan2(b, a)            # a sin + b cos = amp sin(wt + ph)
    r = (level - c) / amp
    if not -1 < r < 1:
        return None
    th = np.arcsin(r)                                     # rising branch: phase in (−π/2, π/2)
    if not rising:
        th = np.pi - th
    t0 = (th - ph) / w
    per = 1 / f
    return t0 + per * np.round((near - t0) / per)


def cross_near(x, level, near, rising=True, method='linear', f=None, W=24):
    """Level crossing on the same edge as near (±W samples, no arming): for the jitter estimate at the second level."""
    if method == 'sine':
        return cross_sine(x, level, f, near, rising)
    x = np.asarray(x, float)
    a, b = max(int(near) - W, 1), min(int(near) + W, len(x) - 1)
    sgn = 1 if rising else -1
    best = None
    for i in range(a, b + 1):
        if sgn * x[i - 1] < sgn * level <= sgn * x[i]:
            t = i - 1 + (level - x[i - 1]) / (x[i] - x[i - 1])
            if best is None or abs(t - near) < abs(best - near):
                best = t
    if best is not None and method == 'fit':
        i = int(best)
        lo, hi = max(i - 2, 0), min(i + 4, len(x))
        k, c = np.polyfit(np.arange(lo, hi), x[lo:hi], 1)
        if k and (k > 0) == rising:
            best = (level - c) / k
    return best


class Crossings(dict):
    """{level: times (N,)} + reference for the jitter estimate: phase — the time the fitted common-frequency sine crosses its middle
    (independent of offset, gain and level), half_l/half_r — the same over the left and right half of the segment
    (independent noise), resid — fit residual / amplitude (reference validity), f — the common frequency."""
    phase = half_l = half_r = resid = None
    f = None
    method = None


def sine_fit(x, f, a=0, b=None):
    """amp, ph, c, RMS residual: x[a:b] ≈ amp·sin(2πf t + ph) + c (t — index within the segment)."""
    x = np.asarray(x, float)
    b = len(x) if b is None else b
    t = np.arange(a, b)
    w = 2 * np.pi * f
    A = np.c_[np.sin(w * t), np.cos(w * t), np.ones(len(t))]
    (p, q, c), *_ = np.linalg.lstsq(A, x[a:b], rcond=None)
    res = x[a:b] - A @ np.array([p, q, c])
    return np.hypot(p, q), np.arctan2(q, p), c, float(np.sqrt(np.mean(res ** 2)))


def phase_time(amp, ph, f, near, rising=True):
    """The moment nearest to near where the fitted sine crosses its middle (↑ or ↓)."""
    w = 2 * np.pi * f
    th = 0.0 if rising else np.pi
    t0 = (th - ph) / w
    per = 1 / f
    return t0 + per * np.round((near - t0) / per)


def crossings(series, level=None, hyst=None, method='sine', rising=True, start=0, f=None, levels_delta=None):
    """Crossing times per segment (N,) in samples; NaN — not found. level by default — the midpoint,
    hysteresis — 0.1 of peak-to-peak. levels_delta: additionally at levels level ± delta (for the jitter estimate)."""
    S = np.asarray(series, float)
    if level is None:
        level = float(np.median((S.max(1) + S.min(1)) / 2))
    if hyst is None:
        hyst = float(np.median(S.max(1) - S.min(1))) * 0.1
    if f is None:                                      # common frequency over all segments (median): the time reference
        f = float(np.median([est_freq(x) for x in S[:min(len(S), 8)]]))
    out = Crossings()
    ts = []
    for x in S:
        t_lin = cross_linear(x, level, hyst, start, rising)
        if t_lin is None:
            ts.append(np.nan)
        elif method == 'linear':
            ts.append(t_lin)
        elif method == 'fit':
            ts.append(cross_fit(x, level, hyst, start, rising))
        else:
            v = cross_sine(x, level, f, t_lin, rising)
            ts.append(np.nan if v is None else v)
    out[level] = np.array(ts, float)
    if levels_delta:                                  # the same edges at levels level ± delta (reference)
        for L in (level - levels_delta, level + levels_delta):
            v = [cross_near(x, L, t, rising, method, f) if np.isfinite(t) else None for x, t in zip(S, out[level])]
            out[L] = np.array([np.nan if q is None else q for q in v], float)
    # reference: phase of the common-frequency sine (whole and per half of the segment)
    n = S.shape[1]
    ph, hl, hr, rr = [], [], [], []
    for x, t in zip(S, out[level]):
        near = t if np.isfinite(t) else n / 2
        A0, p0, c0, r0 = sine_fit(x, f)
        A1, p1, _, _ = sine_fit(x, f, 0, n // 2)
        A2, p2, _, _ = sine_fit(x, f, n // 2, n)
        ph.append(phase_time(A0, p0, f, near, rising))
        hl.append(phase_time(A1, p1, f, near, rising))
        hr.append(phase_time(A2, p2, f, near, rising))
        rr.append(r0 / A0 if A0 else np.inf)
    out.phase, out.half_l, out.half_r, out.resid = (np.array(v, float) for v in (ph, hl, hr, rr))
    out.f, out.method = f, method
    return out, level, hyst, f


# ---------- alignment ----------
def frac_shift(x, d):
    """x(t + d) for a fractional d via FFT (with mirrored extension against a jump at the edges)."""
    n = len(x)
    y = np.concatenate([x, x[::-1]])
    k = np.fft.rfftfreq(2 * n)
    z = np.fft.irfft(np.fft.rfft(y) * np.exp(2j * np.pi * k * d), 2 * n)
    return z[:n]


def average(series, times, how='fft', ref=None):
    """Mean frame: each segment is shifted so that its crossing lands at ref (by default the median of the times).
    → (mean series, number of frames, useful range [a, b) without the shift edges)."""
    S = np.asarray(series, float)
    ok = np.isfinite(times)
    if ok.sum() < 1:
        raise EtError('no segment has a level crossing')
    ref = float(np.median(times[ok])) if ref is None else ref
    acc = np.zeros(S.shape[1])
    shifts = times[ok] - ref
    for x, d in zip(S[ok], shifts):
        if how == 'linear':
            t = np.arange(len(x)) + d
            acc += np.interp(t, np.arange(len(x)), x)
        else:
            acc += frac_shift(x, d)
    m = int(np.ceil(np.abs(shifts).max())) + 8
    return acc / ok.sum(), int(ok.sum()), (m, S.shape[1] - m)


def equivalent_time(series, times, K=16, ref=None, span=None):
    """ET: sample i of segment k lands at time i − (t_k − ref); grid step 1/K sample. → (grid times, mean
    per cell (NaN — empty), hit count). span — (a, b) in samples relative to ref (by default ±2 periods/frame)."""
    if not 1 <= K <= 32:
        raise EtError('K: 1…32')
    S = np.asarray(series, float)
    ok = np.isfinite(times)
    ref = float(np.median(times[ok])) if ref is None else ref
    n = S.shape[1]
    a, b = span if span else (-float(times[ok].min()), n - 1 - float(times[ok].max()))   # where all segments are present
    nb = int(np.floor((b - a) * K))
    acc = np.zeros(nb)
    cnt = np.zeros(nb, np.int64)
    i = np.arange(n)
    for x, tk in zip(S[ok], times[ok]):
        tt = i - (tk - ref) - ref                        # time relative to the crossing
        j = np.floor((tt - a) * K + 0.5).astype(np.int64)
        m = (j >= 0) & (j < nb)
        np.add.at(acc, j[m], x[m])
        np.add.at(cnt, j[m], 1)
    grid = a + np.arange(nb) / K
    with np.errstate(invalid='ignore', divide='ignore'):
        val = np.where(cnt > 0, acc / np.maximum(cnt, 1), np.nan)
    return grid, val, cnt


def robust_sigma(e):
    """σ from the median absolute deviation (×1.4826) and the number of outliers (> 5σ)."""
    e = np.asarray(e, float)
    e = e[np.isfinite(e)]
    if len(e) < 3:
        return None, 0
    m = np.median(e)
    s = 1.4826 * np.median(np.abs(e - m))
    return float(s), int(np.sum(np.abs(e - m) > 5 * s)) if s > 0 else 0


INV8 = [2, 0, 6, 4, 1, 7, 5, 3]                       # time slot of lane l: ORDER = [1, 4, 0, 7, 3, 6, 2, 5]
SERIES_T0 = 52 * 8                                    # p1.merge: the series starts at lane sample 52 (without lane shifts)


def trigger_moment(raw):
    """scope8 trigger sample (word·16 + byte j) → moment in the p1.merge series: P = word·16 + (j & 8) + slot(j & 7) − 416
    (as P4, 2dec208). 🟡 scope8 takes the lowest byte number, not the earliest time."""
    raw = np.asarray(raw, np.int64)
    j = raw % 16
    return (raw // 16) * 16 + (j & 8) + np.array(INV8)[j & 7] - SERIES_T0


RESID_MAX = 0.15                                      # fit residual / amplitude: beyond this the signal is not a sine


def jitter(times_by_level, level, fs=FS_DEFAULT, trig=None):
    """Jitter of the time estimate (the "< 100 ps" metric), robust (MAD), with the number of outliers.
    Reference — the phase of the COMMON-frequency sine in each segment (independent of offset, gain and level):
      method sine: the time itself comes from this fit → its noise = spread of (left half − right half) / 2
                   (independent estimates; the full fit is √2 times more accurate than the half one);
      fit/linear: spread of (level-crossing time − time by phase) — sees both the noise and the level offset/slope across segments.
    Reliable only for a sine (fit residual ≤ 15 % of amplitude); otherwise reliable = False.
    trig — raw FPGA trigger samples: σ(t − trigger moment) for reference (scope8 — to within one sample)."""
    out = {}
    by = times_by_level
    t = by[level]
    if isinstance(by, Crossings) and by.phase is not None:
        resid = float(np.nanmedian(by.resid))
        out['sine_resid_rel'] = round(resid, 4)
        out['reliable'] = bool(resid <= RESID_MAX)
        if by.method == 'sine':
            # time — level crossing of the fitted sine: error = fit phase noise (half segments) +
            # level offset relative to the fit midpoint across segments (zero drift, DC component noise)
            s1, n1 = robust_sigma((by.half_l - by.half_r) / 2)
            s2, n2 = robust_sigma(t - by.phase)
            sg = None if s1 is None or s2 is None else float(np.hypot(s1, s2))
            nout = max(n1, n2)
            how = 'sine: √(σ_phase² + σ_level²) — phase by segment halves, level against the fit midpoint'
        else:
            sg, nout = robust_sigma(t - by.phase)
            how = 'level-crossing time against the phase of the common-frequency sine'
        if sg is not None:
            out['estimate_sigma_ps'] = sg / fs * 1e12
            out['outliers'] = nout
            out['how'] = how
    else:
        out['reliable'] = False
    if trig is not None:                              # already moments in the series (run: trigger_moment for scope8)
        sg, _ = robust_sigma(t - np.asarray(trig, float))
        if sg is not None:
            out['vs_fpga_trigger_sigma_ps'] = sg / fs * 1e12
    tt = t[np.isfinite(t)]
    if len(tt) >= 3:
        # where the edge lands in the frame: with auto trigger (random phase) ≈ period/√12 — this is not jitter
        out['crossing_spread_ps'] = float(np.std(tt, ddof=1) / fs * 1e12)
    return out


# ---------- P1 record → ET ----------
def run(path, level=None, hyst=None, K=16, method='sine', rising=True, how='fft', out=None, points=200):
    base = path[:-4] if path.endswith(('.npz', '.json')) else path
    z = np.load(base + '.npz')
    m = json.load(open(base + '.json')) if os.path.exists(base + '.json') else {}
    S = z['series'].astype(float)
    if S.shape[0] < 2:
        raise EtError('a series of ≥ 2 segments is needed (scope_frame_capture segments ≥ 2)')
    fs = float(m.get('sample_rate') or FS_DEFAULT)
    amp = float(np.median(S.max(1) - S.min(1)))
    cav = []
    by, level, hyst, f = crossings(S, level, hyst, method, rising, f=None, levels_delta=amp * 0.15)
    if method == 'sine' and np.nanmedian(by.resid) > RESID_MAX:     # not a sine: time by level, not by fit
        cav.append('the signal is not a sine (fit residual %.0f %% of amplitude): time — direct least squares (fit), not by sine'
                   % (np.nanmedian(by.resid) * 100))
        method = 'fit'
        by, level, hyst, f = crossings(S, level, hyst, method, rising, f=f, levels_delta=amp * 0.15)
    t = by[level]
    trig = z['seg_trigger'] if 'seg_trigger' in z.files else None
    if trig is not None and m.get('layout', 'lane_major') == 'lane_major':
        trig = trigger_moment(trig)                 # scope8: word·16 + byte → moment in the series
    jit = jitter(by, level, fs, trig)
    avg, used, (a, b) = average(S, t, how)
    grid, et, cnt = equivalent_time(S, t, K)
    o = out or base + '_et'
    np.savez_compressed(o + '.npz', average=avg.astype(np.float32), et_time=grid.astype(np.float32),
                        et=et.astype(np.float32), et_count=cnt.astype(np.int32), crossings=t, level=level, K=K)
    cov = float((cnt > 0).mean())
    k = max(1, (b - a) // points)
    seg = avg[a:b][: (b - a) // k * k].reshape(-1, k)
    if cov < 0.9:
        fr = np.mod(t[np.isfinite(t)], 1.0)
        bins = len(np.unique(np.floor(fr * K)))
        why = ('phases are not random — the signal is a multiple of the clock (or synchronous with it): %d of %d sample fractions occupied' % (bins, K)
               if bins < K / 2 else 'too few segments for K = %d (≳ 2K needed)' % K)
        cav.append('ET grid filled to %.0f %%: %s' % (cov * 100, why))
    if not (m.get('calibration') or {}).get('file'):
        cav.append('series assembled without lane calibration (shifts/midpoints): the lane seam enters the time estimate and the ET')
    if f is not None:
        cav.append('signal frequency %.6g Hz (median over the first 8 segments)' % (f * fs))
    est = jit.get('estimate_sigma_ps')
    if not jit.get('reliable'):
        cav.append('jitter estimate unreliable (a clean sine is needed: the reference is its phase); jitter_ok is not set')
    if jit.get('outliers'):
        cav.append('time outliers (> 5σ): %d' % jit['outliers'])
    # single-frame noise: S[0] shifted to the same point as the mean frame, minus the mean
    ok = np.isfinite(t)
    ref = float(np.median(t[ok]))
    k0 = int(np.argmax(ok))
    s0 = frac_shift(S[k0], t[k0] - ref) if how != 'linear' else np.interp(np.arange(S.shape[1]) + t[k0] - ref,
                                                                          np.arange(S.shape[1]), S[k0])
    return dict(file=o + '.npz', segments=int(S.shape[0]), used=used, level_codes=round(level, 3), hyst_codes=round(hyst, 3),
                method=method, K=K, et_coverage=round(cov, 4), jitter=jit,
                jitter_ok=bool(jit.get('reliable') and est is not None and est < 100),
                noise_single=float(np.std(s0[a:b] - avg[a:b])),
                average_preview=dict(step=int(k), min=seg.min(1).round(2).tolist(), max=seg.max(1).round(2).tolist()),
                caveats=cav)


def register(tool, data_dir, RO, ToolError):
    @tool(annotations=RO)
    def scope_equivalent_time(file: str, K: int = 16, level: float | None = None, hysteresis: float | None = None,
                              method: str = 'sine', edge: str = 'rise', average_how: str = 'fft') -> dict:
        """ET and averaging by precise time on the PC (docs/59 "ET on the PC") from a P1 record (scope_frame_capture, ≥ 2
        segments of a repetitive signal): fractional level-crossing time in each segment (method sine — sine
        fit, fit — a line through 6 points, linear — two points), frames are aligned; mean frame (noise ↓ √N) and a grid
        K times finer (K ≤ 32). Jitter: σ of the time estimate (target < 100 ps) and relative to the FPGA trigger.
        Level — codes (by default the midpoint). → summary, file NAME_et.npz."""
        if method not in ('sine', 'fit', 'linear') or edge not in ('rise', 'fall') or average_how not in ('fft', 'linear'):
            raise ToolError('method sine|fit|linear, edge rise|fall, average_how fft|linear')
        p = file if os.path.isabs(file) else os.path.join(data_dir(), file)
        try:
            return run(p, level, hysteresis, K, method, edge == 'rise', average_how)
        except (EtError, OSError, KeyError) as e:
            raise ToolError(str(e)) from None
    return scope_equivalent_time
