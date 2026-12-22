"""Host-side analysis: statistics, frequency, preview, saving .npz."""
import datetime
import json
import os

import numpy as np

DATA_DIR = os.path.expanduser(os.environ.get('DPOS_DATA_DIR', '~/dpos-data/dpos350p/data'))


def frequency(v, fs):
    """Frequency from mid-level crossings with 10 % peak-to-peak hysteresis → (Hz or None, number of periods)."""
    lo, hi = float(v.min()), float(v.max())
    if hi - lo <= 0:
        return None, 0
    mid, h = (lo + hi) / 2, (hi - lo) * 0.1
    state = v[0] > mid
    rises = []
    for i in np.flatnonzero((v > mid + h) | (v < mid - h)):
        s = v[i] > mid
        if s != state:
            state = s
            if s:
                rises.append(i)
    if len(rises) < 2:
        return None, 0
    periods = len(rises) - 1
    return periods * fs / (rises[-1] - rises[0]), periods


def stats(v, fs):
    f, periods = frequency(v, fs)
    return dict(vmin=float(v.min()), vmax=float(v.max()), vpp=float(v.max() - v.min()), mean=float(v.mean()),
                rms=float(np.sqrt(np.mean(v * v))), ac_rms=float(v.std()), frequency_hz=f, periods=periods)


def preview(t, v, points=500):
    """min/max envelope of ≤ points pairs: [(t, min, max), …]."""
    n = len(v)
    if n <= points:
        return [[round(float(a), 12), round(float(b), 6), round(float(b), 6)] for a, b in zip(t, v)]
    k = int(np.ceil(n / points))
    m = n // k * k
    vv = v[:m].reshape(-1, k)
    tt = t[:m:k]
    return [[round(float(a), 12), round(float(lo), 6), round(float(hi), 6)]
            for a, lo, hi in zip(tt, vv.min(1), vv.max(1))]


def data_path(name, ext):
    d = os.path.join(DATA_DIR, datetime.date.today().isoformat())
    os.makedirs(d, exist_ok=True)
    return os.path.join(d, '%s_%s%s' % (name, datetime.datetime.now().strftime('%H%M%S_%f'), ext))


def save_npz(arrays, meta, name='trace'):
    path = data_path(name, '.npz')
    np.savez_compressed(path, meta_json=json.dumps(meta, ensure_ascii=False), **arrays)
    return path


# ---------------- analysis of recordings on the PC (24 LATER item 1): edges, delay, spectrum, report ----------------
def latest_trace_file():
    """The newest trace_*.npz in DATA_DIR or None."""
    best = None
    for root, _, files in os.walk(DATA_DIR):
        for f in files:
            if f.startswith('trace_') and f.endswith('.npz'):
                p = os.path.join(root, f)
                if best is None or os.path.getmtime(p) > os.path.getmtime(best):
                    best = p
    return best


def load_trace(path):
    """→ (t, {'CH1': volts, …}, meta)."""
    z = np.load(path, allow_pickle=False)
    meta = json.loads(str(z['meta_json']))
    chans = {k[:-6]: z[k].astype(np.float64) for k in z.files if k.endswith('_volts')}
    return z['t'].astype(np.float64), chans, meta


def levels(v):
    """Pulse top/base from the histogram (mode of the upper and lower parts); for a sine and the like — max/min."""
    lo, hi = float(v.min()), float(v.max())
    if hi - lo <= 0:
        return lo, hi, 'flat'
    hist, edges = np.histogram(v, bins=100, range=(lo, hi))
    centers = (edges[:-1] + edges[1:]) / 2
    low, high = hist[:40], hist[60:]
    # "two-level" signal: ≥ 20 % of all samples near the extremes
    if low.sum() + high.sum() >= 0.2 * len(v) and low.max() > 3 * hist[40:60].mean() and high.max() > 3 * hist[40:60].mean():
        return float(centers[np.argmax(low)]), float(centers[60 + np.argmax(high)]), 'histogram'
    return lo, hi, 'min/max'


def edges(v, fs, base, top):
    """10–90 % rise/fall times (medians, s) and the number of edges."""
    a = top - base
    if a <= 0:
        return None, None, 0, 0
    lo, hi = base + 0.1 * a, base + 0.9 * a
    lab = np.where(v <= lo, 0, np.where(v >= hi, 2, 1))
    idx = np.flatnonzero(lab != 1)
    if len(idx) < 2:
        return None, None, 0, 0
    l = lab[idx]
    ch = np.flatnonzero(l[1:] != l[:-1]) + 1
    dt = (idx[ch] - idx[ch - 1]) / fs
    rising, falling = dt[l[ch] == 2], dt[l[ch] == 0]
    med = lambda x: float(np.median(x)) if len(x) else None
    return med(rising), med(falling), int(len(rising)), int(len(falling))


