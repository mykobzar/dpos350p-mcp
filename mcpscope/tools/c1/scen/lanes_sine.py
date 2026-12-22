"""F1-S return 1 (Ch-010, No. 187): order and phases of the eight lanes from the generator sine on CH1 — computed on the PC
by the r8 method ("can the state be known", "from the signal — lane δ"), for the BASE stream.

Data: for each lane L = 0…7 — a stream frame of that lane (0x0A01 = L) with the A8.4 header (0x0A07 = 1): the ts mark — count of input
words (16 ADC samples) at the clock of the first data byte; data — samples of lane L in a row, 2 per input word (8 lanes × 2 = 16).
Time of sample j of lane L: t = ts·16 + 8·j + place(L) + δ(L) [ADC samples], place(L) — position of the lane in the order 0x0108…0x010F
(S1 A6: "which lane is at which place"), δ(L) — the deviation being searched for (r8: "lane δ", boot state).
The sine frequency is known: f = CLK1·K/N (C1TEST table), fs = ADC clock × 10 — from the same MS5351M crystal; for each lane
a sine is fitted by least squares at the known frequency (like `tools/scope_freq.py` — amplitude and phase), the phase gives
the time of the first sample, and from it — δ(L). The boot state is the vector δ(L) − δ(lane at place 0). Comparing boots: the same
if |difference| ≤ 0.3 sample for each lane (r8: the state step is 2 samples, the residual ≤ 0.3 for "healthy" lanes).
No signal (amplitude below 8 codes on any lane, or a bad fit) — the result is "undetermined" with a reason."""
import math

import numpy as np

AMP_MIN = 8.0          # codes: less — no signal (8 bits, noise ≈ 1 code)
RESID_MAX = 0.35       # ratio of the residual RMS to the amplitude: more — not a sine
SAME_TOL = 0.3         # samples


def wrap(x, period):
    """Wrap into [−P/2, P/2): δ and their differences are known only modulo the sine period."""
    return (x + period / 2) % period - period / 2


def rec_state(sine):
    """State δ(L) − δ(0), wrapped by the period P = fs/f, from the `sine` record of a series (lanes.json): old records store an unwrapped
    `state` — we wrap it (the same as recomputing from fit[L].delta). → {int lane: δ} or None if there is no period."""
    f, fs = sine.get('f'), sine.get('fs')
    if not f or not fs:
        return None
    p = fs / f
    return {int(x): round(wrap(v, p), 2) for x, v in sine['state'].items()}


def fit_lane(data, ts, slot, f_over_fs):
    """→ dict(amp, resid, delta) for the data of one lane (without the header)."""
    y = np.asarray(data, dtype=float)
    j = np.arange(len(y))
    w = 2 * math.pi * f_over_fs
    tt = ts * 16.0 + 8.0 * j + slot                       # time without δ
    A = np.column_stack([np.sin(w * tt), np.cos(w * tt), np.ones_like(tt)])
    (a, b, c), *_ = np.linalg.lstsq(A, y, rcond=None)
    amp = math.hypot(a, b)
    resid = float(np.std(y - A @ np.array([a, b, c])))
    # y = amp·sin(w·(tt + δ)) → a = amp·cos(wδ), b = amp·sin(wδ)
    delta = math.atan2(b, a) / w if amp > 0 else float('nan')
    period = 1.0 / f_over_fs
    delta = wrap(delta, period)
    return dict(amp=round(amp, 2), resid=round(resid / amp, 3) if amp else None, delta=round(delta, 3), mid=round(c, 1))


def analyse(frames, order, f_over_fs):
    """frames: {lane: (ts, data)}; order: 8 lane numbers by place (0x0108…). → dict(ok: True/None, why, lanes, state)."""
    slot = {ln: i for i, ln in enumerate(order)}
    lanes = {}
    for ln in range(8):
        if ln not in frames:
            return dict(ok=None, why='no frame of lane %d' % ln, lanes=lanes, state=None)
        ts, d = frames[ln]
        lanes[ln] = fit_lane(d, ts, slot[ln], f_over_fs)
    weak = [ln for ln, r in lanes.items() if r['amp'] < AMP_MIN or (r['resid'] or 9) > RESID_MAX]
    if weak:
        return dict(ok=None, lanes=lanes, state=None,
                    why='no signal or not a sine on lanes %s (amplitude %s codes): CH1 probe on the generator output? the CH1 range '
                        'after boot is the coarsest (S1 A11), C1TEST does not switch relays' % (
                            weak, [lanes[ln]['amp'] for ln in weak]))
    ref = lanes[order[0]]['delta']
    state = {ln: round(wrap(lanes[ln]['delta'] - ref, 1.0 / f_over_fs), 2) for ln in range(8)}
    return dict(ok=True, why='', lanes=lanes, state=state)


