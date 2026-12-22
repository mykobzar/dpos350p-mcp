#!/usr/bin/env python3
"""F2-U2: "background" of faulty samples — from saved device sine frames (runs/*/**/f2_lanes_frame.hex, σ of the second difference ≤ 4)
and, optionally, from an RXCAL failure frame (.bin, 16-byte header). Second difference along the lane d = x[n+8] − 2x[n] + x[n−8]; spike — |d| > 11;
sample error e = x[n] − (−x[n−16] + 4x[n−8] + 4x[n+8] − x[n+16]) / 6.
  u_lane_bg.py [--runs FOLDER] [--bin FRAME.bin]"""
import argparse
import collections
import glob
import os

import numpy as np


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--runs', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runs'))
    ap.add_argument('--bin')
    a = ap.parse_args()
    L, M, E, P, T = (collections.Counter() for _ in range(5))
    nf = 0
    for f in sorted(glob.glob(os.path.join(a.runs, '*', '**', 'f2_lanes_frame.hex'), recursive=True)):
        if '/F2-R/' in f:                                   # FIFO failure frame 0xF2E9 — not background
            continue
        y = np.frombuffer(bytes.fromhex(open(f).read().strip()), np.uint8).astype(np.int16)
        d = y[16:] - 2 * y[8:-8] + y[:-16]
        if d.std() > 4:                                     # two-tone K3 frames — not a sine
            continue
        nf += 1
        T.update((y[7::8] // 4 * 4).tolist())
        for n in range(16, len(y) - 16):
            if abs(int(d[n - 8])) <= 11:
                continue
            L[n % 8] += 1
            if n % 8 == 7:
                M[n % 32] += 1
                pr = (-y[n - 16] + 4 * y[n - 8] + 4 * y[n + 8] - y[n + 16]) / 6
                E[int(round(float(y[n] - pr)))] += 1
                P[int(pr) // 4 * 4] += 1
    print('sine frames: %d (48 640 samples each)' % nf)
    print('spikes |d| > 11 by lane:', dict(sorted(L.items())))
    print('lane 7 by index mod 32:', dict(sorted(M.items())))
    print('lane 7, error e (codes):', dict(sorted(E.items())))
    print('lane 7, spikes per 1e5 samples by expected code (≥ 30):',
          {'%d…%d' % (k, k + 3): round(1e5 * P[k] / T[k]) for k in sorted(P) if T[k] and 1e5 * P[k] / T[k] >= 30})
    if a.bin:
        y = np.fromfile(a.bin, np.uint8).astype(np.int16)[16:]
        for st in (1, 8):
            d = y[2 * st:] - 2 * y[st:-st] + y[:-2 * st]
            i = np.argsort(-np.abs(d))[:6]
            print('%s, step %d: σ %.2f; largest (n, d, x[n−s], x[n], x[n+s]):' % (os.path.basename(a.bin), st, d.std()),
                  [(int(k + st), int(d[k]), *y[k:k + 2 * st + 1:st].tolist()) for k in i])
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