def measure(t, v, fs):
    """Parameters of one channel: levels, edges, duty cycle, overshoots, frequency."""
    base, top, how = levels(v)
    s = stats(v, fs)
    rise, fall, n_r, n_f = edges(v, fs, base, top)
    a = top - base
    mid = (top + base) / 2
    above = v > mid
    up = np.flatnonzero(~above[:-1] & above[1:])
    duty = None
    if len(up) >= 2:
        seg = above[up[0]:up[-1]]
        duty = float(seg.mean() * 100)
    return dict(base_v=base, top_v=top, amplitude_v=a, levels_by=how,
                overshoot_pct=float((v.max() - top) / a * 100) if a > 0 else None,
                undershoot_pct=float((base - v.min()) / a * 100) if a > 0 else None,
                rise_time_s=rise, fall_time_s=fall, rising_edges=n_r, falling_edges=n_f, duty_pct=duty,
                frequency_hz=s['frequency_hz'], periods=s['periods'], vpp=s['vpp'], mean=s['mean'], ac_rms=s['ac_rms'])


def delay(v1, v2, fs, f0):
    """Delay of CH2 relative to CH1 by the phase of the fundamental f0 (DFT over an integer number of periods): (s, degrees); + — CH2 lags."""
    if not f0:
        return None, None
    n = len(v1)
    periods = int(n * f0 / fs)
    if periods < 1:
        return None, None
    m = int(round(periods * fs / f0))
    k = np.arange(m)
    e = np.exp(-2j * np.pi * f0 * k / fs)
    p1 = np.angle(np.sum((v1[:m] - v1[:m].mean()) * e))
    p2 = np.angle(np.sum((v2[:m] - v2[:m].mean()) * e))
    d = (p1 - p2 + np.pi) % (2 * np.pi) - np.pi
    return float(d / (2 * np.pi * f0)), float(np.degrees(d))


def fft(v, fs, max_peaks=10, harmonics=10):
    """Spectrum with a Hann window: amplitudes (V, peak), dBV (rms), fundamental, harmonics, THD, noise floor, SNR/SINAD."""
    n = len(v)
    w = np.hanning(n)
    x = np.fft.rfft((v - v.mean()) * w)
    amp = 2 * np.abs(x) / w.sum()
    f = np.fft.rfftfreq(n, 1 / fs)
    dbv = 20 * np.log10(np.maximum(amp / np.sqrt(2), 1e-12))
    if len(amp) < 8:
        return dict(f=f, amp=amp, dbv=dbv, error='too few samples')
    k0 = int(np.argmax(amp[2:])) + 2
    # refine the frequency with a parabola on the logarithm
    if 1 <= k0 < len(amp) - 1:
        a, b, c = np.log(amp[k0 - 1:k0 + 2] + 1e-30)
        d = 0.5 * (a - c) / (a - 2 * b + c) if (a - 2 * b + c) != 0 else 0
    else:
        d = 0
    df = fs / n
    f0 = (k0 + d) * df
    band = lambda k: slice(max(k - 3, 0), min(k + 4, len(amp)))
    a1 = float(amp[band(k0)].max())
    harm = []
    used = np.zeros(len(amp), bool)
    used[:3] = True
    used[band(k0)] = True
    for h in range(2, harmonics + 1):
        kh = int(round(h * f0 / df))
        if kh >= len(amp) - 3:
            break
        sl = band(kh)
        ah = float(amp[sl].max())
        used[sl] = True
        harm.append(dict(n=h, freq_hz=float(h * f0), amplitude_v=ah, dbc=float(20 * np.log10(max(ah, 1e-15) / a1))))
    thd = float(np.sqrt(sum(h_['amplitude_v'] ** 2 for h_ in harm)) / a1 * 100) if harm else None
    p_sig = a1 ** 2
    p_harm = sum(h_['amplitude_v'] ** 2 for h_ in harm)
    p_noise = float(np.sum(amp[~used] ** 2)) / 1.5            # Hann: noise is spread with ENBW = 1.5 bins, the tone is not
    floor = float(np.median(dbv[3:]))
    # peaks: local maxima ≥ 10 dB above the floor, no closer than 5 bins
    cand = np.flatnonzero((amp[1:-1] > amp[:-2]) & (amp[1:-1] >= amp[2:])) + 1
    cand = cand[dbv[cand] > floor + 10]
    cand = cand[np.argsort(-amp[cand])]
    peaks = []
    for k in cand:
        if all(abs(k - q) > 5 for q in peaks):
            peaks.append(int(k))
        if len(peaks) >= max_peaks:
            break
    return dict(f=f, amp=amp, dbv=dbv, resolution_hz=df, fundamental_hz=float(f0), fundamental_v=a1,
                fundamental_dbv=float(20 * np.log10(a1 / np.sqrt(2))), harmonics=harm, thd_pct=thd,
                noise_floor_dbv_per_bin=floor,
                snr_db=float(10 * np.log10(p_sig / p_noise)) if p_noise > 0 else None,
                sinad_db=float(10 * np.log10(p_sig / (p_noise + p_harm))) if p_noise + p_harm > 0 else None,
                peaks=[dict(freq_hz=float(f[k]), amplitude_v=float(amp[k]), dbv=float(dbv[k])) for k in peaks])


