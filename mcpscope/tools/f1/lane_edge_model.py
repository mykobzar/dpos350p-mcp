#!/usr/bin/env python3
"""F1.4-B: margin of the lane data line position with a single Q0 edge (variant a′) and with an edge chosen per lane (variant a) —
per the model of the lane delay method analysis (§0, §4) and the raw `--lane-window` bands (Q0 edge).

  python3 -m mcpscope.tools.f1.lane_edge_model [--hw 16] [--rates 850,950,1000] [--json OUTPUT]

Model 🟡 (analysis §0): centre of the error band on the Q0 edge, ns: x = (a·T − c) mod T, T = 8 / f (lane clock, f in GHz),
a = 2 − k/8 (k — slot of the lane clock pattern, analysis §4), c — a lane constant (FPGA clock → ADC → data into the FPGA), position = x / step,
line step 29 ps (FPGA pin map, measured: 66 steps = 1.94 ns ✅). Bands repeat every T/step; on the Q1 edge the sample is T/2 later
(UG289E table/fig. 4-3: Q0 — two flip-flops on the rising edge, Q1 — on the falling and then on the rising edge; `models_f1.v` IDDR), so the band centre
on Q1 = x + T/2.

c of each lane is not fitted to a single point: the WHOLE set of c (step 5 ps) consistent with the Q0 measurements is taken (band present — centre within
±8 positions of the middle of the measured one; band runs into edge 0/127 — band edge within ±8 of the measured one with a half-width of 5…13; no
band — no centre in −5…132). Margin of position p — the smallest over clocks and over the whole set of c distance from p to a band
(centre ± hw positions, per the analysis ±16), in positions and in ns (× 29 ps).

Whole shift: word number N = floor((a·T − c + e·T/2 − d) / T) (without wrapping by T, d = p·step) — by how many PCLK cycles the lane
word lags the ADC sample in the accepted model. Per clock N must be the same for all lanes; a difference of 1 means the lane samples are shifted
by 8 (aligned by bit 0x0130 "lane one cycle earlier", `mcb_word.v:32-33`), otherwise the 0x0108 order is wrong. With c from
a wide set N may be ambiguous — all values are printed."""
import argparse, json, math, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '../../..'))
sys.path.insert(0, ROOT)
from mcpscope.tools.f1 import dat_dly_calc as D  # noqa: E402

TAP = 0.029                                   # ns per position (FPGA pin map: 66 steps = 1.94 ns)
K = {0: 0, 1: 6, 2: 4, 3: 2, 4: 7, 5: 5, 6: 4, 7: 1}   # analysis §4: slots k; lane 6 (ODDR) — a = 1.5 → k = 4
HW_OBS = (5, 13)                              # half-width of the measured bands, positions (smallest — lane 3 at 1000, largest — 26/2)
TOL = 8                                       # measurement step


def T(rate):
    return 8.0 / (int(rate) / 1000.0)


def centers(c, a, rate, edge):
    """→ band centres (positions) of all images that fall into −200…330."""
    t = T(rate)
    x = ((a * t - c) % t) + (t / 2 if edge else 0)
    per = t / TAP
    out, n = [], -3
    while n < 4:
        v = x / TAP + n * per
        if -200 <= v <= 330:
            out.append(v)
        n += 1
    return out


def consistent(obs, a):
    """obs: {clock: [(lo, hi)]} of Q0 bands (empty — no band) → list of c (ns) consistent with all clocks."""
    ok = []
    for i in range(0, 4000):
        c = i * 0.005
        good = True
        for rate, bands in obs.items():
            cs = centers(c, a, rate, 0)
            if not bands:
                if any(-5 <= v <= 132 for v in cs):
                    good = False
            for lo, hi in bands:
                if lo > 0 and hi < 127:
                    m = (lo + hi) / 2.0
                    hit = any(abs(v - m) <= TOL for v in cs)
                elif lo == 0 and hi < 127:
                    hit = any(hi - TOL - HW_OBS[1] <= v <= hi + TOL - HW_OBS[0] for v in cs)
                elif lo > 0 and hi == 127:
                    hit = any(lo + HW_OBS[0] - TOL <= v <= lo + HW_OBS[1] + TOL for v in cs)
                else:
                    hit = True
                if not hit:
                    good = False
            if not good:
                break
        if good:
            ok.append(c)
    return ok


def margin(p, cs, a, rates, edge, hw):
    m = None
    for c in cs:
        for r in rates:
            for v in centers(c, a, r, edge):
                d = max(0.0, abs(p - v) - hw) if abs(p - v) > hw else -(hw - abs(p - v))
                m = d if m is None else min(m, d)
    return m


def best(cs, a, rates, edge, hw, same_shift=False):
    """same_shift — only positions where N of the lane is the same at each clock for all c."""
    ps_ok = range(128)
    if same_shift:
        ps_ok = [p for p in range(128) if all(len(set(word_shift(c, a, r, edge, p) for c in cs)) == 1 for r in rates)]
        if not ps_ok:
            return None, []
    sc = [(margin(p, cs, a, rates, edge, hw), p) for p in ps_ok]
    mm = max(s for s, _ in sc)
    ps = [p for s, p in sc if s == mm]
    return mm, ps


def word_shift(c, a, rate, edge, p):
    """Delay of the lane word in PCLK cycles (integer): floor((a·T − c + e·T/2 − d) / T) — without wrapping by T; per clock it must be
    the same for all lanes (otherwise the lane samples are shifted by 8 and the 0x0108 order is wrong; 0x0130 aligns by one cycle)."""
    t = T(rate)
    return math.floor((a * t - c + (t / 2 if edge else 0) - p * TAP) / t)