def diffs(states, period=None):
    """Differences of each vector from the first, per lane; with period — wrapped by the period. → [{lane: difference}]."""
    base = states[0]
    return [{ln: (wrap(s[ln] - base[ln], period) if period else s[ln] - base[ln]) for ln in base} for s in states]


def same(states, tol=SAME_TOL, period=None):
    """states: list of vectors {lane: δ}; period — P = fs/f (samples): the difference is wrapped into ±P/2.
    → (whether they are the same, the largest absolute difference)."""
    worst = max(abs(v) for d in diffs(states, period) for v in d.values())
    return worst <= tol, round(worst, 3)


JUMP_TOL = 2.0         # samples: a "by 8" jump — the difference from the first frame is within ±2 of a multiple of 8 (and not small)
JUMP_MIN = 4.0         # samples: a smaller difference is not counted as a jump (too small even for half a word)


def _circ_spread(vals, mod):
    """Spread on a circle of length mod: mod minus the largest gap between neighbouring values (values around ±mod/2 do not give ≈ mod)."""
    if not vals:
        return None
    v = sorted(x % mod for x in vals)
    gaps = [b - a for a, b in zip(v, v[1:])] + [v[0] + mod - v[-1]]
    return round(mod - max(gaps), 2)


def frame_stats(all_frames, order, f_over_fs):
    """F1.3-V (analysis G1): lane δ for each frame; a stream frame starts at any PCLK clock, and a single frame may have δ
    +8 samples (half an input word). all_frames: {lane: [(ts, data), …]}. An analysis technique — NOT the comparison result (that one has no wrap
    by 8, only by the period P). → dict(ref, ref_delta [reference δ per frame], lanes {lane: dict(delta [per frame], diff [δ_k(L) −
    δ_k(reference), wrapped by P], fold8 [diff modulo 8, ±4], jumps [number of frames with a jump by 8 against the first], spread8)})."""
    period = 1.0 / f_over_fs
    slot = {ln: i for i, ln in enumerate(order)}
    dl = {ln: [fit_lane(d, ts, slot[ln], f_over_fs)['delta'] for ts, d in fr] for ln, fr in all_frames.items()}
    ref = order[0]
    rd = dl[ref]
    out = {}
    for ln, ds in dl.items():
        diff = [round(wrap(a - b, period), 2) for a, b in zip(ds, rd)]
        fold8 = [round(wrap(x, 8.0), 2) for x in diff]
        jumps = sum(1 for x in diff[1:] if abs(wrap(x - diff[0], period)) >= JUMP_MIN and abs(wrap(x - diff[0], 8.0)) < JUMP_TOL)
        out[ln] = dict(delta=ds, diff=diff, fold8=fold8, jumps=jumps,
                       spread8=_circ_spread(fold8, 8.0))
    rj = sum(1 for x in rd[1:] if abs(wrap(x - rd[0], period)) >= JUMP_MIN and abs(wrap(x - rd[0], 8.0)) < JUMP_TOL)
    return dict(ref=ref, ref_delta=rd, ref_jumps=rj, lanes=out)


BAD_THR = 4.0          # codes: a sample is glitched if it deviates from the fitted sine by more (analysis method 2, F1.3)


def bad_count(data, ts, slot, f_over_fs, thr=BAD_THR):
    """F1.3-G: number of glitched samples in a lane frame. Method: least-squares fit of a sine of known frequency (like fit_lane), then
    two more times (three fits in all) — a fit only over the samples that deviated from the previous fit by no more than thr, and recomputing the deviations; a glitched sample —
    |code − fit| > thr by the final fit. This way glitches (a mix of bits at the latch boundary) do not pull the fit.
    → dict(bad, n, amp, delta [samples, modulo P], resid [RMS of non-glitched samples, codes])."""
    y = np.asarray(data, dtype=float)
    j = np.arange(len(y))
    w = 2 * math.pi * f_over_fs
    tt = ts * 16.0 + 8.0 * j + slot
    A = np.column_stack([np.sin(w * tt), np.cos(w * tt), np.ones_like(tt)])
    mask = np.ones(len(y), dtype=bool)
    for _ in range(3):
        coef, *_ = np.linalg.lstsq(A[mask], y[mask], rcond=None)
        res = y - A @ coef
        mask = np.abs(res) <= thr
        if mask.sum() < 8:
            break
    a, b, c = coef
    amp = math.hypot(a, b)
    delta = wrap(math.atan2(b, a) / w, 1.0 / f_over_fs) if amp > 0 else float('nan')
    good = res[mask]
    return dict(bad=int((~mask).sum()), n=len(y), amp=round(amp, 2), delta=round(delta, 3),
                resid=round(float(np.std(good)), 3) if len(good) else None)
