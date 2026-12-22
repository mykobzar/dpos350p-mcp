#!/usr/bin/env python3
"""L0-B: numbers for the report — counts over the enumeration tables mcpscope/ref/l0/*.csv (written by run_l0.py).

    python3 mcpscope/tools/l0/count_l0.py [folder with .csv]
"""
import collections
import csv
import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DIR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'ref', 'l0')

total = collections.Counter()
for p in sorted(glob.glob(os.path.join(DIR, '*.csv'))):
    name = os.path.basename(p)[:-4]
    rows = list(csv.DictReader(open(p, encoding='utf-8')))
    kinds = collections.Counter(r['kind'] for r in rows)
    total.update(kinds)
    line = '%s: power %d, link %d, torn %d' % (name, kinds['power'], kinds['link'], kinds['torn'])
    two = 'T' in name                    # T1…T3, RT1…RT3 — "two copies"; O*, R1/R3/R5 — "one copy"
    if not two:
        stock = [r for r in rows if r['kind'] == 'power' and r['boot'] == 'stock']
        ok = sum(1 for r in stock if r['recover'].endswith('→ old'))
        line += '; power->"stock" %d (steps %s), of them recovery "USB connect → old" %d' % (
            len(stock), ','.join(sorted({r['step'] for r in stock})), ok)
        total['stock_O1-O4' if name in ('O1', 'O2', 'O3', 'O4') else 'stock_' + name[0]] += len(stock)
    if two:
        none = collections.Counter(r['sector'].split('[')[0] for r in rows if r['kind'] == 'torn' and r['pick'] in ('', 'None'))
        if none:
            line += '; torn without a chosen copy %d by sectors %s' % (sum(none.values()), dict(none))
    torn_other = collections.Counter(r['sector'].split('[')[0] for r in rows if r['kind'] == 'torn' and r['others'])
    if torn_other:
        line += '; torn with damage to other files %d by sectors %s' % (sum(torn_other.values()), dict(torn_other))
    print(line)
print('total: power %d, link %d, torn %d; "stock" in O1–O4 %d, in R* %d' % (
    total['power'], total['link'], total['torn'], total['stock_O1-O4'], total['stock_R']))
