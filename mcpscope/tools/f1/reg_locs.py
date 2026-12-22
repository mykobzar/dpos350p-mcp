#!/usr/bin/env python3
"""F1.1 (No. 207): locations of ALL flip-flops of a Gowin build — from the full-sampling timing report (see ssram_scan.sh) and the post-PnR netlist.

  reg_locs.py s_tr_content.html s.vo OUTPUT.json

Gowin V1.9.12 does not produce a logic placement file (set_option -gen_posp — BSRAM only, SUG1220-2.1E pp. 31-32), so the location
of a flip-flop is taken from the "LOC NODE" pairs of the timing report (R..C..[cls][A|B] or IO..[A|B]); completeness — by comparison with the list of all
DFF* in s.vo: the number of flip-flops without a location (must be 0) and with two locations (must be 0) is printed.
OUTPUT: {name: [type, [location], INIT]}. Exit code 0 — every flip-flop has exactly one location, 1 — not."""
import html
import json
import re
import sys


def locs_from_report(path):
    t = open(path, encoding='utf-8', errors='replace').read()
    tok = [x.strip() for x in html.unescape(re.sub(r'<[^>]+>', '\n', t)).split('\n') if x.strip()]
    m = {}
    for a, b in zip(tok, tok[1:]):
        if re.fullmatch(r'(R\d+C\d+\[\d\]\[[AB]\]|IO[BTLR]\d+\[[AB]\])', a) and '/' in b:
            m.setdefault(b.rsplit('/', 1)[0], set()).add(a)
    return m


def main():
    rep, vo_path, out = sys.argv[1:4]
    vo = open(vo_path).read()
    dff = {m.group(2).lstrip('\\'): m.group(1) for m in re.finditer(r'^(DFF[A-Z]*)\s+(\\\S+|\S+)\s*\(', vo, re.M)}
    init = {m.group(1).lstrip('\\'): int(m.group(2)) for m in re.finditer(r"defparam\s+(\S+)\s*\.INIT=1'b([01]);", vo)}
    loc = locs_from_report(rep)
    res = {i: [t, sorted(loc.get(i, ())), init.get(i)] for i, t in sorted(dff.items())}
    miss = [i for i, v in res.items() if len(v[1]) == 0]
    multi = [i for i, v in res.items() if len(v[1]) > 1]
    print(f'flip-flops in s.vo: {len(res)}; with location: {len(res) - len(miss)}; no location: {len(miss)}; with two locations: {len(multi)}')
    for i in miss:
        print('  no location:', res[i][0], i)
    ram = re.findall(r'^(RAM16\w*|ROM16\w*)\s', vo, re.M)
    print(f'distributed memory cells (RAM16*/ROM16) in s.vo: {len(ram)}')
    json.dump(res, open(out, 'w'), ensure_ascii=False, indent=0)
    return 0 if not miss and not multi else 1


if __name__ == '__main__':
    sys.exit(main())
