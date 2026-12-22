import numpy as np
st=[88.2,88.9,91.5,93.1,96.3,98.3,101.3]
FM=(87.5,108.0)
bands={'DAB7B':(189.9,191.4),'TETRA_DL':(390,395),'TETRA_UL':(380,385),'DVBT26':(510,518),'DVBT36':(590,598),'DVBT43':(646,654),
'LTE700DL':(758,788),'LTE800DL':(791,821),'LTE800UL':(832,862),'GSM900UL':(880,915),'GSM900DL':(925,960),'AIR':(118,137),'2m':(144,146)}
def fold(f,fs):
    f=f%fs
    return fs-f if f>fs/2 else f
def analyze(clk0,verbose=False):
    fs=10*clk0; fch=fs/2; L=fs/8
    tones=set()
    for n in range(1,12):
        for base,name in ((clk0,'CLK0'),(L,'Lane'),(fs/16,'SCLK'),(5*clk0,'PLL')):
            t=fold(n*base,fch)
            if FM[0]<=t<=FM[1]: tones.add((round(t,3),f'{n}x{name}'))
    bad=[]
    for t,_ in tones:
        for s in st:
            if abs(t-s)<0.15: bad.append(('tone',t,s))
    # direct alias and lane-mismatch images (4 lanes per channel -> k*L +- f)
    hits=[]
    for name,(a,b) in bands.items():
        for k in range(0,4):
            for sg in (1,-1):
                lo=fold(k*L+sg*a,fch); hi=fold(k*L+sg*b,fch)
                l,h=min(lo,hi),max(lo,hi)
                if h-l>(b-a)+1: continue
                if h>=FM[0] and l<=FM[1]:
                    kind='alias' if k==0 or abs(k*L+sg*a)>fch else 'lane'
                    if k==0: kind='alias'
                    hits.append((name,k,round(l,2),round(h,2),kind))
    # FM stations mirrored by lane mismatch onto other stations
    mir=[]
    for s in st:
        for k in range(1,4):
            for sg in (1,-1):
                m=fold(k*L+sg*s,fch)
                for s2 in st:
                    if s2!=s and abs(m-s2)<0.15: mir.append((s,k,round(m,3),s2))
    return sorted(tones),bad,hits,mir
for c in [80,82,84,85,86,88,90,95,100]:
    t,b,h,m=analyze(c)
    print(f'CLK0={c} fs={10*c} ch={5*c}  tones={t}\n  tone-on-station={b}\n  band hits={h}\n  FM mirror on station={m}\n')
# scan best
good=[]
for c in np.arange(80,100.01,0.1):
    t,b,h,m=analyze(round(c,1))
    strong=[x for x in h if x[0] in('DAB7B','LTE800DL','GSM900DL','TETRA_DL')]
    good.append((len(b)+len(m)+len(strong),round(c,1),len(b),len(m),[x[0] for x in strong]))
good.sort()
print(good[:25])
