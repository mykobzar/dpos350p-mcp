"""Vector set configuration (<name>_cfg.json from common/model/vectors) → cfg.vh for the tb_ddc.v testbench.

Run: python3 -I cfg2vh.py <name>_cfg.json <output cfg.vh>
Checks that the set is variant R within the FPGA design limits (D1 = 0, N1 = 2, N2 = 4, abits 10, amp 255, OB 16, D2 = 2·log2(P)+2,
bias1 = 0), and that K_k = ((k·ftw) mod 2^32) >> 16.
"""
import json
import sys

src, dst = sys.argv[1], sys.argv[2]
c = json.load(open(src))
P = c['P']
LP = {8: 3, 16: 4}[P]
need = dict(abits=10, amp=255, D1=0, N1=2, N2=4, OB=16, D2=2 * LP + 2, bias1=0)
bad = {k: (c[k], v) for k, v in need.items() if c[k] != v}
if bad:
    sys.exit('set outside the design: %s' % bad)
assert all(c['K'][k] == ((k * c['ftw']) % 2 ** 32) >> 16 for k in range(P)), 'K does not match ftw'
assert 4 <= c['R2'] <= 64 and 0 <= c['S'] <= 38
kv = ', '.join("16'd%d" % c['K'][k] for k in reversed(range(P)))
with open(dst, 'w') as f:
    f.write('// from %s (cfg2vh.py)\n' % src.split('/')[-1])
    f.write('localparam integer P = %d;\n' % P)
    f.write("localparam [31:0] FTW = 32'd%d;\n" % c['ftw'])
    f.write("localparam [31:0] PHI0 = 32'd%d;\n" % c['phi0'])
    f.write('localparam [16*P-1:0] KV = {%s};\n' % kv)
    f.write('localparam integer R2 = %d;\n' % c['R2'])
    f.write('localparam integer S = %d;\n' % c['S'])
    f.write('localparam integer NW = %d;\n' % c['nwords'])
    f.write('localparam integer NO = %d;\n' % c['nout'])
    dg = c.get('dg', [0, 0, 0, 0])                      # R3-b round 4: variant RG (lane corrections), without the key — R
    f.write('localparam integer GAIN = %d;\n' % (1 if 'dg' in c else 0))
    f.write("localparam [35:0] DG = {%s};\n" % ', '.join("9'h%03x" % (d & 0x1FF) for d in reversed(dg)))
print('%s: P %d ftw %d R2 %d S %d words %d outputs %d' % (src.split('/')[-1], P, c['ftw'], c['R2'], c['S'], c['nwords'], c['nout']))
