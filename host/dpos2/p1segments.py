"""Parsing of a saved P1 series (.npz + .json, tools dpos2.mcp2.p1) for acceptance line 1.5 "segments: marks ±1 sample"
and counting of "mixed" ADC codes (glitches) in P1 and P2 recordings. Only reads files on the PC, no device needed (T-051).

What it computes:
  1. mark_vs_edge(): for each segment, the position of the edge in the data (per lane — level crossing with
     hysteresis, linear interpolation, time = 8 * index_in_lane + time_order_of_lane; then the median over lanes)
     minus the segment mark.
     A NEW-format recording (core T-049: the .npz has seg_flags and seg_label) — the refined seg_label mark, only rising-edge frames
     (flag 0x10) are counted, falling edges (0x20) and frames without a rise at the position — as a "dropped" count; the crossing level is the trigger level (from the .json
     'trigger_level_code' or the level parameter; absent — the middle of the swing, flagged). An OLD-format recording (no seg_flags) — as
     before: raw seg_trigger mark, nearest edge of either polarity; flagged "old-format mark".
  2. glitch_lanes(): count of code 255 per lane and by index parity within the lane (a "mixed" code — a mix of bits of neighbouring codes
     at the transition of the top carry); "isolated" — both neighbours in the same lane ≤ 223.
  3. glitch_p2(): the same over a P2 recording (.npy, bytes; phase = index mod 8, parity = index mod 2).
Glitches are not filtered and do not affect the edge position measurement except that the median over lanes is taken.
Missing field/file — a result with status 'no_data' and a reason (the recording format may be extended: extra fields are ignored)."""
import json
import os

import numpy as np

ORDER_DEFAULT = [1, 4, 0, 7, 3, 6, 2, 5]      # lane at clock k (host/dposlib/scope8.py)
NORM_SAMPLES = 1.0                            # acceptance line 1.5: marks ±1 sample (we do not interpret the norm: we print σ and max |d|)
MIN_MEASURED = 10                             # fewer measured frames — verdict "not measured" (ok None), not "passed"
# Threshold of the share of measured frames among rising-edge frames (frames without an edge near the mark). Frames dropped by the core (falling edge, no rise) —
# not here: they make line 1.5 "not counted" (see mark_vs_edge).
MIN_FRACTION = 0.9
F_PLACE, F_RISE, F_FALL = 0x08, 0x10, 0x20    # FRAME_STAT segment flags
GLITCH_CODE = 255
ISOLATED_NEIGHBOUR_MAX = 223


def _base(path):
    p = os.path.expanduser(str(path))
    for ext in ('.npz', '.json', '.npy'):
        if p.endswith(ext):
            return p[:-len(ext)]
    return p


def load_p1(path):
    """→ (dict: lanes, trig, triggered, order, rate) or (None, reason)."""
    base = _base(path)
    f = base + '.npz'
    if not os.path.exists(f):
        return None, 'no file %s' % f
    z = np.load(f, allow_pickle=True)
    if 'lanes' not in z.files:
        return None, 'no lanes in the recording: scope9 design or a recording without lane_major'
    lanes = z['lanes']
    order = ORDER_DEFAULT
    level = None
    lsrc = None
    try:
        with open(base + '.json') as fh:
            meta = json.load(fh)
        order = list(meta.get('lane_order_in_time') or ORDER_DEFAULT)
        level = meta.get('trigger_level_code')
        lsrc = meta.get('trigger_level_source') or ('TRIG_GET' if level is not None else None)
    except (OSError, ValueError):
        pass
    trig = z['seg_trigger'] if 'seg_trigger' in z.files else None
    trd = z['seg_triggered'] if 'seg_triggered' in z.files else np.ones(lanes.shape[0], bool)
    new = 'seg_flags' in z.files and 'seg_label' in z.files          # core format T-049
    return dict(lanes=lanes, trig=trig, triggered=np.asarray(trd, bool), order=order, path=f,
                flags=np.asarray(z['seg_flags'], np.int64) if new else None,
                label=np.asarray(z['seg_label'], np.int64) if new else None,
                level=float(level) if isinstance(level, (int, float)) else None, level_source=lsrc), None


