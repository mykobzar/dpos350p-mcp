"""Trends over a long record (replacement for the old MCP's dpos_log_* "measurement log" for queue 1, docs/60): the record is split into
windows, each gets min, max, peak-to-peak, mean, AC RMS, frequency (by rising edges with hysteresis); a summary for
each quantity (min/max/mean/spread and where) and outliers — windows farther than k·σ from the median. Arrays go to .npz."""
import numpy as np

from .analysis_measure import levels, schmitt, transitions

METRICS = ('min', 'max', 'pp', 'mean', 'ac_rms', 'frequency')


def trend(v, fs=None, windows=200, k_sigma=5.0):
    """v — chunk values, windows — number of windows (≥ 2). → dict(arrays=…, summary=…, outliers=…)."""
    v = np.asarray(v)
    n = len(v)
    windows = int(max(2, min(windows, n // 16)))
    w = n // windows
    if w < 4:
        raise ValueError('too few samples for %d windows' % windows)
    x = v[:w * windows].reshape(windows, w).astype(np.float64)
    a = dict(min=x.min(1), max=x.max(1), mean=x.mean(1))
    a['pp'] = a['max'] - a['min']
    a['ac_rms'] = x.std(1)
    base, top, _ = levels(v)
    freq = np.full(windows, np.nan)
    if top > base:
        mid, h = (top + base) / 2, 0.1 * (top - base)
        ups, _ = transitions(schmitt(v, mid - h, mid + h))
        k = fs or 1.0
        lo = np.searchsorted(ups, np.arange(windows) * w)
        hi = np.searchsorted(ups, (np.arange(windows) + 1) * w)
        for i in np.flatnonzero(hi - lo >= 2):    # frequency: (rises − 1) / time between the first and last one in the window
            u = ups[lo[i]:hi[i]]
            freq[i] = (len(u) - 1) * k / float(u[-1] - u[0])
    a['frequency'] = freq
    a['t'] = (np.arange(windows) + 0.5) * w / (fs or 1.0)
    summ, outl = {}, []
    for m in METRICS:
        y = a[m]
        ok = np.isfinite(y)
        if not ok.any():
            summ[m] = None
            continue
        yy = y[ok]
        med = float(np.median(yy))
        mad = float(np.median(np.abs(yy - med))) * 1.4826
        summ[m] = dict(min=float(yy.min()), max=float(yy.max()), mean=float(yy.mean()), std=float(yy.std()),
                       median=med, at_min=float(a['t'][ok][np.argmin(yy)]), at_max=float(a['t'][ok][np.argmax(yy)]))
        if mad > 0:
            bad = np.flatnonzero(ok & (np.abs(np.nan_to_num(y) - med) > k_sigma * mad))
            for i in bad[:20]:
                outl.append(dict(metric=m, window=int(i), t=float(a['t'][i]), value=float(y[i]), median=med,
                                 sigmas=round(abs(float(y[i]) - med) / mad, 1)))
    return dict(window_samples=w, windows=windows, time_unit='s' if fs else 'samples', arrays=a, summary=summ,
                outliers=outl)
