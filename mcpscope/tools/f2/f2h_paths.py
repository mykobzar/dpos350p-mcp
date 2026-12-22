#!/usr/bin/env python3
"""F2-Z: PCLK domain paths of a FAST build from the Gowin report (s.tr or s.tr.gz): the real slack to the 8 ns period (for paths with set_max_delay
6.4 ns — raw -> r1, build_f2.sh — slack from the report + 1.6), "from -> to" groups (names without bit numbers and Gowin suffixes),
the smallest slack of a group and the flag "output FIFO input / word/r1" (project decision: such paths need slack ≥ 1.6 ns = 20 % of 8).
The report does not contain all paths (report_timing -max_paths 3000 -max_common_paths 1: one worst path per end point).

  f2h_paths.py <s.tr[.gz]> [--max 1.6] [--all]      -> table of groups with the smallest slack < --max (with --all — all target groups)
Exit: 0 — all target paths have slack ≥ 1.6 ns; 1 — not; 2 — report not read.

F2-R3: --m3s — paths of the m3s clock (reading of the output FIFO mcb_fifo and output, `u/out/`), slack to 6 ns (for paths with set_max_delay 4.8 ns,
build_f2.sh, — slack from the report + 1.2): "edge -> edge" paths ≥ --m3s-min (default 0.9 ns = 15 %: above the worst paths that gave
failures on the device — 0.762 ns PCLK F2-E2 and 0.694/0.713 ns m3s 0xF2E9; the 20 % target = 1.2 ns is printed for reference), half-cycle paths (pa/pb,
fall <-> rise) ≥ 0.6 ns to 3 ns. The 0xF2E9 defect (rs[5].b_0 -> rs[5].b, 0.713 ns) does not pass this gate.

F2-U2: --fast — a gate over all m3s and pclk paths with a boundary by distance d (checked against 17 device observations);
--fast --no-margin — the boundary itself. Exit: 0 — valid, 1 — not, 2 — report not read or incomplete."""
import argparse
import gzip
import re
import sys

TGT = re.compile(r'^u/(word/r1_|out/ff/mem_|out/ff/oh_|out/ff/wp_|out/ff/wg_|out/wq\[|out/sa_|out/sb_|out/onc|out/fls_p)')
PAT = (r'\n\s*(\d+)\s+(-?\d+\.\d+)\s+(\S+)\s+(\S+)\s+(\S+):\[[RF]\]\s+(\S+):\[[RF]\]\s+(-?\d+\.\d+)\s+(-?\d+\.\d+)\s+'
       r'(-?\d+\.\d+)')


def grp(n):
    n = re.sub(r'_s\d*/(Q|D|CE|SET|RESET|CLEAR|PRESET)$', '', n)
    n = re.sub(r'_G\[\d+\]', '', n)
    n = re.sub(r'\[\d+\]', '[k]', n)
    return re.sub(r'_\d+$', '', n)


PAT2 = (r'\n\s*(\d+)\s+(-?\d+\.\d+)\s+(\S+)\s+(\S+)\s+(\S+):\[([RF])\]\s+(\S+):\[([RF])\]\s+(-?\d+\.\d+)')


def m3s(rows, mx, show_all, gate=0.9):
    """F2-R3: m3s -> m3s paths ending in u/out/. Returns the exit code."""
    G = {}
    for _, sl, fr, to, fc, fe, tc, te, rel in rows:
        if fc != 'm3s' or tc != 'm3s' or not to.startswith('u/out/'):
            continue
        sl, rel = float(sl), float(rel)
        half = fe != te
        per = 3.0 if half else 6.0
        real = sl + (per - rel) if rel < per - 1e-6 else sl
        k = (grp(fr), grp(to) + (' (half-cycle)' if half else ''))
        g = G.setdefault(k, [99.0, 0, half])
        g[0] = min(g[0], real); g[1] += 1
    if not G:
        print('no m3s paths in the report'); return 2
    bad = [k for k, v in G.items() if v[0] < (0.6 if v[2] else gate) - 1e-9]
    below20 = sum(1 for v in G.values() if not v[2] and v[0] < 1.2 - 1e-9)
    fr_ = [v[0] for v in G.values() if not v[2]]; hf = [v[0] for v in G.values() if v[2]]
    print('m3s -> u/out/ paths in the report: %d, groups %d; edge -> edge: smallest slack %.3f ns (%.1f %% of 6, gate ≥ %.2f ns; '
          'groups below the 20 %% target (1.2 ns): %d)%s'
          % (sum(v[1] for v in G.values()), len(G), min(fr_), 100 * min(fr_) / 6, gate, below20,
             '; half-cycle: %.3f ns (%.1f %% of 3, gate ≥ 0.6 ns)' % (min(hf), 100 * min(hf) / 3) if hf else ''))
    for k, v in sorted(G.items(), key=lambda x: x[1][0]):
        if v[0] < mx or show_all:
            per = 3.0 if v[2] else 6.0
            print('%8.3f %6.1f %5d %s %s → %s' % (v[0], 100 * v[0] / per, v[1], '!' if k in bad else ' ', k[0], k[1]))
    print('RESULT m3s: %s' % ('VALID' if not bad else 'NOT VALID (groups below the gate: %d)' % len(bad)))
    return 0 if not bad else 1


