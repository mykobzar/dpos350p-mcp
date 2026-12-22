import sys,numpy as np
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from tf import bus_res
path=sys.argv[1]; buses=[int(b) for b in sys.argv[2].split(',')]
d,res=bus_res(path)
print('==',path,'duty',d['duty'])
for b in buses:
    x,y=res[b]; e=x-y
    lo,hi=int(x.min()),int(x.max())
    hist=np.bincount(x.astype(int),minlength=256)
    # expected hist from fitted y (rounded)
    hexp=np.bincount(np.clip(np.rint(y),0,255).astype(int),minlength=256)
    print(f' bus {b}: code: observed/expected count (x100/exp), mean err of samples whose ideal rounds to code')
    yi=np.rint(y).astype(int)
    line=[]
    for c in range(lo+3,hi-2):
        m=yi==c
        me=e[m].mean() if m.any() else 0
        big=(np.abs(e[m])>4).mean()*100 if m.any() else 0
        r=hist[c]/max(hexp[c],1)
        line.append(f'{c:3d}{"*" if c%8==0 else " "} r={r:4.2f} me={me:+5.2f} bad%={big:5.1f}')
    for i in range(0,len(line),4): print('   '+' | '.join(line[i:i+4]))
