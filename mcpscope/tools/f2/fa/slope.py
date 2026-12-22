import sys,numpy as np,json
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from tf import load,fit
path=sys.argv[1]; buses=[int(b) for b in sys.argv[2].split(',')]
d,fr=load(path); per=d['period']; order=d['order']; w=2*np.pi/per
for b in buses:
    pl=order.index(b); H={+1:np.zeros(256),-1:np.zeros(256)}; E={+1:[],-1:[]}
    for f in fr:
        n=np.arange(len(f))[pl::8]; x=f[pl::8]; y=fit(x,n,per)
        # slope sign via derivative of fit
        dy=np.gradient(y); s=np.sign(dy).astype(int)
        for sg in (1,-1):
            m=s==sg
            H[sg]+=np.bincount(x[m].astype(int),minlength=256)
    lo=int(min(np.nonzero(H[1])[0][0],np.nonzero(H[-1])[0][0]))+4; hi=int(max(np.nonzero(H[1])[0][-1],np.nonzero(H[-1])[0][-1]))-4
    tot=H[1]+H[-1]; med=np.median(tot[lo:hi])
    up=[c for c in range(lo,hi) if H[1][c]<0.05*med/2]; dn=[c for c in range(lo,hi) if H[-1][c]<0.05*med/2]
    print(f'bus {b}: missing on rising slope  {up}')
    print(f'        missing on falling slope {dn}')
