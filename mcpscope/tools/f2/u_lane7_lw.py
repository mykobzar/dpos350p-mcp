#!/usr/bin/env python3
"""F2-U3: lane 7 errors by receive delay position (raw data from --lane-window: lane_window_L7_raw.json; a frame is samples of one lane in a row).
Spike — |x[n+1] − 2x[n] + x[n−1]| > 11; e — sample error; "D3 constant" — the sample and both neighbouring words of the lane have the same bit 3 (all far from the 8k boundary).
  u_lane7_lw.py FILE…"""
import json,sys,numpy as np,collections
for f in sys.argv[1:]:
    d=json.load(open(f)); P=collections.defaultdict(lambda:[0,0,0]); E=collections.Counter(); cons=collections.Counter(); codes=collections.Counter()
    for r in d['rows']:
        y=np.frombuffer(bytes.fromhex(r['data']),np.uint8).astype(np.int16)
        dd=y[2:]-2*y[1:-1]+y[:-2]
        idx=np.nonzero(np.abs(dd)>11)[0]+1
        P[r['pos']][0]+=len(idx); P[r['pos']][1]+=len(y); P[r['pos']][2]+=int((np.abs(dd)>32).sum())
        for n in idx:
            if n<2 or n>len(y)-3: continue
            pr=(-y[n-2]+4*y[n-1]+4*y[n+1]-y[n+2])/6; e=int(round(float(y[n]-pr))); E[e]+=1; codes[int(pr)//8*8]+=1
            far=lambda v: 2<=v%8<=5
            p=int(round(float(pr)))
            if far(p) and far(int(y[n-1])) and far(int(y[n+1])) and abs(e)>=5:
                cons['D3 constant' if ((y[n-1]>>3)&1)==((p>>3)&1)==((y[n+1]>>3)&1) else 'D3 toggled']+=1
    tot=sum(v[0] for v in P.values()); N=sum(v[1] for v in P.values())
    print('==',f,'positions',len(P),'spikes',tot,'per 1e4: %.1f'%(1e4*tot/N),'|d2|>32:',sum(v[2] for v in P.values()))
    print('   by position (per 1e4):',' '.join('%d:%.0f'%(p,1e4*P[p][0]/P[p][1]) for p in sorted(P)))
    print('   e:',sorted(E.items())); print('   code:',sorted(codes.items())); print('   ',cons)
