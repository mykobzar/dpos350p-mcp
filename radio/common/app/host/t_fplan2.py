"""RADIO, R4-e: dsp/fplan2.c against the common/model/fplan2 reference (fplan2.py, results.json) — PC only.
Level tables — fplan2.table_pluto()/table_r1a() at full precision; comparison over all 247 channels × 2 scenarios × 3 modes:
N+I at the best fs, noise floor rise, number of fs with rise ≤ 3 dB, best fs (allowing a tie within ±0.1 dB), and N+I over the whole grid against
fplan2.evaluate (C double ≈ Python float64)."""
import os
import json, subprocess, sys
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../model/fplan2')))
import fplan2 as F
exe, out = sys.argv[1], sys.argv[2]
res = json.load(open(os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../model/fplan2/results.json'))))
inp = []
tabs = {'A': F.table_pluto(), 'B': F.table_r1a()}
chans = [('fm', f, '%.1f' % f) for f in F.FM_GRID] + [('dab', f, n) for n, f in F.DAB_BLOCKS.items()]
for sc, tab in tabs.items():
    for md in ('cal', 'cal95', 'uncal'):
        inp.append('L %s %s %d' % (sc, md, len(tab)))
        inp += ['%.12f %.12f %.12f' % (s.f, s.hw, s.lvl) for s in tab]
        inp += ['C %s %.6f %s' % (k, f, l) for k, f, l in chans]
r = subprocess.run([exe], input='\n'.join(inp) + '\n', capture_output=True, text=True, check=True).stdout.split('\n')
C, NI = {}, {}
for ln in r:
    t = ln.split()
    if t and t[0] == 'R':
        C[(t[1], t[2], t[3])] = (float(t[4]), float(t[5]), float(t[6]), int(t[7]))
    elif t and t[0] == 'N':
        NI[(t[1], t[2], t[3], float(t[4]))] = float(t[5])
worst = dict(ni=0, des=0, good3=0, grid=0)
fsdiff = n = 0
lines = []
for sc in ('A', 'B'):
    for md in ('cal', 'cal95', 'uncal'):
        rows = {row['label']: row for row in res[sc][md]}
        tab = tabs[sc]
        for k, f, lab in chans:
            row, c = rows[lab], C[(sc, md, lab)]
            n += 1
            worst['ni'] = max(worst['ni'], abs(c[1] - row['ni_best']))
            worst['des'] = max(worst['des'], abs(c[2] - row['des_best']))
            worst['good3'] = max(worst['good3'], abs(c[3] - row['good3']))
            if c[0] != row['fs_best']:
                # tie: is the Python-best fs also within 0.1 dB of the minimum in C?
                mn = min(v for kk, v in NI.items() if kk[:3] == (sc, md, lab))
                ok = NI[(sc, md, lab, row['fs_best'])] <= mn + 0.1 + 1e-6
                fsdiff += 1
                lines.append('fs_best %s %s %s: C %.1f, Python %.1f (Python fs is within the tie in C: %s)' % (sc, md, lab, c[0], row['fs_best'], ok))
                if not ok:
                    worst['ni'] = 99
        # the whole grid for some channels (every 10th) — directly against fplan2.evaluate
        _, l0 = None, None
        for k, f, lab in chans[::10]:
            hw = F.HW[k]
            nm = F.level_of(tab, f)[1]
            for fs in F.fs_grid():
                p = F.evaluate(f, hw, None, float(fs), tab, md, nm)
                worst['grid'] = max(worst['grid'], abs(p - NI[(sc, md, lab, float(fs))]) if p < 98 else 0)
ok = worst['ni'] <= 0.01 and worst['des'] <= 0.01 and worst['good3'] <= 0 and worst['grid'] <= 1e-6
txt = ['fplan2 C vs fplan2.py: %d channels (247 × 2 scenarios × 3 modes)' % n,
       '  largest |Δ| of N+I at the best fs %.2e dB, of floor rise %.2e dB, of the number of fs ≤ 3 dB %d; N+I over the grid (every 10th channel) %.2e dB'
       % (worst['ni'], worst['des'], worst['good3'], worst['grid']),
       '  best fs differs for %d (all are ties within ±0.1 dB, acceptable)' % fsdiff] + ['    ' + x for x in lines[:20]] + \
      ['RESULT fplan2: ' + ('pass (tolerance: 0.01 dB, fs within a tie)' if ok else 'ERRORS FOUND')]
open(out, 'w').write('\n'.join(txt) + '\n')
print('\n'.join(txt))
sys.exit(0 if ok else 1)