# ---- F2-U2: FAST gate over all m3s and pclk paths taking distance into account
# Boundary B(d) — the real slack (to the natural edge relation, SDC tightening removed) below which a path of length d on the chip
# has already failed; d = |ΔR| + |ΔC| of the "from -> to" sites (tools/f2/path_route.py). From 17 device observations (12 builds, 850/950/1000):
#   d ≤ 7  — no failures; valid down to 0.315 (0xF2E3, d5) and 0.483 (d6–7)                                -> B = 0.30
#   d = 8  — no failures; valid 0.678 (0xF2E6 rs[4].a -> ga)                                               -> B = 0.60
#   d 9–12 — failure 0.714/0.694 (0xF2E9 rs[5].b -> gb), 0.424 (0xF2F5 pz -> lcl), 0.416 (0xF2E1); valid 0.812…0.845 -> B = 0.75
#   d ≥ 13 — failure 0.876 (0xF2F4 il_y2 -> rs[7].b2, at 950), 0.668 (0xF2F5); valid 0.877 (0xF2E6 ne_a -> lc, d18)…0.964 -> B = 0.877
#            (a failing and a valid path 1 ps apart: here the boundary is a band ≈ 0.88, not a line; the gate margin covers it)
# Gate G(d) = B(d) + 5 % of the domain period (m3s +0.30, pclk +0.40). A path without distance (no sites in the report) — as d ≥ 13.
# Half-cycle paths (fall <-> rise, pa/pb) — the previous rule ≥ 0.6 ns to 3 ns (valid 0.619 for 0xF2F0).
FAST_B = ((7, 0.30), (8, 0.60), (12, 0.75), (999, 0.877))
FAST_M = {'m3s': 0.30, 'pclk': 0.40}
FAST_HALF = 0.6


def fast_bound(d):
    for dmax, b in FAST_B:
        if d is not None and d <= dmax:
            return b
    return FAST_B[-1][1]


def fast_check(text, margin=True, extra=None):
    """-> (code 0/1/2, violations [(slack, needed, d, clock, from, to)], summary). All m3s -> m3s and pclk -> pclk paths of the report (one
    worst per end point). margin=False — the boundary without margin (check against the device); extra — addition to the slack per clock
    (for example {'m3s': 0.316, 'pclk': 0.421} — the same build at 950 MS/s)."""
    import os
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import path_route as PR
    A = PR.parse(text)
    P = [p for p in A if p['fc'] == p['tc'] and p['fc'] in FAST_M]
    if not P:
        return 2, [], 'm3s/pclk paths in the report not read'
    top = max(p['slack'] for p in A)
    if top < FAST_B[-1][1] + max(FAST_M.values()):
        return 2, [], 'report incomplete: the largest slack of the list %.3f ns is below the upper gate' % top
    bad, worst = [], {}
    for p in P:
        s = p['real'] + (extra or {}).get(p['fc'], 0.0)
        need = FAST_HALF if p['fe'] != p['te'] else fast_bound(p['dist']) + (FAST_M[p['fc']] if margin else 0.0)
        w = worst.setdefault(p['fc'], [99.0, None, 0.0])
        if s - need < w[0]:
            w[:] = [s - need, p, s]
        if s < need - 1e-9:
            bad.append((s, need, p['dist'], p['fc'], p['frm'], p['to']))
    bad.sort(key=lambda b: b[0] - b[1])
    summ = '; '.join('%s — smallest excess %+.3f ns (slack %.3f, d %s, %s -> %s)' % (c, w[0], w[2], w[1]['dist'], w[1]['frm'], w[1]['to'])
                     for c, w in sorted(worst.items()))
    return (0 if not bad else 1), bad, summ


