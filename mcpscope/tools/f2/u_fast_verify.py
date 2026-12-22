#!/usr/bin/env python3
"""F2-U2: check of the FAST gate (f2h_paths --fast) against the device — all FAST builds that have been on the device and their outcome at 850/950/1000.
The boundary without margin must separate: valid observations — no violations, failures — with a violation; the gate (boundary + 5 %) — shown at 1000.
  u_fast_verify.py [--ec FILE s.tr.gz 0xF2EC]   (the 0xF2EC report is in the branch mcpscope/F2-t: ref/f2/t2/build_t2_p3r1m1/s.tr.gz)"""
import gzip
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import f2h_paths as F  # noqa: E402

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'ref', 'f2')
B = {'0xF2E1': 'e/build_p4r1', '0xF2E2': 'h/build_n_p1r1', '0xF2E3': 'i/build_n_p3r1', '0xF2E5': 'n/build_n_p1r1m1',
     '0xF2E6': 'n2/build_n_p3r1m2', '0xF2E9': 'r2/build_r2_p0r1m1', '0xF2EA': 'r3/build_r3_p1r1m1',
     '0xF2F0 (A)': 'u/vA/build', '0xF2F3 (B)': 'u/vB/build', '0xF2F4 (C)': 'u/vC/build', '0xF2F5 (P)': 'u/vP/build'}
# outcome on the device: (build, MS/s, valid, source)
OBS = [('0xF2E1', 1000, 0, 'F2-E'), ('0xF2E1', 950, 1, 'F2-E'), ('0xF2E2', 1000, 1, 'F2-E2'), ('0xF2E3', 1000, 1, 'F2-Z'),
       ('0xF2E5', 1000, 1, 'F2-N'), ('0xF2E6', 1000, 1, 'F2-N2'), ('0xF2E9', 1000, 0, 'F2-R'), ('0xF2E9', 950, 1, 'F2-R'),
       ('0xF2EA', 1000, 1, 'F2-R3…R6, F2-U'), ('0xF2EC', 1000, 0, 'F2-T2 (RXCAL, lane 7)'), ('0xF2EC', 950, 1, 'F2-T2'),
       ('0xF2F0 (A)', 1000, 1, 'F2-U'), ('0xF2F3 (B)', 1000, 1, 'F2-U'), ('0xF2F4 (C)', 950, 0, 'F2-U (RXCAL, swing)'),
       ('0xF2F4 (C)', 850, 1, 'F2-U'), ('0xF2F5 (P)', 1000, 0, 'F2-U (RXCAL, header)'), ('0xF2F5 (P)', 950, 1, 'F2-U')]
DL = {1000: {}, 950: {'m3s': 0.316, 'pclk': 0.421}, 850: {'m3s': 1.059, 'pclk': 1.412}}


def main():
    if '--ec' in sys.argv:
        B['0xF2EC'] = os.path.abspath(sys.argv[sys.argv.index('--ec') + 1])
    T = {}
    for k, p in B.items():
        f = p if os.path.isabs(p) else os.path.join(R, p, 's.tr.gz')
        T[k] = gzip.open(f, 'rt', errors='ignore').read()
    print('1. Boundary without margin at the observation frequency (valid -> 0 violations; failure -> a violation exists)')
    contra = 0
    for b, f, ok, src in OBS:
        if b not in T:
            print('   %-11s %4d  no report' % (b, f)); continue
        rc, bad, _ = F.fast_check(T[b], margin=False, extra=DL[f])
        agree = (rc == 0) == bool(ok)
        contra += not agree
        w = bad[0] if bad else None
        print('   %-11s %4d  device %-5s boundary %-9s %s  %s' % (b, f, 'valid' if ok else 'FAIL', 'valid' if rc == 0 else 'violated',
              'agree' if agree else 'CONTRADICTION', '' if not w else '%.3f < %.2f d%s %s %s -> %s' % (
                  w[0], w[1], w[2], w[3], w[4].split('/')[-1], w[5].split('/')[-1])) + '  [%s]' % src)
    print('2. Gate (boundary + 5 % of period) at 1000')
    for b in T:
        rc, bad, summ = F.fast_check(T[b], margin=True)
        print('   %-11s %s; %s' % (b, 'VALID' if rc == 0 else 'NOT VALID (%d paths)' % len(bad), summ))
    print('contradictions: %d' % contra)
    return 0


if __name__ == '__main__':
    sys.exit(main())
