#!/usr/bin/env python3
"""F2-U: Gowin report setup paths (s.tr / s.tr.gz, section 3.3.1 — detailed paths) with the data delay split into logic (tINS),
net (tNET) and tC2Q, the "from -> to" distance (|ΔR| + |ΔC| of LOC sites) and the real slack — to the natural edge relation
(without the SDC tightening of build_f2.sh: m3s 4.8 -> 6, raw -> r1 6.4 -> 8, o4 -> D 3.2 -> 4).

  path_route.py <s.tr[.gz]> [--clk m3s,pclk] [--n 15] [--k 1.0] [--json OUTPUT]
      worst paths by real slack (one per end point, as in the report), with --k also the slack with a net correction
      "slack − (k − 1) · data net" (model "the chip is k times slower than STA on the net").
Used to check "STA -> chip" models against the device."""
import argparse
import gzip
import json
import re
import sys

PER = {'m3s': 6.0, 'pclk': 8.0, 'sclk': 16.0, 'h2': 4.0, 'fclk': 2.0, 'ref': 10.0, 'dac': 8.0, 'osc': 15.2, 'm3': 6.0}
LOC = re.compile(r'R(\d+)C(\d+)')


def natural(fc, fe, tc, te, rel):
    """Natural edge relation for a path within one clock cycle; otherwise — as in the report."""
    if fc != tc or fc not in PER:
        return rel
    p = PER[fc]
    return p if fe == te else p / 2


def parse(text):
    i = text.find('\n3.3.1 Setup Analysis Report')               # the section, not the table of contents (indented there)
    j = text.find('\n3.3.2 Hold Analysis Report', i)
    sec = text[i:j if j > 0 else len(text)]
    out = []
    for blk in sec.split('Path Summary:')[1:]:
        g = lambda k: (re.search(r'^%s\s*:\s*(\S+)' % re.escape(k), blk, re.M) or [None, None])[1]
        try:
            sl = float(g('Slack'))
        except (TypeError, ValueError):
            continue
        lc, tc = g('Launch Clk'), g('Latch Clk')
        if not lc or not tc:
            continue
        fc, fe = lc.split(':')[0], lc[-2]
        tcn, te = tc.split(':')[0], tc[-2]
        rel = float((re.search(r'Setup Relationship:\s*(-?\d+\.\d+)', blk) or [0, 'nan'])[1])
        m = re.search(r'Arrival Data Path Delay: \(cell: (-?\d+\.\d+)[^,]*,\s*route: (-?\d+\.\d+)[^,]*,\s*tC2Q: (-?\d+\.\d+)', blk)
        cell, route, c2q = (float(x) for x in m.groups()) if m else (float('nan'),) * 3
        rows = re.findall(r'^\s*(-?\d+\.\d+)\s+(-?\d+\.\d+)\s+(tNET|tINS|tC2Q|tCL|tSu|tHld)\s+\S*\s+\d*\s+(\S+)\s+(\S+)\s*$', blk, re.M)
        locs = [LOC.match(r[3]) for r in rows if r[2] in ('tC2Q', 'tNET', 'tINS') and LOC.match(r[3])]
        nets = [float(r[1]) for r in rows[1:] if r[2] == 'tNET']
        dist = None
        c2 = [r for r in rows if r[2] == 'tC2Q']
        if c2 and rows:
            a, b = LOC.match(c2[0][3]), LOC.match(rows[-1][3]) if rows[-1][2] != 'tSu' else LOC.match(rows[-2][3])
            ends = [r for r in rows if r[2] == 'tNET']
            b = LOC.match(ends[-1][3]) if ends else b
            if a and b:
                dist = abs(int(a.group(1)) - int(b.group(1))) + abs(int(a.group(2)) - int(b.group(2)))
        nat = natural(fc, fe, tcn, te, rel)
        lvl = (re.search(r'Logic Level:\s*(\d+)', blk) or [0, '0'])[1]
        out.append(dict(slack=sl, real=round(sl + nat - rel, 3), rel=rel, nat=nat, frm=g('From'), to=g('To'), fc=fc, fe=fe, tc=tcn,
                        te=te, cell=cell, route=route, c2q=c2q, dist=dist, level=int(lvl), net_max=max(nets[1:], default=0.0)))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('tr')
    ap.add_argument('--clk', default='m3s,pclk')
    ap.add_argument('--n', type=int, default=15)
    ap.add_argument('--k', type=float, default=1.0)
    ap.add_argument('--json')
    a = ap.parse_args(argv)
    op = gzip.open if a.tr.endswith('.gz') else open
    with op(a.tr, 'rt', errors='ignore') as f:
        P = parse(f.read())
    if not P:
        print('paths not read')
        return 2
    clks = set(a.clk.split(','))
    sel = [p for p in P if p['fc'] in clks and p['tc'] == p['fc']]
    for p in sel:
        p['adj'] = round(p['real'] - (a.k - 1) * p['route'], 3)
    sel.sort(key=lambda p: p['adj'])
    print('paths in report %d; selected (%s, within a cycle) %d; k = %.2f' % (len(P), a.clk, len(sel), a.k))
    print('  slack  corr.   rel.  logic  net  C2Q  lvl dist.   clock  from -> to')
    for p in sel[:a.n]:
        print('%7.3f %7.3f %5.2f %5.2f %6.2f %4.2f %3d %5s  %s%s→%s  %s → %s' % (
            p['real'], p['adj'], p['nat'], p['cell'], p['route'], p['c2q'], p['level'], p['dist'], p['fc'], p['fe'], p['te'],
            p['frm'], p['to']))
    if a.json:
        json.dump(sel[:max(a.n, 200)], open(a.json, 'w'), ensure_ascii=False, indent=1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
