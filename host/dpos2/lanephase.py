"""Clock phase state of the scope8 ADC lanes after loading the design (T-060): on a signal — the delay
of lane 6 relative to the others (δ6) and the state number k = 0…3; without a signal — which lane produces glitches on a flat line.
Pure numpy calculations, no device needed. Writes nothing to the FPGA (measurement only)."""
import numpy as np

OSER = (0, 1, 2, 3, 4, 5, 7)            # lanes on OSER8; lane 6 — ODDR, stays in place
D6_CENTERS = (1.34, 3.29, 5.43, 7.40)   # δ6 (samples at 950 MSa/s) in states k = 0…3 (k = 3 — estimate, not observed)
D6_TOL = 0.8                            # farther from the nearest centre (modulo 8) — state "unknown"
UNSTABLE_SD = 1.0                       # σ of a lane's δ between frames above this — the lane is at the capture boundary (mix of two clocks)
SICK_SHARE = 0.03                       # lane glitch share from which it is "sick" on a flat line
SICK_RATIO = 3.0                        # and this many times larger than the second largest
SICK_TO_K = {1: 0, 4: 1, 0: 1, 7: 2, 3: 3}     # per the lane analysis: which lane is sick in state k (on a flat line at 127/128)
SAME_DELTA = 0.5                        # captures are "the same state": δ of (stable) lanes differ by no more than this (samples)


def anchor_delta(delta):
    """Lane δ (relative to the median phase of all eight) → relative to the majority of OSER8 lanes without wrap: the smallest group modulo the clock (8) is zero."""
    d = np.asarray(delta, float)
    o = d[list(OSER)]
    base = np.median(o - 8 * np.round((o - o.min()) / 8))
    return d - base


def circ(x, period=8.0):
    return (np.asarray(x, float) + period / 2) % period - period / 2


def state_of_d6(d6):
    """δ6 → (k or None, distance to the centre of k)."""
    dist = [abs(float(circ(d6 - c))) for c in D6_CENTERS]
    k = int(np.argmin(dist))
    return (k if dist[k] <= D6_TOL else None), dist[k]


def phase_from_stats(stats):
    """stats from lanes_from_frames (delta, delta_sd, glitches) → dict(d6, k, k_dist, delta (relative to the majority), shift8 (whole clocks
    per lane, lane 6 — 0), unstable (lanes), glitches, ok). Without delta (no positions) → ok False."""
    if not stats or 'delta' not in stats:
        return dict(ok=False, k=None, glitches=list((stats or {}).get('glitches', [])))
    dd = anchor_delta(stats['delta'])
    sd = np.asarray(stats.get('delta_sd', [0] * 8), float)
    k, dist = state_of_d6(float(dd[6]))
    shift8 = [0 if l == 6 else int(round(dd[l] / 8)) for l in range(8)]
    return dict(ok=True, d6=float(dd[6]), k=k, k_dist=float(dist), delta=[float(v) for v in dd], shift8=shift8,
                unstable=[l for l in range(8) if sd[l] > UNSTABLE_SD], glitches=[int(v) for v in stats.get('glitches', [])])


def phase_of(res):
    """Result of lanes_from_frames / lanes.json (with phase or only with stats) → phase."""
    if res.get('phase'):
        return res['phase']
    return phase_from_stats(res.get('stats'))


def phases_same(a, b):
    """Is the state of two captures the same? k is the same (known) and δ of stable lanes (both sides) is within SAME_DELTA;
    whole-clock lane shifts are the same. → dict(same, why[], d_max)."""
    why = []
    if not a.get('ok') or not b.get('ok'):
        return dict(same=False, why=['no lane positions in one of the captures'], d_max=None)
    if a['k'] is None or b['k'] is None:
        why.append('state k undetermined (δ6 %.2f and %.2f)' % (a['d6'], b['d6']))
    elif a['k'] != b['k']:
        why.append('state k %d vs %d' % (a['k'], b['k']))
    skip = set(a['unstable']) | set(b['unstable'])
    ok = [l for l in range(8) if l not in skip]
    da = np.asarray(a['delta'], float)[ok]
    db = np.asarray(b['delta'], float)[ok]
    dm = float(np.abs(da - db).max()) if ok else 0.0
    if dm > SAME_DELTA:
        why.append('lane δ diverged by %.2f samples' % dm)
    sa = [a['shift8'][l] for l in ok]
    sb = [b['shift8'][l] for l in ok]
    if sa != sb:
        why.append('whole-clock lane shifts %s vs %s' % (a['shift8'], b['shift8']))
    return dict(same=not why, why=why, d_max=round(dm, 3), unstable=sorted(skip))


def glitch_share(L, thr_codes=24):
    """P1 frames (S, 8, n) → glitch share per lane: a code farther than thr from the mean of its two neighbours in the same lane."""
    x = np.asarray(L).astype(np.int16)
    bad = np.abs(2 * x[..., 1:-1] - x[..., :-2] - x[..., 2:]) > 2 * thr_codes
    return [float(bad[:, l].mean()) for l in range(x.shape[1])]


