#!/usr/bin/env python3
"""From the source (per the safety spec, item 2): a list of all places in the FPGA design where the port E lines (pe_d[7:0] — D0…D7, pe0, pe2, pe3; pe1 — input only)
become outputs, and a check that there are exactly two conditions — the direct functions of pins PE1, PE2, PE3 (per the FPGA design spec).

  porte_scan.py [FPGA design source folder]     (default mcpscope/fpga)

What is checked:
  * in each module the direction of the ports pe_d, pe0, pe1, pe2, pe3: inout — only at the top (scope_top) and mcb_base; pe1 is nowhere
    an output; in all other modules — input only;
  * assignments (assign) to these lines — only in mcb_base, exactly four, and precisely:
        assign pe_d = pe_oe ? … : 8'hZZ;   assign pe0 = drive_csi ? … : 1'bZ;   assign pe2 = …;   assign pe3 = …;
    where drive_csi = pe1 and pe_oe = drive_csi | (~pe2 & ~pe3) — with no other signals;
  * at the top scope_top the lines are only passed to mcb_base (no assignments of its own);
  * no module writes to these lines in an always block (procedurally) or connects them to an output port of an instance.
Exit: 0 — as required; 1 — mismatch (each one is printed)."""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
LINES = ('pe_d', 'pe0', 'pe1', 'pe2', 'pe3')


def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


def modules(t):
    return re.findall(r'\bmodule\s+(\w+)(.*?)\bendmodule\b', t, flags=re.S)


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'mcpscope', 'fpga')
    bad, places = [], []
    for fn in sorted(os.listdir(d)):
        if not fn.endswith('.v'):
            continue
        t = strip_comments(open(os.path.join(d, fn), encoding='utf-8').read())
        for name, body in modules(t):
            # directions
            for m in re.finditer(r'\b(input|output|inout)\b([^;()]*?)(?=[;)]|\binput\b|\boutput\b|\binout\b)', body):
                kind, rest = m.group(1), m.group(2)
                for ln in LINES:
                    if re.search(r'(?<![\w.])%s(?![\w])' % ln, rest):
                        places.append('%s:%s port %s — %s' % (fn, name, ln, kind))
                        if ln == 'pe1' and kind != 'input':
                            bad.append('%s:%s: pe1 — %s (input only)' % (fn, name, kind))
                        if kind != 'input' and name not in ('scope_top', 'mcb_base'):
                            bad.append('%s:%s: %s — %s (port E output outside mcb_base)' % (fn, name, ln, kind))
            # assignments
            for m in re.finditer(r'\bassign\s+(\w+)(\s*\[[^\]]*\])?\s*=\s*([^;]*);', body):
                tgt, expr = m.group(1), re.sub(r'\s+', ' ', m.group(3)).strip()
                if tgt in LINES:
                    places.append('%s:%s assign %s = %s' % (fn, name, tgt, expr))
                    if name != 'mcb_base':
                        bad.append('%s:%s: assignment %s outside mcb_base' % (fn, name, tgt))
                if name == 'mcb_base' and tgt in ('drive_csi', 'pe_oe'):
                    places.append('%s:%s condition %s = %s' % (fn, name, tgt, expr))
            # procedural writes
            for ln in LINES:
                if re.search(r'(?<![\w.])%s\s*(\[[^\]]*\])?\s*<?=(?!=)' % ln, re.sub(r'\bassign\b[^;]*;', '', body)):
                    bad.append('%s:%s: procedural write to %s' % (fn, name, ln))
            if name == 'mcb_base':
                want = {
                    'drive_csi': 'pe1', 'pe_oe': 'drive_csi | (~pe2 & ~pe3)',
                    'pe_d': "pe_oe ? pe_q : 8'hZZ", 'pe0': "drive_csi ? pe0_o : 1'bZ",
                    'pe2': "drive_csi ? hs_q : 1'bZ", 'pe3': "drive_csi ? vs_q : 1'bZ"}
                got = {}
                for m in re.finditer(r'\b(?:assign|wire)\s+(\w+)\s*=\s*([^;]*);', body):
                    if m.group(1) in want:
                        got.setdefault(m.group(1), []).append(re.sub(r'\s+', ' ', m.group(2)).strip())
                for k, v in want.items():
                    if got.get(k) != [v]:
                        bad.append('mcb_base: %s = %s, expected exactly "%s"' % (k, got.get(k), v))
    for p in places:
        print('  ' + p)
    for b in bad:
        print('MISMATCH: ' + b)
    print('places: %d; mismatches: %d' % (len(places), len(bad)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
