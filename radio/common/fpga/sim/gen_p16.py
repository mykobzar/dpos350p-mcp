"""Vectors for P = 16 (single channel, DDC study §5 last item; they are not in common/model/vectors) — from the same reference.

Run: python3 -I gen_p16.py <dir>
Imports common/model/vectors.py and ddc.py (read only; files are written to <dir>, not to common/model/vectors).
Sets: p16fm (FM 94.4 MHz at fs 873.6, 3 072 words, R2 48, S 20) and p16e0…p16e1 (edges, 1 024 words; ftw 2^30+12345, R2 13,
S 4; ftw 2^32−1, R2 64, S 30). P = 16: CIC1 — 4 stages (y1 24 bit), D2 = 10.
"""
import os
import sys

sys.dont_write_bytecode = True
H = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(H, '..', '..', 'model'))
import ddc  # noqa: E402
import vectors  # noqa: E402

vectors.OUT = sys.argv[1]
os.makedirs(vectors.OUT, exist_ok=True)
fs, fc = 873.6, 94.4e6
x = vectors.scenario(fs, fc, 'fm')[: 16 * 3072].reshape(-1, 16)
vectors.write('p16fm', x, ddc.CfgR(P=16, D2=10, ftw=ddc.ftw_of(fc, fs * 1e6), R2=48, S=20), 'P16 FM')
for i, (ftw, R2, S) in enumerate(((0x40000000 + 12345, 13, 4), (0xFFFFFFFF, 64, 30))):
    vectors.write(f'p16e{i}', vectors.edge_input(1024, P=16), ddc.CfgR(P=16, D2=10, ftw=ftw, R2=R2, S=S), 'P16 edges')
print('P16: p16fm p16e0 p16e1 ->', vectors.OUT)