def lane_edges(x, k, centre, amp, t0):
    """Crossings of the level middle with hysteresis in one lane. x — codes (float), k — time order of the lane,
    centre/amp — middle and swing of the lane's levels, t0 — index in the lane of the first element of x.
    → (times in samples, signs +1/−1)."""
    h = max(2.0, 0.06 * amp)
    st = np.zeros(len(x), np.int8)
    st[x > centre + h] = 1
    st[x < centre - h] = -1
    nz = np.flatnonzero(st)
    if nz.size < 2:
        return np.empty(0), np.empty(0, int)
    v = st[nz]
    flip = np.flatnonzero(v[1:] != v[:-1])
    ts, sg = [], []
    for m in flip:
        a, b = nz[m], nz[m + 1]                  # last sample of the old state, first of the new one
        sign = int(v[m + 1])
        seg = x[a:b + 1]
        idx = np.flatnonzero((seg > centre) if sign > 0 else (seg < centre))
        j = a + (int(idx[0]) if idx.size else b - a)
        j = max(j, a + 1)
        x0, x1 = x[j - 1], x[j]
        fr = 0.0 if x1 == x0 else float(np.clip((centre - x0) / (x1 - x0), 0.0, 1.0))
        ts.append(8.0 * (t0 + j - 1 + fr) + k)
        sg.append(sign)
    return np.array(ts), np.array(sg, int)


