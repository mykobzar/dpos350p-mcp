import json, glob, math, random, sys
import os; R = os.path.join(os.environ.get('U7C_DATA', '.'), '')  # folder with the F2-U5 capture data (U7C_DATA, default: current folder)
def missing(x):
    h=[0]*256
    for v in x: h[v]+=1
    nz=[c for c in range(256) if h[c]]; lo,hi=nz[0],nz[-1]; m=set()
    for c in range(lo+4,hi-3):
        w=sorted(h[d] for d in range(max(lo,c-16),min(hi,c+16)+1) if d!=c)
        if h[c]*10<w[(3*len(w))//4]: m.add(c)
    return m
D=int(sys.argv[1]) if len(sys.argv)>1 else 4
def kind(a,x,b,m):
    p=(a+b+1)//2
    rng=range(max(0,p-D),min(255,p+D)+1)
    if not any(c in m for c in rng): return 'oth'
    cand=set(c for c in rng if c not in m)
    for c in rng:                          # true value in a hole -> ADC outputs edge codes
        if c in m:
            lo=c
            while lo in m and lo>0: lo-=1
            hi=c
            while hi in m and hi<255: hi+=1
            cand.add(lo); cand.add(hi)
    for c in cand:
        E=x^c
        if E==0: return 'oth'
        for nb in (a,b):
            if E & ~(nb^c) == 0: return 'oth'
    return 'adc'
def events(x):
    out=[]
    for i in range(1,len(x)-1):
        d=x[i+1]-2*x[i]+x[i-1]
        if abs(d)<=32: continue
        dl=x[i]-2*x[i-1]+x[i-2] if i>=2 else 0
        dr=x[i+2]-2*x[i+1]+x[i] if i+2<len(x) else 0
        if abs(d)<abs(dl) or abs(d)<=abs(dr): continue
        out.append(i)
    return out
# 1 rx44
for t in (1,2,3):
    x=open(R+'rx44_try%d/rxcal_fail_frame.bin'%t,'rb').read()[16:]
    m=missing(x)
    print('rx44',t,[kind(x[i-1],x[i],x[i+1],m) for i in events(x)])
# 2 d44u frames
import collections
for rate in ('950000','1000000'):
    tot=collections.Counter(); maps={}
    files=sorted(glob.glob(R+'d44u_%s/f2_duty_*.json'%rate))
    lanes=collections.defaultdict(list)
    for f in files:
        j=json.load(open(f))
        if j['duty']!='4/4' and j.get('duty')!=1: pass
        for fr in j['frames']:
            b=bytes.fromhex(fr) if isinstance(fr,str) else bytes(fr)
            for k in range(8): lanes[(j['duty'],j['order'][k])].append(b[k::8])
    for key,frs in sorted(lanes.items()):
        allx=b''.join(frs); m=missing(allx)
        c=collections.Counter()
        for fx in frs:
            for i in events(fx): c[kind(fx[i-1],fx[i],fx[i+1],m)]+=1
        print(rate,key,'miss',len(m),dict(c))