# ---------------- built-in device modes: spectrum and frequency response (13 §2.3–2.4, §3) ----------------
def spectrum_device(sp, max_peaks=10):
    """dBmV by the device formula FUN_40061f10: 20·log10((|X|/N)·6.916/G·Vdiv/1000·80/G); cross-checked against its peak."""
    n, mag, g, vdiv, fs = sp['n'], sp['mag'], sp['g'], sp['vdiv'], sp['fs']
    k = np.arange(len(mag))
    f = k * fs / n
    lin = (mag / n) * 6.916 / max(g, 1) * vdiv / 1000.0 * 80 / max(g, 1)
    dbmv = 20 * np.log10(np.maximum(lin, 1e-12))
    lo, hi = max(sp['start_hz'], 0), sp['stop_hz'] if sp['stop_hz'] > 0 else fs / 2
    sel = (k >= 2) & (k <= len(mag) - 3) & (f >= lo) & (f <= hi)
    out = dict(n_fft=n, sample_rate_hz=fs, resolution_hz=fs / n, valid=bool(sp['valid']), paused=bool(sp['paused']),
               start_hz=sp['start_hz'], stop_hz=sp['stop_hz'], center_hz=sp['center_hz'], span_hz=sp['span_hz'],
               ref_level_dbmv=sp['ref_dbmv'], db_per_div=sp['db_per_div'],
               device_peak=dict(freq_hz=sp['peak_hz'], dbmv=sp['peak_dbmv']), f=f, dbmv=dbmv)
    if sel.any():
        idx = np.flatnonzero(sel)
        kp = idx[np.argmax(dbmv[idx])]
        out['formula_check'] = dict(our_peak_hz=float(f[kp]), our_peak_dbmv=float(dbmv[kp]),
                                    diff_db=float(dbmv[kp] - sp['peak_dbmv']))
        floor = float(np.median(dbmv[idx]))
        cand = idx[1:-1][(dbmv[idx][1:-1] > dbmv[idx][:-2]) & (dbmv[idx][1:-1] >= dbmv[idx][2:])]
        cand = cand[dbmv[cand] > floor + 10]
        cand = cand[np.argsort(-dbmv[cand])]
        peaks = []
        for c in cand:
            if all(abs(int(c) - q) > 5 for q in peaks):
                peaks.append(int(c))
            if len(peaks) >= max_peaks:
                break
        out['noise_floor_dbmv'] = floor
        out['peaks'] = [dict(freq_hz=float(f[c]), dbmv=float(dbmv[c])) for c in peaks]
    out['caveats'] = ['The device analyzer computes CH1 only; in this mode it sets the timebase itself.',
                      'dBmV — by the firmware formula with empirical constants 6.916 and 80 (13 §2.4, ❓): compare with formula_check.',
                      'If valid = false — the last computation was interrupted by a screen touch, repeat.']
    return out


