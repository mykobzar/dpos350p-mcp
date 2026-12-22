#!/usr/bin/env python3
"""Expected checksum of dsp/dsp_selftest.c, computed exactly on the PC (integers in units of 1/256).
    python3 check/dsp_ref.py            -> prints 0x........ (must equal DSP_SELFTEST_EXPECT in dsp/dsp.h)
The data formulas are the same as fill() in dsp_selftest.c; all values are multiples of 1/16, products — of 1/256, so float32 on
the device gives exactly the same (sum ≤ 128 -> 16 significant bits out of 24)."""
import sys

N, M = 64, 8
xr = [(k * 7 + 3) % 33 - 16 for k in range(N)]      # ×16
xi = [(k * 11 + 5) % 33 - 16 for k in range(N)]
hr = [(k * 13 + 1) % 33 - 16 for k in range(N)]
hi = [(k * 5 + 9) % 33 - 16 for k in range(N)]


def fnv(h, v):
    v &= 0xFFFFFFFF
    for s in (0, 8, 16, 24):
        h ^= (v >> s) & 0xFF
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def expect():
    h = 2166136261
    for m in range(M):
        r = sum(xr[(k + m) % N] * hr[k] - xi[(k + m) % N] * hi[k] for k in range(N))   # ×256
        i = sum(xr[(k + m) % N] * hi[k] + xi[(k + m) % N] * hr[k] for k in range(N))
        h = fnv(fnv(h, r), i)
    return h


if __name__ == '__main__':
    e = expect()
    print('0x%08X' % e)
    if len(sys.argv) > 1:                                   # --check dsp.h
        txt = open(sys.argv[-1]).read()
        ok = ('0x%08Xu' % e) in txt
        print('dsp.h:', 'matches' if ok else 'does NOT match')
        sys.exit(0 if ok else 1)