def ranges(cs):
    if not cs:
        return []
    out, lo, prev = [], cs[0], cs[0]
    for c in cs[1:]:
        if c - prev > 0.0051:
            out.append((lo, prev)); lo = c
        prev = c
    out.append((lo, prev))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--hw', type=float, default=16.0, help='band half-width for the margin, positions (analysis: ±16)')
    ap.add_argument('--rates', default='850,950,1000')
    ap.add_argument('--built', default='', help='Q0 positions to evaluate, comma-separated for lanes 0…7')
    ap.add_argument('--cwin', default='', help='window of plausible c, ns "from,to" (for lanes with a measured band c = 10.4…11.5)')
    ap.add_argument('--same-shift', action='store_true', help='only positions where N of the lane is unambiguous at each clock (for all c)')
    ap.add_argument('--json')
    a = ap.parse_args(argv)
    rates = a.rates.split(',')
    data = {t: D.lane_bands(os.path.join(ROOT, f)) for t, f in D.DEF}
    built = [int(x) for x in a.built.split(',')] if a.built else None
    res = {}
    print('model: step %.0f ps, band half-width ±%g positions (%.2f ns), clocks %s; Q0 edge — measured, Q1 — model' % (
        TAP * 1000, a.hw, a.hw * TAP, '/'.join(rates)))
    print('lane | a | consistent c, ns | Q0: margin, positions (ns) @ p | Q1: margin (ns) @ p | best edge')
    for ln in range(8):
        aa = 2 - K[ln] / 8.0
        obs = {t: data[t][ln]['band'] for t in data}
        cs = consistent(obs, aa)
        if a.cwin:
            lo, hi = (float(x) for x in a.cwin.split(','))
            cs = [c for c in cs if lo <= c <= hi]
        if not cs:
            print('%d | %.3f | NO consistent c — the model does not agree with the measurement' % (ln, aa))
            res[ln] = dict(a=aa, c=[], q0=None, q1=None)
            continue
        q = {}
        for e in (0, 1):
            mm, ps = best(cs, aa, rates, e, a.hw, a.same_shift)
            if mm is None:
                q[e] = None
                continue
            p = ps[len(ps) // 2]
            q[e] = dict(margin=mm, margin_ns=round(mm * TAP, 3), p=p, ps=(ps[0], ps[-1]),
                        shift={r: sorted(set(word_shift(c, aa, r, e, p) for c in cs)) for r in rates})
        for e in (0, 1):
            if q[e] is None:
                q[e] = dict(margin=float('-inf'), margin_ns=float('-inf'), p=-1, ps=(-1, -1), shift={r: [] for r in rates})
        cr = ranges(cs)
        span = cr[-1][1] - cr[0][0] if len(cr) == 1 else None
        bestedge = 'Q1' if q[1]['margin'] > q[0]['margin'] else 'Q0'
        print('%d | %.3f | %s%s | %.1f (%.2f) @ %d [%d…%d] | %.1f (%.2f) @ %d [%d…%d] | %s' % (
            ln, aa, ', '.join('%.2f…%.2f' % r for r in cr), '' if span is None or span < 1.5 else ' (wide: undetermined)',
            q[0]['margin'], q[0]['margin_ns'], q[0]['p'], q[0]['ps'][0], q[0]['ps'][1],
            q[1]['margin'], q[1]['margin_ns'], q[1]['p'], q[1]['ps'][0], q[1]['ps'][1], bestedge))
        res[ln] = dict(a=aa, c=cr, q0=q[0], q1=q[1], best=bestedge, cs=cs)
        if built:
            res[ln]['built'] = dict(p=built[ln], margin=margin(built[ln], cs, aa, rates, 0, a.hw),
                                    shift={r: sorted(set(word_shift(c, aa, r, 0, built[ln]) for c in cs)) for r in rates})
    print('word number N per clock %s (comma-separated — depends on c within the set):' % '/'.join(rates))
    for ln in range(8):
        r = res[ln]
        if not r.get('c'):
            continue
        s = lambda q: ' '.join(','.join('%+d' % v for v in q['shift'][t]) for t in rates)
        line = '  lane %d: Q0 @ %d: %s;  Q1 @ %d: %s' % (ln, r['q0']['p'], s(r['q0']), r['q1']['p'], s(r['q1']))
        if 'built' in r:
            line += ';  build Q0 @ %d: margin %.1f (%.2f ns), shift %s' % (r['built']['p'], r['built']['margin'],
                                                                     r['built']['margin'] * TAP, s(r['built']))
        print(line)
    for name, sel in (('Q0 @ 0 (as now)', lambda r: (0, 0)), ('best Q0', lambda r: (0, r['q0']['p'])),
                      ('best edge', lambda r: (1 if r['best'] == 'Q1' else 0, r['q1' if r['best'] == 'Q1' else 'q0']['p']))) + (
                     (('build Q0', lambda r: (0, r['built']['p'])),) if built else ()):
        row = []
        for t in rates:
            row.append('%s: %s' % (t, ' '.join('/'.join('%d' % v for v in sorted(set(word_shift(c, res[ln]['a'], t, sel(res[ln])[0],
                       sel(res[ln])[1]) for c in res[ln]['cs']))) if res[ln].get('cs') else '?' for ln in range(8))))
        print('N per lane 0…7, %s — %s' % (name, ';  '.join(row)))
    if a.json:
        for ln in res:
            res[ln].pop('cs', None)
        json.dump(res, open(a.json, 'w'), ensure_ascii=False, indent=1)
    return res


if __name__ == '__main__':
    main()
