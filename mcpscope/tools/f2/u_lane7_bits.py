#!/usr/bin/env python3
"""F2-U3: lane 7 errors in the archive of sine frames (run from the folder with saved run archives): bit 3 or ±8, whether line D3 toggled between lane words."""
import glob,numpy as np,collections
fs=sorted(f for f in glob.glob('*/**/f2_lanes_frame.hex',recursive=True) if 'F2-R/' not in f)
C=collections.Counter(); X=collections.Counter(); rows=[]; tog=collections.Counter(); togerr=collections.Counter(); bins=collections.Counter(); binerr=collections.Counter()
for f in fs:
    y=np.frombuffer(bytes.fromhex(open(f).read().strip()),np.uint8).astype(np.int16)
    d=y[16:]-2*y[8:-8]+y[:-16]
    if d.std()>4: continue
    for n in range(7+16,len(y)-16,8):
        pr=(-y[n-16]+4*y[n-8]+4*y[n+8]-y[n+16])/6; x=int(y[n]); p=int(round(pr))
        pb=p//8; bins[p]+=1
        out=abs(int(d[n-8]))>11
        if out: binerr[p]+=1
        if not out: continue
        flip=abs((x^8)-pr); ar=min(abs(x+8-pr),abs(x-8-pr))
        C['bit 3 flip closer' if flip<ar-0.5 else ('±8 arithm. closer' if ar<flip-0.5 else 'indistinguishable')]+=1
        X[format((x^p)&0xF8,'08b')]+=1
        # neighbouring words of lane 7 (n-8, n+8): does bit 3 differ?
        rows.append((x,p,int(y[n-8]),int(y[n+8])))
print(C); print('x XOR p (bits 3..7):',X.most_common(8))
# bit 3 of the true value and of the neighbours: is the 8k boundary crossed between neighbouring words?
nb=collections.Counter()
for x,p,a,b in rows:
    t3=(p>>3)&1; nb[('neighbour with a different bit 3' if ((a>>3)&1)!=t3 or ((b>>3)&1)!=t3 else 'neighbours with the same bit 3')]+=1
print(nb)
# error rate vs p mod 8 (distance to the bit 3 boundary)
m=collections.Counter(); mt=collections.Counter()
for p in bins: mt[p%8]+=bins[p]; m[p%8]+=binerr[p]
print('by p mod 8 (per 1e4):',{k:round(1e4*m[k]/mt[k],1) for k in range(8)})
print('--- strict selection: the true value is far from the bit 3 boundary for all three words (by the estimate p and the neighbours, margin ≥ 2 codes)')
st=collections.Counter(); ex=[]
for x,p,a,b in rows:
    far=lambda v: 2<=v%8<=5
    if far(p) and far(a) and far(b):
        same=((a>>3)&1)==((p>>3)&1)==((b>>3)&1)
        st['line D3 did not toggle (a, p, b with the same bit 3)' if same else 'toggled']+=1
        if same and len(ex)<8: ex.append((a,x,b,p))
print(st, 'examples (x[n-8], x[n], x[n+8], estimate):', ex)