def fra_summary(fr, max_points=60):
    """Frequency response summary: maximum gain, −3 dB bandwidth from the maximum, a table of ≤ max_points points."""
    f, g, ph = fr['freq_hz'], fr['gain_db'], fr['phase_deg']
    i_max = int(np.argmax(g))
    ref = float(g[i_max])
    below = g < ref - 3
    lo = hi = None
    left = np.flatnonzero(below[:i_max])
    right = np.flatnonzero(below[i_max:])
    if len(left):
        lo = float(f[left[-1]])
    if len(right):
        hi = float(f[i_max + right[0]])
    step = max(1, int(np.ceil(len(f) / max_points)))
    return dict(points=len(f), start_hz=fr['start_hz'], stop_hz=fr['stop_hz'], excitation_mv=fr['ampl_mv'],
                offset_mv=fr['offset_mv'], valid=bool(fr['valid']), single=bool(fr['single']),
                max_gain_db=ref, at_hz=float(f[i_max]), minus3db_low_hz=lo, minus3db_high_hz=hi,
                table_f_gaindb_phase=[[round(float(a), 3), round(float(b), 3), round(float(c), 1)]
                                      for a, b, c in zip(f[::step], g[::step], ph[::step])],
                caveats=['Gain = Vpp CH2 / Vpp CH1 from the device measurements; phase — from mid-level crossings, + — CH2 lags (13 §3.3).',
                         'Point frequencies are reconstructed as a log step start…stop (this is how the device builds them).',
                         'valid = false — the sweep was interrupted by a touch; points after the interruption are invalid.'])


def report(path, title='DPOS350P'):
    """PNG + HTML for a recording: waveforms, spectrum of CH1 (or the first channel), measurement tables."""
    import base64
    import html
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt

    t, ch, meta = load_trace(path)
    fs = meta['sample_rate_hz']
    meas = {c: measure(t, v, fs) for c, v in ch.items()}
    first = 'CH1' if 'CH1' in ch else (next(iter(ch)) if ch else None)
    sp = fft(ch[first], fs) if first else None
    colors = {'CH1': '#c9a800', 'CH2': '#1f8fd0'}
    fig, axes = plt.subplots(2, 1, figsize=(11, 7.5))
    span = t[-1] - t[0] if len(t) else 1
    unit, mul = (('ms', 1e3) if span >= 2e-3 else ('µs', 1e6) if span >= 2e-6 else ('ns', 1e9))
    for c, v in ch.items():
        axes[0].plot(t * mul, v, lw=0.7, color=colors.get(c), label=c)
    axes[0].set_xlabel('time, %s (t = 0 — %s)' % (unit, 'trigger point' if meta.get('t_zero') == 'trigger'
                                                    else 'start of the recording window'))
    axes[0].set_ylabel('V')
    axes[0].grid(alpha=0.3)
    axes[0].legend(loc='upper right')
    if sp:
        axes[1].plot(sp['f'][1:], sp['dbv'][1:], lw=0.6, color=colors.get(first))
        axes[1].set_xscale('log')
        axes[1].set_xlabel('frequency, Hz')
        axes[1].set_ylabel('dBV (%s)' % first)
        axes[1].grid(alpha=0.3, which='both')
    fig.suptitle('%s — %s' % (title, os.path.basename(path)))
    fig.tight_layout()
    png = data_path('report', '.png')
    fig.savefig(png, dpi=110)
    plt.close(fig)

    def table(d):
        rows = ''.join('<tr><td>%s</td><td>%s</td></tr>' % (html.escape(str(k)), html.escape(
            '%.6g' % v if isinstance(v, float) else str(v))) for k, v in d.items() if not isinstance(v, (list, dict)))
        return '<table>%s</table>' % rows
    parts = ['<h2>%s</h2>' % html.escape(c) + table(m) for c, m in meas.items()]
    if sp:
        spd = {k: v for k, v in sp.items() if k not in ('f', 'amp', 'dbv')}
        parts.append('<h2>Spectrum %s</h2>' % first + table(spd) + '<p>Harmonics: ' + ', '.join(
            '%d: %.1f dBc' % (h['n'], h['dbc']) for h in sp['harmonics']) + '</p>')
    meta_rows = table({k: v for k, v in meta.items() if not isinstance(v, dict)})
    b64 = base64.b64encode(open(png, 'rb').read()).decode()
    doc = ('<!doctype html><meta charset="utf-8"><title>%s</title><style>body{font:14px sans-serif;max-width:1100px;margin:20px auto}'
           'table{border-collapse:collapse}td{border:1px solid #ccc;padding:2px 8px}</style><h1>%s</h1>'
           '<p>Recording: %s</p>%s<img src="data:image/png;base64,%s" style="width:100%%">%s'
           % (html.escape(title), html.escape(title), html.escape(path), meta_rows, b64, ''.join(parts)))
    htm = data_path('report', '.html')
    open(htm, 'w').write(doc)
    return dict(png=png, html=htm, source=path, channels=meas,
                spectrum=({k: v for k, v in sp.items() if k not in ('f', 'amp', 'dbv')} if sp else None))
