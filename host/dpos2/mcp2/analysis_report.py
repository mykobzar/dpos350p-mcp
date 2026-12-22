"""Report on a record chunk (parity with the old MCP's dpos_report, docs/60): PNG (min/max envelope of the channels + spectrum of the first
channel) and HTML with measurements, spectrum, record description and caveats. Files go next to the record."""
import base64
import html
import os

import numpy as np

from . import analysis_measure as AM

MAX_SPEC = 4_000_000


def envelope(v, points=2000):
    """Min/max over ≤ points windows → (window-centre indices, min, max)."""
    n = len(v)
    if n <= points:
        i = np.arange(n)
        return i, v, v
    w = n // points
    x = np.asarray(v[:w * points], np.float64).reshape(points, w)
    return np.arange(points) * w + w // 2, x.min(1), x.max(1)


def report(chans, fs, out_base, title='DPOS350P', units='code', meta=None, caveats=()):
    """chans — {name: values}; → dict(png, html, measurements, spectrum)."""
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from dposlib import analysis

    meas = {c: AM.measure(v, fs) for c, v in chans.items()}
    first = next(iter(chans))
    sv = np.asarray(chans[first][:MAX_SPEC], np.float64)
    sp = analysis.fft(sv, fs or 1.0) if len(sv) >= 64 else None
    colors = {'CH1': '#c9a800', 'CH2': '#1f8fd0'}
    fig, ax = plt.subplots(2, 1, figsize=(11, 7.5))
    k = fs or 1.0
    for c, v in chans.items():
        i, lo, hi = envelope(v)
        t = i / k
        ax[0].fill_between(t, lo, hi, color=colors.get(c), alpha=0.5, lw=0)
        ax[0].plot(t, (lo + hi) / 2, lw=0.5, color=colors.get(c), label=c)
    ax[0].set_xlabel('time, s' if fs else 'samples')
    ax[0].set_ylabel('V' if units == 'V' else 'codes')
    ax[0].grid(alpha=0.3)
    ax[0].legend(loc='upper right')
    if sp and 'error' not in sp:
        ax[1].plot(sp['f'][1:], sp['dbv'][1:], lw=0.6, color=colors.get(first))
        ax[1].set_xscale('log')
        ax[1].set_xlabel('frequency, Hz' if fs else 'fraction of sample rate')
        ax[1].set_ylabel(('dBV' if units == 'V' else 'dB code') + ' (%s)' % first)
        ax[1].grid(alpha=0.3, which='both')
    fig.suptitle('%s — %s' % (title, os.path.basename(out_base)))
    fig.tight_layout()
    png = out_base + '.png'
    fig.savefig(png, dpi=110)
    plt.close(fig)

    def table(d):
        rows = []
        for key, v in d.items():
            if isinstance(v, dict):
                v = ', '.join('%s %.6g' % (a, b) if isinstance(b, float) else '%s %s' % (a, b) for a, b in v.items())
            elif isinstance(v, list):
                continue
            rows.append('<tr><td>%s</td><td>%s</td></tr>' % (html.escape(str(key)), html.escape(
                '%.6g' % v if isinstance(v, float) else str(v))))
        return '<table>%s</table>' % ''.join(rows)

    spd = {k_: v for k_, v in sp.items() if k_ not in ('f', 'amp', 'dbv')} if sp else None
    parts = ['<h2>%s</h2>' % html.escape(c) + table(m) for c, m in meas.items()]
    if spd and 'error' not in spd:
        parts.append('<h2>Spectrum %s</h2>' % first + table({k_: v for k_, v in spd.items() if k_ != 'harmonics'}) +
                     '<p>Harmonics: ' + ', '.join('%d: %.1f dBc' % (h['n'], h['dbc']) for h in spd['harmonics']) + '</p>')
    if caveats:
        parts.append('<h2>Caveats</h2><ul>%s</ul>' % ''.join('<li>%s</li>' % html.escape(c) for c in caveats))
    b64 = base64.b64encode(open(png, 'rb').read()).decode()
    doc = ('<!doctype html><meta charset="utf-8"><title>%s</title><style>body{font:14px sans-serif;max-width:1100px;'
           'margin:20px auto}table{border-collapse:collapse}td{border:1px solid #ccc;padding:2px 8px}</style>'
           '<h1>%s</h1><p>Record: %s; sample rate: %s; units: %s</p>%s<img src="data:image/png;base64,%s" '
           'style="width:100%%">%s' % (html.escape(title), html.escape(title), html.escape(out_base),
                                       ('%.6g Hz' % fs) if fs else 'unknown', html.escape(units),
                                       table(meta or {}), b64, ''.join(parts)))
    htm = out_base + '.html'
    with open(htm, 'w') as f:
        f.write(doc)
    return dict(png=png, html=htm, measurements=meas, spectrum=spd)
