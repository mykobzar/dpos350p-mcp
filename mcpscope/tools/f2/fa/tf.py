import json,sys,numpy as np
np.set_printoptions(linewidth=250)
def load(path):
    d=json.load(open(path)); fr=[np.frombuffer(bytes.fromhex(h),dtype=np.uint8).astype(float) for h in d['frames']]
    return d,fr
def fit(x,n,per):
    w=2*np.pi/per
    A=np.c_[np.sin(w*n),np.cos(w*n),np.ones(len(n))]
    # robust: 2 passes
    c=np.linalg.lstsq(A,x,rcond=None)[0]; r=x-A@c
    m=abs(r)<4
    c=np.linalg.lstsq(A[m],x[m],rcond=None)[0]
    return A@c
def bus_res(path):
    d,fr=load(path); per=d['period']; order=d['order']; out={}
    for f in fr:
        n=np.arange(len(f))
        for pl in range(8):
            b=order[pl]; nn=n[pl::8]; x=f[pl::8]
            # refine period per frame using whole frame? use given
            y=fit(x,nn,per)
            out.setdefault(b,[]).append((x,y))
    return d,{b:(np.concatenate([a for a,_ in v]),np.concatenate([a for _,a in v])) for b,v in out.items()}
if __name__=='__main__':
    for path in sys.argv[1:]:
        d,res=bus_res(path)
        print('==',path,'duty',d['duty'],'order',d['order'])
        for b in range(8):
            x,y=res[b]; e=x-y
            g=np.abs(e)
            print(f' bus {b}: rms {e.std():.2f} |e|>4: {1e4*(g>4).mean():7.1f} >6: {1e4*(g>6).mean():7.1f} >12: {1e4*(g>12).mean():7.1f} >24: {1e4*(g>24).mean():7.1f}  range {x.min():.0f}..{x.max():.0f}')
