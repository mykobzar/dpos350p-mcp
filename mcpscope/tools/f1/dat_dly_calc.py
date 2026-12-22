#!/usr/bin/env python3
"""F1.4-B: the data line position of a lane (DAT_DLY) that is clean at all clocks, from the raw tables of the `--lane-window` scenario.

  python3 -m mcpscope.tools.f1.dat_dly_calc [--u 8] CLOCK=FOLDER …
  (the F1.4 device run data at 1000, 850 and 950 are not included in the public copy: give the folders as arguments)

Error bands of each lane at each clock — by the same rule as the scenario (`scenarios.lw_lane_verdict`, No. 266: background — the median
of the "up" and "down2" passes, band — errors above the background by max(64, 0.5·background), the bands of both passes are merged), from the tables
`lane_window_summary.json` (lanes.N.table — averages over repeats, as written by the scenario).

Margin of position p:
  to a band  d_b(p) = distance to the nearest edge of the nearest band of any clock minus U (edge uncertainty ±U: points taken with step 8,
             the band edge lies somewhere between the last clean and the first failing point);
  to an edge d_e(p) = min(p, 127 − p) — beyond edges 0 and 127 positions were not measured, and the counter stops at them (cannot step further);
  margin     m(p) = min(d_b, d_e). The p with the largest m is chosen; on a tie — with the larger d_b, then all equal ones are printed.
Additionally the distance to the "grid" is printed: to the nearest position NOT measured as clean (between the last clean point and the band).
"""
import argparse, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '../../..'))
sys.path.insert(0, ROOT)
from mcpscope.tools.c1.scen import scenarios as S  # noqa: E402

PMAX = 127


def lane_bands(folder):
    d = json.load(open(os.path.join(folder, 'lane_window_summary.json')))
    out = {}
    for ln, ld in d['lanes'].items():
        passes = {k: [(r['pos'], r['mean']) for r in v] for k, v in ld['table'].items()}
        v = S.lw_lane_verdict(passes, d.get('step', 8))
        pos = sorted(set(p for k in S.LW_AGREE for p, _ in passes[k]))
        grid = []
        for lo, hi in v['band']:
            below = [p for p in pos if p < lo]; above = [p for p in pos if p > hi]
            grid.append((below[-1] + 1 if below else 0, above[0] - 1 if above else PMAX))
        out[int(ln)] = dict(band=[tuple(b) for b in v['band']], grid=grid, agree=v['agree'],
                            bg={k: round(x['bg'], 1) for k, x in v['passes'].items()})
    return out


def dist(p, bands):
    m = None
    for lo, hi in bands:
        if lo <= p <= hi:
            return -1
        x = lo - p if p < lo else p - hi
        m = x if m is None else min(m, x)
    return m


def choose(bands, u):
    """→ (best positions, m, d_b) by the module's rule."""
    best, key = [], None
    for p in range(PMAX + 1):
        db = dist(p, bands)
        if db is not None and db < 0:
            continue
        dbu = None if db is None else db - u
        de = min(p, PMAX - p)
        m = de if dbu is None else min(dbu, de)
        k = (m, 10 ** 6 if dbu is None else dbu)
        if key is None or k > key:
            key, best = k, [p]
        elif k == key:
            best.append(p)
    return best, key


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('runs', nargs='*', help='CLOCK=FOLDER, e.g. 1000=…/lane_window 850=…/lw850 950=…/lw950')
    ap.add_argument('--u', type=int, default=8, help='uncertainty of the band edge, in positions (measurement step)')
    a = ap.parse_args(argv)
    if not a.runs:
        ap.error('give at least one CLOCK=FOLDER (the device run data are not part of the public copy)')
    runs = [tuple(r.split('=', 1)) for r in a.runs]
    data = {t: lane_bands(f) for t, f in runs}
    rates = [t for t, _ in runs]
    print('error bands (scenario rule No. 266), edges ±%d; "grid" — between the last clean point and the band' % a.u)
    print('lane | ' + ' | '.join('%s: band (grid)' % t for t in rates) + ' | position | to band −%d | to edge | margin | to grid | equal' % a.u)
    res = {}
    for ln in range(8):
        allb = [b for t in rates for b in data[t][ln]['band']]
        allg = [g for t in rates for g in data[t][ln]['grid']]
        best, (m, dbu) = choose(allb, a.u)
        p = best[0]
        dg = dist(p, allg)
        cells = []
        for t in rates:
            x = data[t][ln]
            cells.append(', '.join('%d…%d (%d…%d)' % (b + g) for b, g in zip(x['band'], x['grid'])) or 'none'
                         + ('' if x['agree'] else ' [passes disagree]'))
        print('%d | %s | %d | %s | %d | %d | %s | %s' % (ln, ' | '.join(cells), p, 'no bands' if dbu >= 10 ** 6 else dbu,
              min(p, PMAX - p), m, 'none' if dg is None else dg, ','.join(map(str, best))))
        per = {t: dist(p, data[t][ln]['band']) for t in rates}
        res[ln] = dict(best=best, margin=m, band_margin=None if dbu >= 10 ** 6 else dbu, grid=dg,
                       per_rate_raw={t: v for t, v in per.items()})
    print('to band per clock (without subtracting ±%d), for the first of the equal ones:' % a.u)
    for ln in range(8):
        print('  lane %d, position %d: %s' % (ln, res[ln]['best'][0], ', '.join(
            '%s — %s' % (t, 'no band' if v is None else v) for t, v in res[ln]['per_rate_raw'].items())))
    return res


if __name__ == '__main__':
    main()