def mark_vs_edge(rec, window=150, offset=0.0, min_lanes=4, level=None):
    """Comparison of the segment mark with the edge. window — search half-width in lane indices (×8 samples).
    offset — known constant shift, samples (default 0: the norm is absolute).
    level — trigger level in codes (new-format recording only; otherwise from the .json 'trigger_level_code', otherwise the middle of the swing).
    Verdict ok: True/False by the norm NORM_SAMPLES (max |d|); None ("not measured") — fewer than MIN_MEASURED frames measured or
    less than MIN_FRACTION of candidate frames."""
    L, trig, trd, order = rec['lanes'], rec['trig'], rec['triggered'], rec['order']
    flags, label = rec.get('flags'), rec.get('label')
    new = flags is not None
    if trig is None and not new:
        return dict(status='no_data', reason='no seg_trigger (segment marks) in the recording')
    marks = label if new else trig
    S, NL, N = L.shape
    ktime = {lane: k for k, lane in enumerate(order)}
    f = L.astype(np.float32)
    lo = np.percentile(f, 10, axis=(0, 2))
    hi = np.percentile(f, 90, axis=(0, 2))
    mid = (lo + hi) / 2
    lvl = level if level is not None else rec.get('level')
    lsrc = 'parameter' if level is not None else (rec.get('level_source') or 'record')
    if lvl is not None:
        centre = lvl + (mid - mid[hi - lo >= 8].mean())             # trigger level on each lane's scale (lane zeros accounted for)
        level_src = 'trigger level %g codes (source: %s)' % (lvl, lsrc)
    else:
        centre = mid
        level_src = 'middle of the swing (trigger level not set)'
    d, dm, pol, used = [], [], [], []
    skipped = dict(not_triggered=0, no_edge=0)
    rejected = dict(fall=0, no_rise=0)
    cand = 0                                             # rising-edge frames (or all triggered ones in the old format)
    for s in range(S):
        if not trd[s]:
            skipped['not_triggered'] += 1
            continue
        if new:                                          # rising-edge frames only; the rest — as a count, not in the sample
            fl = int(flags[s])
            if not fl & F_RISE:
                rejected['fall' if fl & F_FALL else 'no_rise'] += 1
                continue
        cand += 1
        m = int(marks[s])
        c = m // 8
        a0, a1 = max(c - window, 0), min(c + window, N)
        found = []
        for l in range(NL):
            if hi[l] - lo[l] < 8:
                continue
            ts, sg = lane_edges(f[s, l, a0:a1], ktime.get(l, l), centre[l], hi[l] - lo[l], a0)
            if new:
                ts, sg = ts[sg > 0], sg[sg > 0]
            if ts.size:
                i = int(np.argmin(np.abs(ts - m)))
                found.append((ts[i], sg[i]))
        if len(found) < min_lanes:
            skipped['no_edge'] += 1
            continue
        ts = np.array([c_[0] for c_ in found])
        sg = np.array([c_[1] for c_ in found])
        sign = 1 if (sg > 0).sum() >= (sg < 0).sum() else -1
        sel = ts[sg == sign]
        d.append(float(np.median(sel)) - m - offset)
        dm.append(float(np.mean(sel)) - m - offset)
        pol.append(sign)
        used.append(s)
    if not d and new and lvl is not None and rejected['fall'] + rejected['no_rise']:      # all frames dropped by the core (decision 2026-11-16 (3))
        rj = rejected['fall'] + rejected['no_rise']
        why = ('NOT COUNTED: the core dropped %d of %d triggered frames (falling %d, no rise at the position %d); 0 rising-edge frames measured'
               % (rj, rj + cand, rejected['fall'], rejected['no_rise']))
        return dict(status='no_data', reason=why, verdict='not_counted', not_counted=why, skipped=skipped, rejected=rejected,
                    segments=S, label_format='new')
    if not d:
        return dict(status='no_data', reason='no edges found near the marks (no signal in the ±%d sample window)' % (8 * window)
                    + ('' if not new else '; frames dropped: falling %d, no rise at the position %d' % (rejected['fall'], rejected['no_rise'])),
                    skipped=skipped, rejected=rejected if new else None, segments=S, label_format='new' if new else 'old')
    d, dm, pol = np.array(d), np.array(dm), np.array(pol)
    mx = float(np.abs(d).max())
    rej_total = rejected['fall'] + rejected['no_rise']
    fired = cand + rej_total                              # all triggered frames, including those dropped by the core
    # A mark beyond the search window (no edge) is "mark not at the edge", not a skip: it fails the verdict (SEC-T-053 F-3).
    ok = bool(mx <= NORM_SAMPLES) and skipped['no_edge'] == 0
    # Rule: ±1 sample — for EVERY frame (largest deviation), from the TRIGGER LEVEL.
    # No trigger level → "not measured"; the core dropped frames (falling, no rise) → "not counted" with numbers (ok False).
    not_measured = not_counted = None
    if lvl is None:
        not_measured = 'trigger level unknown (not in the recording and not set): the deviation from the trigger level cannot be measured'
    elif not new and int((pol < 0).sum()):                 # old-format recording: no core flags — polarity from the data, same rule (SEC-T-056 F-3)
        nf = int((pol < 0).sum())
        not_counted = ('NOT COUNTED (old-format recording, without core flags): falling-edge triggers %d of %d frames (polarity determined from the data); '
                       'largest deviation over all measured %.2f samples (norm ±%g)' % (nf, len(d), mx, NORM_SAMPLES))
    elif rej_total:
        not_counted = ('NOT COUNTED: the core dropped %d of %d triggered frames (falling %d, no rise at the position %d); %d rising-edge frames measured, '
                       'their largest deviation from the trigger level %.2f samples (norm ±%g)'
                       % (rej_total, fired, rejected['fall'], rejected['no_rise'], len(d), mx, NORM_SAMPLES))
    elif len(d) < MIN_MEASURED:
        not_measured = '%d frames measured, at least %d needed' % (len(d), MIN_MEASURED)
    elif cand and len(d) / cand < MIN_FRACTION:
        not_measured = ('%d of %d rising-edge frames measured (%.0f %%, at least %.0f %% needed): no edge found near the mark %d'
                        % (len(d), cand, 100 * len(d) / cand, 100 * MIN_FRACTION, skipped['no_edge']))
    verdict = 'not_measured' if not_measured else 'not_counted' if not_counted else 'ok' if ok else 'fail'
    out = dict(status='ok', segments=S, measured=len(d), candidates=cand, fired=fired, fraction=len(d) / fired if fired else 0.0, skipped=skipped, offset_applied=offset,
               label_format='new' if new else 'old', level=level_src,
               mean=float(d.mean()), median=float(np.median(d)), sigma=float(d.std()), range=float(np.ptp(d)),
               min=float(d.min()), max=float(d.max()), max_abs=mx,
               sigma_rise=float(d[pol > 0].std()) if (pol > 0).any() else None,
               sigma_fall=float(d[pol < 0].std()) if (pol < 0).any() else None,
               rises=int((pol > 0).sum()), falls=int((pol < 0).sum()),
               after_const_shift=dict(sigma=float(d.std()), range=float(np.ptp(d)),
                                      max_abs=float(np.abs(d - np.median(d)).max())),
               by_mean_of_lanes=dict(sigma=float(dm.std()), mean=float(dm.mean()), max_abs=float(np.abs(dm).max()),
                                     note='for reference: the same, but the mean over lanes instead of the median (SEC-T-049 measure)'),
               norm=NORM_SAMPLES, ok=None if not_measured else (False if not_counted else ok), would_be_ok=ok,
               not_measured=not_measured, not_counted=not_counted, verdict=verdict,
               d=d.tolist(), polarity=pol.tolist(), segs=used)
    out['level_known'] = lvl is not None
    out['level_value'] = lvl
    out['level_source'] = lsrc if lvl is not None else None
    if new:
        out['rejected'] = rejected
        out['rejected_total'] = rej_total
    else:
        out['note'] = 'old-format mark (raw seg_trigger, without core flags T-049)'
    return out


