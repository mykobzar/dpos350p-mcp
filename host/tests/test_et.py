"""Equivalent-time sampling (ET) and averaging by exact time on the PC (dpos2.mcp2.et): synthetic data with a known sine,
noise and jitter — times, the averaged frame, the ET grid, the jitter estimate."""
import json

import numpy as np
import pytest

from dpos2.mcp2 import et as ET

FS = 950e6
F = 7.8125e6 / FS                                      # sample^-1
M = 6000


def frames(n, noise=1.0, jit=0.0, amp=60.0, seed=1, quant=True, extra=None):
    """n sine segments with random phase (frames not synchronous with the signal, as with a trigger on samples)."""
    r = np.random.default_rng(seed)
    d = r.uniform(0, 1 / F, n) + r.normal(0, jit, n)   # segment shift, samples
    t = np.arange(M)
    S = np.array([128 + amp * np.sin(2 * np.pi * F * (t + dk)) + r.normal(0, noise, M) for dk in d])
    if extra is not None:
        S += extra
    return (np.clip(np.round(S), 0, 255) if quant else S), d


def true_cross(dk, level=128.0, amp=60.0):
    """The first ↑ crossing of level 128 (mid) after the start: sin(2πF(t + d)) = 0 rising → t = k/F − d."""
    t0 = (np.ceil(dk * F) / F) - dk
    return t0


@pytest.mark.parametrize('method,tol', [('sine', 0.03), ('fit', 0.25), ('linear', 0.4)])   # noise 1 code at a slope of 3 codes/sample
def test_crossing_accuracy(method, tol):
    S, d = frames(40, noise=1.0)
    by, level, hyst, f = ET.crossings(S, level=128.0, hyst=6.0, method=method, start=20)
    t = by[level]
    ref = np.array([true_cross(dk + 20 * 0) for dk in d])
    # compare with the nearest true crossing (the period is known)
    P = 1 / F
    err = (t - ref + P / 2) % P - P / 2
    assert np.isfinite(t).all() and np.sqrt(np.mean(err ** 2)) < tol     # in samples: 0.03 samples ≈ 32 ps


def test_average_recovers_sine_and_lowers_noise():
    S, d = frames(64, noise=3.0, quant=False)
    by, level, _, _ = ET.crossings(S, level=128.0, hyst=8.0, method='sine', start=20)
    avg, used, (a, b) = ET.average(S, by[level])
    # the true frame aligned to the median time: a sine with zero phase at ref
    ref = np.median(by[level])
    t = np.arange(M)
    true = 128 + 60 * np.sin(2 * np.pi * F * (t - ref))
    res = avg[a:b] - true[a:b]
    assert used == 64 and np.std(res) < 3.0 / np.sqrt(64) * 2         # noise dropped ≈ √N times


def test_equivalent_time_grid():
    K = 16
    S, d = frames(96, noise=0.5, quant=False)
    by, level, _, _ = ET.crossings(S, level=128.0, hyst=8.0, method='sine', start=20)
    grid, val, cnt = ET.equivalent_time(S, by[level], K, span=(-15, 300))
    assert abs(grid[1] - grid[0] - 1 / K) < 1e-9
    ok = cnt > 0
    assert ok.mean() > 0.95                                            # 96 random phases over 16 sample cells
    true = 128 + 60 * np.sin(2 * np.pi * F * grid)                     # ↑ crossing at time 0
    assert np.sqrt(np.nanmean((val[ok] - true[ok]) ** 2)) < 1.0


def test_jitter_metric():
    S, d = frames(60, noise=0.7)
    by, level, _, _ = ET.crossings(S, level=128.0, hyst=6.0, method='sine', start=20, levels_delta=10.0)
    j = ET.jitter(by, level, FS)
    assert j['estimate_sigma_ps'] < 100                                # acceptance target
    S2, _ = frames(60, noise=6.0, seed=2)                              # a noisy signal — the estimate is worse, the metric sees it
    by2, level2, _, _ = ET.crossings(S2, level=128.0, hyst=20.0, method='linear', start=20, levels_delta=10.0)
    assert ET.jitter(by2, level2, FS)['estimate_sigma_ps'] > j['estimate_sigma_ps']


def test_run_on_p1_record(tmp_path):
    S, d = frames(48, noise=1.0)
    base = str(tmp_path / 'p1x')
    np.savez(base + '.npz', series=S.astype(np.float32), seg_trigger=np.round(np.array([true_cross(x) for x in d])))
    json.dump(dict(sample_rate=FS), open(base + '.json', 'w'))
    r = ET.run(base, K=8)
    assert r['segments'] == 48 and r['et_coverage'] > 0.9 and r['jitter_ok']
    assert r['jitter']['vs_fpga_trigger_sigma_ps'] > r['jitter']['estimate_sigma_ps']   # a whole trigger sample is coarser
    z = np.load(r['file'])
    assert z['average'].shape == (M,) and z['et'].dtype == np.float32
    with pytest.raises(ET.EtError):
        ET.equivalent_time(S, np.zeros(48), K=64)
