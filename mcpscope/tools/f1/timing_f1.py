#!/usr/bin/env python3
"""Timing margin of the F1 FPGA design build over ALL paths of the Gowin report (like the reference worst.py and f0_res.py tools):
path margin = required time / delay − 1, including half-cycle transfers; the worst — per clock and over all.

  timing_f1.py <build folder | s_tr_content.html> [--min 5] [--json OUTPUT]

Build clocks (t.sdc of build_f1.sh): ref 10.0 ns (ADC clock 100 MHz) and those derived from it FCLK 2.0, PCLK 8.0 (d4), SCLK 16.0 (d8);
m3s 6.0 (DCS output: FCLK/3 when locked; OSC without lock — slower, covered); osc 15.2 (own oscillator at the upper limit
+5 %: 131.25 / 2 MHz, DS100E table 3-20); dac 8.0 (DAC 125 MHz). Transfers between clock groups are not in the report (the groups
are asynchronous): each such transfer is a synchronizer, the list is in the F1-A report.
"Over all paths": the report contains the N worst setup paths (by absolute margin). A path that is not in the report has a margin not
less than the margin of the N-th path S_N; its relative margin ≥ S_N / (T − S_N), where T is the largest period (16 ns). The script prints
this bound; if it is ≥ the threshold, the threshold is met for the paths outside the report too.
Exit: 0 — worst margin ≥ threshold and bound ≥ threshold; 1 — not; 2 — the report was not read."""
import argparse
import glob
import html
import json
import os
import re
import sys

PAT = r'\s(\d+)\s+(-?\d+\.\d+)\s+(\S+)\s+(\S+)\s+(\S+):\[[RF]\]\s+(\S+):\[[RF]\]\s+(-?\d+\.\d+)\s+(-?\d+\.\d+)\s+(-?\d+\.\d+)'


def clk_name(c):
    if 'd4' in c:
        return 'pclk'
    if 'd8' in c:
        return 'sclk'
    if c == 'm3s' or 'dcs' in c:
        return 'm3s'
    if c == 'osc' or 'osc' in c.lower():
        return 'osc'
    if c == 'dac' or 'dac' in c:
        return 'dac'
    if 'CLKOUTD3' in c:
        return 'clkoutd3'
    if 'pll/CLKOUT' in c or 'fg' in c:
        return 'fclk'
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('path')
    ap.add_argument('--min', type=float, default=5.0)
    ap.add_argument('--json')
    a = ap.parse_args()
    f = a.path if a.path.endswith('.html') else (glob.glob(os.path.join(a.path, 'impl', 'pnr', '*tr_content.html')) +
                                                glob.glob(os.path.join(a.path, '*tr_content.html')) + [None])[0]
    if not f or not os.path.exists(f):
        print('no timing report'); sys.exit(2)
    t = html.unescape(re.sub(r'<[^>]+>', ' ', open(f, errors='ignore').read()))
    i = t.find('Setup Paths Table'); j = t.find('Hold Paths Table', i); k = t.find('Recovery', j)
    if i < 0 or j < 0:
        print('no path tables in the report'); sys.exit(2)
    W, low, rows = {}, [], re.findall(PAT, t[i:j])
    for n, sl, fr, to, fc, tc, rel, sk, dd in rows:
        ck = clk_name(tc)
        sl = float(sl); rel = float(rel); dl = rel - sl
        mg = 100 * (rel / dl - 1) if dl > 0 else 999.0
        if ck not in W or mg < W[ck][0]:
            W[ck] = (mg, sl, rel, fr, to, fc, tc)
        if mg < a.min:
            low.append((mg, sl, rel, fr, to, fc, tc))
    hold = [(float(x[1]), x[2], x[3]) for x in re.findall(PAT, t[j:k if k > 0 else len(t)])]
    worst = min(v[0] for v in W.values()) if W else None
    sN = max(float(r[1]) for r in rows) if rows else None        # largest margin among the N paths = bound for the rest
    bound = 100 * sN / (16.0 - sN) if sN is not None and sN < 16 else None
    m = re.search(r'Max Frequency Summary(.*?)Total Negative Slack', t, re.S)
    fmax = re.sub(r'\s+', ' ', m.group(1)).strip()[:900] if m else ''
    print('report: %s; setup paths %d, hold %d' % (f, len(rows), len(hold)))
    for c, v in sorted(W.items()):
        print('  %-9s worst %+6.1f%%  margin %.3f ns of %.3f  %s → %s' % (c, v[0], v[1], v[2], v[3], v[4]))
    print('worst over all report paths: %+.1f%%; paths below %.0f%%: %d' % (worst, a.min, len(low)))
    print('bound for paths outside the report: margin ≥ %.3f ns → ≥ %.1f%% at 16 ns' % (sN, bound))
    print('hold: smallest margin %.3f ns' % min(h[0] for h in hold) if hold else 'hold: no paths')
    print('Gowin Max Frequency Summary: ' + fmax)
    for x in sorted(low)[:20]:
        print('  BELOW THRESHOLD %+.1f%%: %s → %s (%s → %s)' % (x[0], x[3], x[4], x[5], x[6]))
    ok = worst is not None and worst >= a.min and bound is not None and bound >= a.min and (not hold or min(h[0] for h in hold) >= 0)
    if a.json:
        json.dump({'worst': worst, 'per_clock': {c: v[:5] for c, v in W.items()}, 'below': len(low), 'bound': bound,
                   'hold_min': min(h[0] for h in hold) if hold else None, 'paths': len(rows), 'ok': ok}, open(a.json, 'w'),
                  ensure_ascii=False, indent=1)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