def fast_main(path, margin=True):
    t = (gzip.open(path, 'rt', errors='ignore') if path.endswith('.gz') else open(path, errors='ignore')).read()
    rc, bad, summ = fast_check(t, margin)
    print('F2-U2 FAST gate (all m3s and pclk paths by distance; %s): %s' % ('boundary + 5 % of period' if margin else 'boundary without margin', summ))
    print('  boundary by d: ' + ', '.join('d ≤ %s: %g' % (d if d < 999 else '∞', b) for d, b in FAST_B)
          + ' ns%s; half-cycle ≥ 0.6' % ('; margin m3s +0.30, pclk +0.40' if margin else ''))
    for s, need, d, c, fr, to in bad[:20]:
        print('  ! %.3f < %.3f  d %-4s %-4s %s → %s' % (s, need, d, c, fr, to))
    print('RESULT FAST: %s' % {0: 'VALID', 1: 'NOT VALID (paths below the gate: %d)' % len(bad), 2: 'REPORT NOT READ'}[rc])
    return rc


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('tr')
    ap.add_argument('--max', type=float, default=1.6)
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--m3s', action='store_true', help='F2-R3: paths of the m3s clock (FIFO read)')
    ap.add_argument('--fast', action='store_true', help='F2-U2: FAST gate — all m3s and pclk paths by distance (instead of --m3s ≥ 0.9 and the pclk target)')
    ap.add_argument('--no-margin', action='store_true', help='with --fast: the boundary without margin (check against the device)')
    ap.add_argument('--m3s-min', type=float, default=0.9, help='m3s "edge -> edge" gate, ns (default 0.9 = 15 %%)')
    a = ap.parse_args()
    if a.fast:
        sys.exit(fast_main(a.tr, not a.no_margin))
    t = (gzip.open(a.tr, 'rt', errors='ignore') if a.tr.endswith('.gz') else open(a.tr, errors='ignore')).read()
    i = t.find('3.1.1 Setup Paths Table', t.find('Note:Core Timing Report'))
    j = t.find('3.1.2 Hold Paths Table', i)
    if a.m3s:
        sys.exit(m3s(re.findall(PAT2, t[i:j]) if i >= 0 and j > i else [], a.max if a.max != 1.6 else 1.2, a.all, a.m3s_min))
    rows = re.findall(PAT, t[i:j]) if i >= 0 and j > i else []
    if not rows:
        print('no setup paths table in the report'); sys.exit(2)
    G = {}
    for r in rows:
        if r[4] != 'pclk' or r[5] != 'pclk':
            continue
        rel, sl = float(r[6]), float(r[1])
        real = sl + (8.0 - rel) if rel < 8.0 else sl
        k = (grp(r[2]), grp(r[3]))
        g = G.setdefault(k, [99.0, 0, bool(TGT.match(r[3]))])
        g[0] = min(g[0], real); g[1] += 1
    tg = [v[0] for v in G.values() if v[2]]
    print('PCLK paths in the report: %d (end points), groups %d; target (FIFO input and word/r1): smallest slack %.3f ns (%.1f %% of 8)'
          % (sum(v[1] for v in G.values()), len(G), min(tg), 100 * min(tg) / 8))
    print('%-8s %-6s %-5s %s' % ('slack,ns', '% of 8', 'paths', 'group (target — *)'))
    for k, v in sorted(G.items(), key=lambda x: x[1][0]):
        if v[0] < a.max or (a.all and v[2]):
            print('%8.3f %6.1f %5d %s %s → %s' % (v[0], 100 * v[0] / 8, v[1], '*' if v[2] else ' ', k[0], k[1]))
    sys.exit(0 if min(tg) >= 1.6 else 1)


if __name__ == '__main__':
    main()
