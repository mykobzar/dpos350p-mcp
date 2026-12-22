import json, glob, math, random, sys, collections
import os; R = os.path.join(os.environ.get('U7C_DATA', '.'), '')  # folder with the F2-U5 capture data (U7C_DATA, default: current folder)
exec(open(__file__.rsplit('/',1)[0]+'/u7c_proto.py').read().split('D=int')[0].split('R = ')[0])
def missing(x):
    h=[0]*256
    for v in x: h[v]+=1
    nz=[c for c in range(256) if h[c]]; lo,hi=nz[0],nz[-1]; m=set()
    for c in range(lo+4,hi-3):
        w=sorted(h[d] for d in range(max(lo,c-16),min(hi,c+16)+1) if d!=c)
        if h[c]*10<w[(3*len(w))//4]: m.add(c)
    return m
MODE=sys.argv[1]; D=int(sys.argv[2]); S=int(sys.argv[3]); N=int(sys.argv[4]); H=int(sys.argv[5])
def rng_of(w):
    a2,a,x,b,b2=w
    lo,hi=[],[]
    if 'p' in MODE: p=(a+b+1)//2; lo.append(p-D); hi.append(p+D)
    if 's' in MODE: lo.append(min(a,b)-S); hi.append(max(a,b)+S)
    if 'c' in MODE: pc=(-a2+4*a+4*b-b2)/6; lo.append(math.floor(pc)-D); hi.append(math.ceil(pc)+D)
    return range(max(0,min(lo)),min(255,max(hi))+1)
def kind(w,m):
    a2,a,x,b,b2=w; rng=rng_of(w)
    p=(a+b+1)//2
    if not all(c in m for c in range(p-H,p+H+1)): return 'oth'
    cand=set(c for c in rng if c not in m)
    for c in rng:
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
    for i in range(2,len(x)-2):
        d=x[i+1]-2*x[i]+x[i-1]
        if abs(d)<=32: continue
        dl=x[i]-2*x[i-1]+x[i-2]; dr=x[i+2]-2*x[i+1]+x[i]
        if abs(d)<abs(dl) or abs(d)<=abs(dr): continue
        out.append(i)
    return out
res=[]
for t in (1,2,3):
    x=open(R+'rx44_try%d/rxcal_fail_frame.bin'%t,'rb').read()[16:]; m=missing(x)
    res.append(''.join(kind(tuple(x[i-2:i+3]),m)[0] for i in events(x)))
real=collections.Counter()
for rate in ('950000','1000000'):
    j=json.load(open(R+'d44u_%s/f2_duty_0.json'%rate)); fr=[bytes.fromhex(f) for f in j['frames']]
    for k in range(8):
        xs=[f[k::8] for f in fr]; m=missing(b''.join(xs))
        for x in xs:
            for i in events(x): real[kind(tuple(x[i-2:i+3]),m)]+=1
j=json.load(open(R+'d44u_1000000/f2_duty_0.json')); fr=[bytes.fromhex(f) for f in j['frames']]
k=j['order'].index(4); m4=missing(b''.join(f[k::8] for f in fr))
m44=missing(open(R+'rx44_try2/rxcal_fail_frame.bin','rb').read()[16:])
def adcout(v,m):
    c=min(255,max(0,round(v)))
    if c not in m: return c
    lo=c; hi=c
    while lo in m: lo-=1
    while hi in m: hi+=1
    return lo if v-lo < hi-v else hi
random.seed(7); sim={}
for name,m in (('b4',m4),('r44',m44)):
    tot=adc=0
    while tot<N:
        A=random.uniform(40,110); ph=random.random()*2*math.pi; w=2*math.pi/105.7
        o=[adcout(128+A*math.sin(ph+w*t)+random.gauss(0,1.1),m) for t in range(7)]
        src=random.choice((2,4)); diff=o[src]^o[3]; bits=[b for b in range(8) if diff>>b&1]
        if not bits: continue
        x=list(o); x[3]=o[3]^(1<<random.choice(bits))
        if 3 not in [i for i in events(x) if i==3]: continue
        tot+=1; adc+= kind(tuple(x[1:6]),m)=='adc'
    sim[name]=adc
print(MODE,D,S,'H',H,'rx44',res,'real adc/total %d/%d'%(real['adc'],sum(real.values())),'sim false-ADC per',N,sim)
