"""R4-g. Comparison of chain outputs: A7 NEON against A7 scalar (must be bit-exact) and A7 against PC (float may differ: VFP + FMA).
   python3 -I cmp.py PREFIX STEREO   (files PREFIX_{s,n,host}.{aud,mpx,res})"""
import array, math, struct, sys
pre = sys.argv[1]
def rd(tag, ext):
    a = array.array('h'); a.frombytes(open(f'{pre}_{tag}.{ext}', 'rb').read()); return a
def res(tag):
    b = open(f'{pre}_{tag}.res', 'rb').read()
    v = struct.unpack_from('<12i', b)
    ps = b[48:56].decode('latin1'); rt = b[56:120].split(b'\0')[0][:v[3]].decode('latin1')
    f = struct.unpack_from('<8f', b, 120)
    return v, ps, rt, f, b
def cmp(a, b):
    n = min(len(a), len(b))
    if len(a) != len(b): return f'lengths {len(a)}/{len(b)}'
    d = [abs(a[i] - b[i]) for i in range(n)]
    neq = sum(1 for x in d if x)
    if not neq: return f'bit-exact ({n})'
    se = sum(x * x for x in a) or 1; sd = sum(x * x for x in d)
    return f'equal {100 * (n - neq) / n:.2f} %, max |Δ| {max(d)}, {10 * math.log10(se / sd):.1f} dB'
name = pre.split('/')[-1]
rs, rn, rh = res('s'), res('n'), res('host')
print(f'{name}: NEON vs scalar (A7): audio {cmp(rd("s", "aud"), rd("n", "aud"))}; MPX {cmp(rd("s", "mpx"), rd("n", "mpx"))}; '
      f'RDS/measurement result {"bit-exact" if rs[4] == rn[4] else "DIFFERENT"}')
print(f'  A7 vs PC: audio {cmp(rd("host", "aud"), rd("s", "aud"))}; MPX {cmp(rd("host", "mpx"), rd("s", "mpx"))}; result {"bit-exact" if rs[4] == rh[4] else "differs"}')
for tag, r in (('A7 NEON', rn), ('PC', rh)):
    v, ps, rt, f, _ = r
    print(f'  {tag}: PI {v[0] & 0xffff:04X} PS "{ps}" RT "{rt[:40]}" blocks {v[5]} uncorr. {v[7]} stereo {v[10]}; C/N {f[0]:.2f} dB, offset {f[2]:.1f} Hz, pilot {f[3]:.3f} Hz')
