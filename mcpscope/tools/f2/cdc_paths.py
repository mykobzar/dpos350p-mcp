#!/usr/bin/env python3
"""F2-R3: delays of the crossings "output memory (PCLK clock) -> read (m3s clock)" of the output FIFO mcb_fifo from the SDF of a Gowin build.

The pclk -> m3s crossing is in asynchronous groups in the SDC (the Gowin timing report does not compute these paths). The read takes a cell a fixed
number of m3s edges after the write pointer wg (the same PCLK edge as the cell write) has passed wg -> wg1 -> x -> c -> ne
(`fpga/mcb_out.v`, mcb_fifo). So correctness depends on the DIFFERENCE of the paths:
    cell mem[j] (CLK PCLK -> Q -> … -> D of stage 1 rs[g].ga/gb, m3s clock)   versus   wg (CLK PCLK -> Q -> D wg1, m3s clock).
Here — the largest delays (from the CLK input of the source register through CLK -> Q, cells and routing to the D input of the receiver; the clock network
is not included — it is shared at the sources (PCLK) and shared at the receivers (m3s)) by groups and by each cell × half byte, three corners.

  cdc_paths.py <s.sdf[.gz]> [--json OUTPUT] [--top N]
"""
import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'f1'))
from window_f12 import load_sdf  # noqa: E402

REG = re.compile(r'_s\d*$')


def is_reg(inst, cells):
    return cells.get(inst, '').startswith('DFF')


def arrivals(preds, cells, end):
    """Largest delay to node end (D input) from the CLK input of registers: {source: (min, typ, max)} (maximum for each corner)."""
    memo = {}

    def go(node, stack):
        if node in memo:
            return memo[node]
        inst, pin = node.rsplit('/', 1)
        if pin == 'CLK' and is_reg(inst, cells):
            memo[node] = {inst: (0.0, 0.0, 0.0)}
            return memo[node]
        res = {}
        if node in stack:
            return res
        stack.add(node)
        for p, t in preds.get(node, []):
            pi, pp = p.rsplit('/', 1)
            if is_reg(pi, cells) and pp != 'CLK' and node.rsplit('/', 1)[1] != 'Q' and pi != inst:
                pass
            # through a register — only CLK -> Q (not D -> Q and not through reset)
            if inst == pi and is_reg(inst, cells) and pin == 'Q' and pp != 'CLK':
                continue
            for src, d in go(p, stack).items():
                v = tuple(a + b for a, b in zip(d, t))
                o = res.get(src)
                res[src] = v if o is None else tuple(max(a, b) for a, b in zip(o, v))
        stack.discard(node)
        memo[node] = res
        return res
    return go(end, set())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('sdf')
    ap.add_argument('--json')
    ap.add_argument('--top', type=int, default=8)
    a = ap.parse_args()
    preds, cells = load_sdf(a.sdf)
    out = {'sdf': a.sdf, 'mem_to_stage1': {}, 'wg_to_wg1': {}}
    # stage 1: rs[g].ga_k / gb_k — D
    ends = sorted(n for n in preds if re.match(r'u/out/ff/rs\[\d\]\.g[ab]_\d_s\d*/D$', n))
    rows = []
    for e in ends:
        for src, d in arrivals(preds, cells, e).items():
            m = re.match(r'u/out/ff/mem_mem_RAMREG_(\d+)_G\[(\d)\]', src)
            if not m:
                continue
            rows.append((d, int(m.group(1)), int(m.group(2)), e.rsplit('/', 1)[0]))
    cellmax = {}
    for d, j, bit, e in rows:
        k = (j, bit // 4)
        if k not in cellmax or d[2] > cellmax[k][0][2]:
            cellmax[k] = (d, e, bit)
    wg = []
    for e in sorted(n for n in preds if re.match(r'u/out/ff/wg1_\d_s\d*/D$', n)):
        for src, d in arrivals(preds, cells, e).items():
            if re.match(r'u/out/ff/wg_\d', src):
                wg.append((d, src, e.rsplit('/', 1)[0]))
    if not rows or not wg:
        print('paths not found (different names in the SDF?)')
        return 2
    wgmax = max(wg, key=lambda r: r[0][2]); wgmin = min(wg, key=lambda r: r[0][0])
    print('SDF:', a.sdf)
    print('wg -> wg1: largest (min:typ:max) %.3f:%.3f:%.3f ns (%s -> %s); smallest at the fast corner %.3f ns' % (
        *wgmax[0], wgmax[1], wgmax[2], wgmin[0][0]))
    print('cell -> stage 1 (rs.ga/gb), per cell and half byte — the largest; worst %d:' % a.top)
    for (j, h), (d, e, bit) in sorted(cellmax.items(), key=lambda kv: -kv[1][0][2])[:a.top]:
        print('  cell %2d, bits %d…%d: %.3f:%.3f:%.3f ns (bit %d -> %s); difference with the largest wg -> wg1 by typ %+.3f ns' % (
            j, 4 * h, 4 * h + 3, *d, bit, e, d[1] - wgmax[0][1]))
    allmax = max(v[0][2] for v in cellmax.values())
    print('total pairs (cell, half): %d; largest delay (max) %.3f ns, median typ %.3f ns' % (
        len(cellmax), allmax, sorted(v[0][1] for v in cellmax.values())[len(cellmax) // 2]))
    out['mem_to_stage1'] = {'%d.%d' % k: {'d': v[0], 'to': v[1], 'bit': v[2]} for k, v in cellmax.items()}
    out['wg_to_wg1'] = [{'d': d, 'from': s, 'to': e} for d, s, e in wg]
    if a.json:
        json.dump(out, open(a.json, 'w'), ensure_ascii=False, indent=1)
    return 0


if __name__ == '__main__':
    sys.exit(main())
