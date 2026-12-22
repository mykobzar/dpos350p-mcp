"""DAB/FM frequency plan for direct sampling on the DPOS350P.
For an fs (MSps) it computes where the following land: strong local signals (their aliases and lane-interleaving images k*fs/L ± f),
constant lane offset spurs k*fs/L. Rejects fs values where anything lands inside the band of the wanted block.
Source of the signal list: our own channel scan (scan_channels.txt) and reception notes from 2026-12-05.
"""
import sys
import numpy as np

FM = [88.2, 88.9, 91.5, 93.1, 96.3, 98.3, 101.3]                    # local FM, MHz
DAB = {"5A":174.928,"5B":176.640,"5C":178.352,"5D":180.064,"6A":181.936,"6B":183.648,"6C":185.360,
       "6D":187.072,"7A":188.928,"7B":190.640,"7C":192.352,"7D":194.064,"8A":195.936,"10C":213.360,"10D":215.072}
DVBT = [474, 482, 490, 514, 594, 602, 650, 666, 674, 682, 690]          # channels above threshold in the Pluto scan
STRONG = [(f, 0.1) for f in FM] + [(f, 0.77) for f in DAB.values()] + [(f, 3.8) for f in DVBT]

def alias(f, fs):
    f = f % fs
    return fs - f if f > fs / 2 else f

def check(fc, half_bw, fs, lanes):
    hits = []
    for k in range(1, lanes):
        s = alias(k * fs / lanes, fs)
        if abs(s - fc) < half_bw + 0.05:
            hits.append(f"lane offset k={k} -> {s:.2f}")
    for f, bw in STRONG:
        if abs(f - fc) < 0.5:
            continue                                      # the wanted signal itself
        for k in range(0, lanes):
            for sgn in (+1, -1):
                img = alias(k * fs / lanes + sgn * f, fs)
                if abs(img - fc) < half_bw + bw:
                    hits.append(f"{f:.1f} MHz {'alias' if k == 0 else f'image k={k}'} -> {img:.2f}")
                if k == 0:
                    break
    return sorted(set(hits))

if __name__ == "__main__":
    fc = float(sys.argv[1]) if len(sys.argv) > 1 else 190.640
    hbw = float(sys.argv[2]) if len(sys.argv) > 2 else 0.77
    for title, scale, lanes in (("single channel CH1, 8 lanes", 1, 8), ("two channels, CH2, 4 lanes", 2, 4)):
        print(f"== {title}: fc {fc} MHz ±{hbw}")
        good = []
        for fs0 in np.arange(800, 1000.01, 0.5):
            fs = fs0 / scale
            h = check(fc, hbw, fs, lanes)
            if not h:
                good.append(fs0)
        bad = [x for x in np.arange(800, 1000.01, 0.5) if x not in good]
        print(f"  clean fs (step 0.5): {len(good)} of {len(good)+len(bad)}")
        for fs0 in (800, 850, 871.52, 900, 950, 1000):
            print(f"  fs={fs0}: {check(fc, hbw, fs0/scale, lanes) or 'clean'}")
