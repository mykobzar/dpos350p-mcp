#!/usr/bin/env python3
"""F2-U: record of the author's "pins" gate (pass-author) of a variant from its pincheck.json — in the form of ref/f2/r3/gate_pins_author.json.
  u_gate_rec.py <variant folder mcpscope/ref/f2/u/<name>> <UC 4 hex> <build description>"""
import hashlib
import json
import os
import sys

d, uc, what = sys.argv[1], sys.argv[2].upper(), sys.argv[3]
p = json.load(open(os.path.join(d, 'pincheck.json')))
b = open(os.path.join(d, '0000%s.bin' % uc), 'rb').read()
sha = hashlib.sha256(b).hexdigest()
ok = p['discrepancies'] == 0 and p['design_sha256'] == sha and p['user_code'] == '0x0000' + uc
if not ok:
    sys.exit('pincheck not valid for recording: discrepancies %s, sum %s, user_code %s' % (p['discrepancies'], p['design_sha256'], p['user_code']))
rec = {
    'gate': 'pins',
    'note': 'F2-U: author record before the pin review (FAST 0x%s — RTL 0xF2EA unchanged, a different build number and placement to measure '
            'the timing margin on the device; pins, directions, loc.cst/loc_o4.cst — as 0xF2EA). Valid only for '
            'build.py/gate_c1.py --design-gate-author. The first-load scenario and installation do not accept it.' % uc,
    'entries': [{
        'kind': 'fpga', 'file': '0000%s.bin' % uc, 'sha256': sha, 'usercode': '0x0000' + uc, 'discrepancies': 0,
        'pins_gate': 'pass-author',
        'author': {'discrepancies': 0, 'tool_sha256': p['tool_sha256'],
                   'run': '%s/pincheck.json (F2-U, %s; 148 pins; loc_sha256 %s)' % (d, what, p['loc_sha256'])},
        'review': None, 'report': 'F2-U'}]}
json.dump(rec, open(os.path.join(d, 'gate_pins_author.json'), 'w'), ensure_ascii=False, indent=1)
print('gate_pins_author.json: %s %s' % (uc, sha))