def sick_lane(shares):
    """Glitch shares → dict(lane or None, share, k from the table or None, quiet)."""
    s = np.asarray(shares, float)
    o = np.argsort(-s)
    top, second = float(s[o[0]]), float(s[o[1]])
    lane = int(o[0]) if top >= SICK_SHARE and top >= SICK_RATIO * second else None
    return dict(lane=lane, share=top, k=SICK_TO_K.get(lane) if lane is not None else None, shares=[float(v) for v in s])


def flat_quiet(L, sigma_max=6.0):
    """Is the input quiet? Median over lanes of the code σ (without glitches) ≤ sigma_max."""
    x = np.asarray(L).astype(float)
    return bool(np.median([x[:, l].std() for l in range(x.shape[1])]) <= sigma_max)


def table(loads):
    """loads — list of load records (dict with n, tag, usercode, signal{k,d6,...}, flat{lane,share,k}, tb{k_back,...}) → lines
    of the summary table: "k from signal ↔ sick lane on a flat line ↔ k after a frequency change" and conclusions."""
    lines = ['load | k from signal (δ6) | sick lane without signal (share) → k | k after frequency change there and back | per-clock lane shifts']
    for L in loads:
        sg, fl, tb = L.get('signal') or {}, L.get('flat') or {}, L.get('tb') or {}
        lines.append('%-8s | %s (δ6 %s) | %s | %s | %s' % (
            L.get('tag', '?'), sg.get('k') if sg.get('k') is not None else '?',
            '%.2f' % sg['d6'] if sg.get('d6') is not None else '—',
            ('lane %d (%.0f %%) → k %s' % (fl['lane'], 100 * fl['share'], fl['k']) if fl.get('lane') is not None
             else ('no sick lane' if fl else 'not measured')),
            ('k %s%s' % (tb.get('k_back'), ' (CHANGED)' if tb.get('changed') else ' (same)') if tb else 'not measured'),
            sg.get('shift8', '—')))
    return lines


def verdicts(loads):
    """Conclusions on the analysis hypotheses: → list of (name, 'confirmed'|'refuted'|'no data', explanation)."""
    out = []
    ks = [L['signal']['k'] for L in loads if (L.get('signal') or {}).get('k') is not None]
    unk = [L.get('tag') for L in loads if (L.get('signal') or {}).get('ok') and L['signal'].get('k') is None]
    # four states (H1/H4): all δ6 fall on four centres
    if not loads:
        return [('all', 'no data', 'not a single load')]
    if unk:
        out.append(('H1: four states k (δ6 at centres 1.3 / 3.3 / 5.4 / 7.4)', 'refuted',
                    'δ6 outside the centres in loads %s' % unk))
    elif ks:
        out.append(('H1: four states k (δ6 at centres 1.3 / 3.3 / 5.4 / 7.4)', 'confirmed' if len(ks) >= 2 else 'no data',
                    'k per load: %s' % ks))
    else:
        out.append(('H1: four states k', 'no data', 'state undetermined from the signal in every load'))
    out.append(('H4: k = 3 occurs', 'confirmed' if 3 in ks else 'no data', 'seen: %s' % sorted(set(ks))))
    # without a signal: sick lane ↔ k
    pairs = [(L['flat']['k'], L['signal']['k']) for L in loads
             if (L.get('flat') or {}).get('lane') is not None and (L.get('signal') or {}).get('k') is not None]
    nofl = [L.get('tag') for L in loads if L.get('flat') and L['flat'].get('lane') is None and (L.get('signal') or {}).get('k') is not None]
    if pairs:
        bad = [p for p in pairs if p[0] != p[1]]
        out.append(('Method without a signal: the sick lane on a flat line gives k', 'refuted' if bad else
                    ('confirmed' if len(pairs) >= 2 else 'no data'),
                    '%d of %d agree%s' % (len(pairs) - len(bad), len(pairs), '; without a sick lane: %s' % nofl if nofl else '')))
    else:
        out.append(('Method without a signal: the sick lane on a flat line gives k', 'no data',
                    'no load with both a sick lane and k from the signal'))
    # frequency change (H2)
    tbs = [L['tb'] for L in loads if (L.get('tb') or {}).get('k_before') is not None and L['tb'].get('k_back') is not None]
    ch = [t for t in tbs if t['changed']]
    if ch:
        out.append(('H2: frequency change there and back changes k', 'confirmed', 'changed in %d of %d checks' % (len(ch), len(tbs))))
    elif len(tbs) >= 3:
        out.append(('H2: frequency change there and back changes k', 'refuted', 'did not change in %d checks (under H2 probability 1/4 each)' % len(tbs)))
    else:
        out.append(('H2: frequency change there and back changes k', 'no data',
                    '%d checks, did not change (under H2 probability 1/4 each; need ≥ 3)' % len(tbs)))
    # reproducibility: loads with one k
    out.append(('The state is the same in all loads', 'confirmed' if len(ks) >= 2 and len(set(ks)) == 1 else
                ('refuted' if len(set(ks)) > 1 else 'no data'), 'k: %s' % ks))
    # H3: lanes at the boundary — a mix
    st = [(L.get('tag'), (L.get('signal') or {}).get('unstable') or []) for L in loads]
    out.append(('H3: a lane at the capture boundary — a mix of two clocks (σ δ between frames > %.1f)' % UNSTABLE_SD,
                'confirmed' if any(u for _, u in st) else 'no data',
                'unstable lanes: %s' % [(t, u) for t, u in st if u]))
    return out