def glitch_lanes(rec):
    """Code 255 per lane and by index parity within the lane (P1)."""
    L = rec['lanes']
    m = L == GLITCH_CODE
    per_lane = m.sum(axis=(0, 2))
    even = m[:, :, 0::2].sum(axis=(0, 2))
    odd = m[:, :, 1::2].sum(axis=(0, 2))
    iso = np.zeros_like(m)
    iso[:, :, 1:-1] = m[:, :, 1:-1] & (L[:, :, :-2] <= ISOLATED_NEIGHBOUR_MAX) & (L[:, :, 2:] <= ISOLATED_NEIGHBOUR_MAX)
    return dict(status='ok', code=GLITCH_CODE, samples=int(L.size), total=int(per_lane.sum()), per_lane=per_lane.tolist(),
                even=even.tolist(), odd=odd.tolist(), isolated=int(iso.sum()), isolated_per_lane=iso.sum(axis=(0, 2)).tolist(),
                segments_with=int((m.sum(axis=(1, 2)) > 0).sum()),
                parity_by_lane=['even' if even[i] > odd[i] else ('odd' if odd[i] > even[i] else '—') if per_lane[i] else '—'
                                for i in range(L.shape[1])])


def glitch_p2(path, chunk=1 << 22):
    """Code 255 in a P2 recording (.npy, uint8, contiguous): by phase (index mod 8) and parity; isolated — neighbours ±8 ≤ 223."""
    base = _base(path)
    f = base + '.npy'
    if not os.path.exists(f):
        return dict(status='no_data', reason='no file %s' % f)
    a = np.load(f, mmap_mode='r')
    if a.dtype != np.uint8 or a.ndim != 1:
        return dict(status='no_data', reason='P2 recording is not 1-D uint8 (dtype %s, shape %s)' % (a.dtype, a.shape))
    n = a.shape[0]
    chunk -= chunk % 8
    phase = np.zeros(8, np.int64)
    iso = np.zeros(8, np.int64)
    top = 0
    for s in range(0, n, chunk):
        lo_ = max(s - 8, 0)
        x = np.asarray(a[lo_:min(s + chunk + 8, n)])
        off = s - lo_
        core = x[off:off + chunk]
        m = core == GLITCH_CODE
        ph = (np.arange(core.size) + s) % 8
        phase += np.bincount(ph[m], minlength=8)
        prv = x[off - 8:off - 8 + core.size] if off >= 8 else np.concatenate((np.zeros(8, np.uint8), x[:off + core.size - 8]))[off:off + core.size]
        nxt = np.concatenate((x[off + 8:off + 8 + core.size], np.zeros(8, np.uint8)))[:core.size]
        ok = m & (prv <= ISOLATED_NEIGHBOUR_MAX) & (nxt <= ISOLATED_NEIGHBOUR_MAX)
        iso += np.bincount(ph[ok], minlength=8)
        top = max(top, int(core[~m].max()) if (~m).any() else 0)
    even, odd = int(phase[0::2].sum()), int(phase[1::2].sum())
    return dict(status='ok', code=GLITCH_CODE, samples=int(n), total=int(phase.sum()), per_phase=phase.tolist(),
                even=even, odd=odd, isolated=int(iso.sum()), max_other_code=top,
                )


def fmt_edges(r):
    if r['status'] != 'ok':
        return 'mark vs edge: no data — %s' % r['reason']
    head = ('new-format mark (refined, rises only), edge from: %s; frames dropped: falling %d, no rise at the position %d'
            % (r['level'], r['rejected']['fall'], r['rejected']['no_rise'])) if r['label_format'] == 'new' else \
        'old-format mark (raw, any polarity), edge from: %s' % r['level']
    if not r.get('level_known'):
        head += '\nWARNING: trigger level unknown — the edge here is taken at the middle of the swing, verdict "not measured"; set --level'
    return (head + '\nmark vs edge (samples): σ %.2f, swing %.1f, mean %+.1f, median %+.1f, largest per-frame deviation %.1f; '
            'after subtracting the constant shift: σ %.2f, swing %.1f, max |d| %.1f; frames measured %d of %d triggered '
            '(skipped: %s); by polarity: rise %d, fall %d (σ %s / %s); for reference, mean over lanes instead of the median: '
            'σ %.2f, mean %+.1f, max |d| %.1f'
            % (r['sigma'], r['range'], r['mean'], r['median'], r['max_abs'], r['after_const_shift']['sigma'],
               r['after_const_shift']['range'], r['after_const_shift']['max_abs'], r['measured'], r['fired'], r['skipped'],
               r['rises'], r['falls'], '—' if r['sigma_rise'] is None else '%.2f' % r['sigma_rise'],
               '—' if r['sigma_fall'] is None else '%.2f' % r['sigma_fall'],
               r['by_mean_of_lanes']['sigma'], r['by_mean_of_lanes']['mean'], r['by_mean_of_lanes']['max_abs']))


def analyze_p1(path, window=150, offset=0.0, level=None):
    rec, why = load_p1(path)
    if rec is None:
        no = dict(status='no_data', reason=why)
        return dict(edges=no, glitch=no)
    return dict(edges=mark_vs_edge(rec, window, offset, level=level), glitch=glitch_lanes(rec), path=rec['path'])
