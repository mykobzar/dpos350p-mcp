"""P-9 B3: measurements on a FAST frame (core/fmeas.c) — bit for bit against a scalar computation in Python.

The real core/fmeas.c is built (gcc, PC, -DFMEAS_HOST) and called via ctypes. Reference — the earlier formulas of core/p1meas.c
and core/p1frame.c measure() (Ch-036), written in scalar form, one sample at a time, on Python integers. Frames: random (≥ 10⁴)
of various lengths, including lengths not a multiple of 16; all 0; all 255; a square wave with a known period; limit lengths.
The functions are pure (no registers) — failures: n = 0 and n > FM_MAX_N."""
import ctypes as C
import os
import random
import subprocess
import time

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(os.path.dirname(HERE), 'core')
MAXN = 65535


class Stats(C.Structure):
    _fields_ = [('vmin', C.c_uint32), ('vmax', C.c_uint32), ('sum', C.c_uint32), ('sq', C.c_uint64)]


class Edges(C.Structure):
    _fields_ = [('edges', C.c_uint32), ('first', C.c_uint32), ('last', C.c_uint32)]


class Res(C.Structure):
    _fields_ = [('vmin', C.c_uint8), ('vmax', C.c_uint8), ('edges', C.c_uint16), ('mean_q8', C.c_int32),
                ('rms_q8', C.c_uint32), ('period_q8', C.c_uint32)]


@pytest.fixture(scope='module')
def lib(tmp_path_factory):
    d = tmp_path_factory.mktemp('fmeas')
    so = str(d / 'fmeas.so')
    subprocess.run(['gcc', '-std=gnu11', '-O2', '-fPIC', '-shared', '-DFMEAS_HOST', '-Wall', '-Wextra', '-Werror', '-Wno-builtin-declaration-mismatch',
                    '-I' + CORE, os.path.join(CORE, 'fmeas.c'), '-o', so], check=True)
    L = C.CDLL(so)
    L.fm_measure.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(Res)]
    L.fm_stats.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(Stats)]
    L.fm_edges.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_uint32, C.POINTER(Edges)]
    L.fm_pack.argtypes = [C.POINTER(Res), C.c_void_p]
    return L


def buf(data):
    """16-byte aligned buffer, like a frame in the device memory."""
    raw = C.create_string_buffer(len(data) + 32)
    off = (-C.addressof(raw)) % 16
    C.memmove(C.addressof(raw) + off, bytes(data), len(data))
    return raw, C.c_void_p(C.addressof(raw) + off)


def isqrt64(x):
    r, b = 0, 1 << 62
    while b > x:
        b >>= 2
    while b:
        if x >= r + b:
            x -= r + b
            r = (r >> 1) + b
        else:
            r >>= 1
        b >>= 2
    return r


def ref_edges(s, hi, lo):
    above = s[0] > hi
    edges = first = last = 0
    for i, v in enumerate(s):
        if not above and v > hi:
            above = True
            if not edges:
                first = i
            last = i
            edges += 1
        elif above and v < lo:
            above = False
    return edges, first, last


