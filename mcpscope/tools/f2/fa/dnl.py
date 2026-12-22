import sys,numpy as np
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from tf import bus_res
def dnl(x,y):
    lo,hi=int(np.rint(y.min()))+4,int(np.rint(y.max()))-4
    h=np.bincount(x.astype(int),minlength=256).astype(float)
    # expected from the sine fit: arcsine density integral per code using fitted y distribution smoothed: use histogram of y with noise 1 LSB
    rng=np.random.default_rng(1)
    ys=np.concatenate([y+rng.normal(0,0.9,len(y)) for _ in range(8)])
    he=np.bincount(np.clip(np.rint(ys),0,255).astype(int),minlength=256)/8
    c=np.arange(lo,hi+1); r=h[c]/he[c]
    return c,r
if __name__=='__main__':
    for path in sys.argv[1:]:
        d,res=bus_res(path)
        print('==',path,'duty',d['duty'])
        for b in range(8):
            x,y=res[b]; c,r=dnl(x,y); e=x-y
            miss=c[r<0.1]
            print(f' bus {b}: rms_e {e.std():.2f} DNLrms {np.std(r-1):.2f} miss(<0.1) {len(miss):2d} weak(<0.5) {int((r<0.5).sum()):2d} max {r.max():.1f} |e|>4/1e4 {1e4*(abs(e)>4).mean():7.1f}  miss: {miss.tolist()}')