def ref_measure(s):
    n = len(s)
    sm, sq = sum(s), sum(v * v for v in s)
    mean = (sm << 8) // n
    var = ((sq << 16) - ((sm * sm << 16) // n)) // n
    rms = isqrt64(var)
    h = max(rms >> 9, 1)
    m8 = (mean + 128) >> 8
    hi, lo = m8 + h, (m8 - h if m8 > h else 0)
    e, f, la = ref_edges(s, hi, lo)
    per = (((la - f) << 8) // (e - 1)) if e >= 2 else 0
    return (min(s), max(s), min(e, 0xFFFF), mean, rms, per & 0xFFFFFFFF)


def got(lib, s):
    raw, p = buf(s)
    r = Res()
    assert lib.fm_measure(p, len(s), C.byref(r)) == 0
    return (r.vmin, r.vmax, r.edges, r.mean_q8, r.rms_q8, r.period_q8)


def frames(rng, count):
    for k in range(count):
        n = rng.choice([1, 2, 15, 16, 17, 31, 33, 100, 1000, 3040, 4096, 5001, 12345]) if k % 3 else rng.randint(1, 3000)
        kind = k % 6
        if kind == 0:
            s = [rng.randrange(256) for _ in range(n)]
        elif kind == 1:                                   # sine with noise
            import math
            a, off, w = rng.uniform(1, 127), rng.uniform(40, 215), rng.uniform(0.01, 1.2)
            s = [max(0, min(255, int(off + a * math.sin(w * i) + rng.gauss(0, rng.uniform(0, 6))))) for i in range(n)]
        elif kind == 2:                                   # square wave
            p = rng.randint(2, 200)
            lo_, hi_ = rng.randrange(0, 120), rng.randrange(130, 256)
            s = [hi_ if (i // p) % 2 else lo_ for i in range(n)]
        elif kind == 3:                                   # narrow range (hysteresis 1 code)
            b = rng.randrange(0, 250)
            s = [b + rng.randrange(0, 4) for _ in range(n)]
        elif kind == 4:                                   # range edges
            s = [rng.choice((0, 255, 1, 254)) for _ in range(n)]
        else:
            s = [rng.randrange(256) if rng.random() < 0.02 else 128 for _ in range(n)]
        yield s


def test_random_frames_bit_exact(lib):
    rng = random.Random(36)
    cnt = 0
    for s in frames(rng, 10200):
        assert got(lib, s) == ref_measure(s), (len(s), cnt)
        cnt += 1
    assert cnt >= 10000


def test_edges_any_thresholds(lib):
    """fm_edges on its own, any thresholds, including hi ≥ 255 and lo > 255."""
    rng = random.Random(5)
    for k in range(3000):
        n = rng.choice([1, 15, 16, 17, 40, 200, 777])
        s = [rng.choice((0, 3, 128, 250, 255)) if k % 2 else rng.randrange(256) for _ in range(n)]
        hi, lo = rng.choice((0, 1, 100, 254, 255, 256, 300)), rng.choice((0, 1, 100, 254, 255, 256, 300))
        raw, p = buf(s)
        e = Edges()
        lib.fm_edges(p, n, hi, lo, C.byref(e))
        assert (e.edges, e.first, e.last) == ref_edges(s, hi, lo), (n, hi, lo)


def test_stats_long(lib):
    """Accumulator limits: all 255 at the limit length, all 0, lengths not a multiple of 16."""
    for n in (MAXN, 65520, 48640, 16385, 32769, 1):
        for fill in (0, 255):
            s = [fill] * n
            assert got(lib, s) == ref_measure(s), (n, fill)
    rng = random.Random(1)
    s = [rng.randrange(256) for _ in range(MAXN)]
    raw, p = buf(s)
    st = Stats()
    lib.fm_stats(p, MAXN, C.byref(st))
    assert (st.vmin, st.vmax, st.sum, st.sq) == (min(s), max(s), sum(s), sum(v * v for v in s))


@pytest.mark.parametrize('period', [2, 3, 10, 16, 17, 50, 64, 100, 999])
@pytest.mark.parametrize('n', [4000, 4096, 48640])
def test_square_wave_period(lib, period, n):
    """Square wave with a known period: the period in samples ×256 equals P·256 (a whole number of periods between the first and the last rise)."""
    half = period / 2
    s = [200 if (i % period) >= half else 50 for i in range(n)]
    r = got(lib, s)
    assert r == ref_measure(s)
    if period % 2 == 0:
        assert r[5] == period * 256 and r[0] == 50 and r[1] == 200


def test_edge_cases_and_refusals(lib):
    raw, p = buf([7] * 16)
    r = Res(vmin=9, vmax=9, edges=9, mean_q8=9, rms_q8=9, period_q8=9)
    assert lib.fm_measure(p, 0, C.byref(r)) == -1 and (r.vmin, r.edges, r.mean_q8, r.period_q8) == (0, 0, 0, 0)
    r = Res(edges=9)
    raw, p = buf([7] * (MAXN + 1))
    assert lib.fm_measure(p, MAXN + 1, C.byref(r)) == -1 and r.edges == 0
    # all 0 and all 255: no rises, period 0
    for fill in (0, 255):
        assert got(lib, [fill] * 100) == (fill, fill, 0, fill * 256, 0, 0)


def test_pack_layout(lib):
    r = Res(vmin=1, vmax=2, edges=0x0403, mean_q8=-2, rms_q8=0x0A090807, period_q8=0x0E0D0C0B)
    out = C.create_string_buffer(16)
    lib.fm_pack(C.byref(r), out)
    assert out.raw == bytes([1, 2, 3, 4, 0xFE, 0xFF, 0xFF, 0xFF, 7, 8, 9, 10, 11, 12, 13, 14])


def test_time_640_words(lib, capsys):
    """Estimate: a frame of 640 words = 10,240 samples, x86 (on the device — later)."""
    rng = random.Random(2)
    s = [128 + int(60 * ((i // 25) % 2 * 2 - 1)) + rng.randrange(-3, 4) for i in range(640 * 16)]
    raw, p = buf(s)
    r = Res()
    t = time.perf_counter()
    for _ in range(2000):
        lib.fm_measure(p, len(s), C.byref(r))
    us = (time.perf_counter() - t) / 2000 * 1e6
    with capsys.disabled():
        print('\nfm_measure 640 words (10240 samples), x86: %.1f us' % us)
