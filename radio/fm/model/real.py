"""Receiver on real IQ recordings from PlutoSDR (read-only, files are not copied).
Recording: cs16 I,Q, scale ±2048, fs 1 MS/s, station at +250 kHz.
FPGA DDC emulation: shift -250 kHz, FIR, decimation ÷R (R=4 -> 250k, R=3 -> 333.3k), scale ×16 in int16.
Run: python -I real.py [R] [file ...]   writes results/real_R<R>.json
"""
import json
import os
import sys

import numpy as np
from scipy import signal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rx  # noqa: E402

DIR = os.environ.get('REC', 'recordings')
FILES = ['fm_088200', 'fm_093100', 'fm_101300']


def ddc_stream(path, R, f_shift=-250e3, fs=1e6, chunk=1 << 20):
    raw = np.memmap(path + '.cs16', dtype='<i2', mode='r')
    n = len(raw) // 2
    h = signal.firwin(32 * R + 1, 0.5 * fs / R, fs=fs, window=('kaiser', 8.0))
    zi = np.zeros(len(h) - 1, complex)
    ph = 0
    for i in range(0, n, chunk):
        seg = np.asarray(raw[2 * i:2 * min(i + chunk, n)], dtype=float).reshape(-1, 2)
        x = seg[:, 0] + 1j * seg[:, 1]
        k = np.arange(i, i + len(x))
        x = x * np.exp(2j * np.pi * f_shift / fs * k)
        y, zi = signal.lfilter(h, 1, x, zi=zi)
        y = y[(-i) % R::R] * 16                          # ±2048 -> ±32768
        yield np.stack([np.clip(np.round(y.real), -32768, 32767),
                        np.clip(np.round(y.imag), -32768, 32767)], 1).astype(np.int16), len(x) / fs


def run(name, R=4):
    meta = json.load(open(os.path.join(DIR, name + '.json')))
    fs = 1e6 / R
    r = rx.FmRx(fs=fs, f_tune=meta['f_signal_hz'])
    r.rdsd.log = []
    t = 0.0
    trace = []
    audio = []
    for iq, dt in ddc_stream(os.path.join(DIR, name), R):
        audio.append(r.process(iq))
        t += dt
        st = r.status()
        trace.append(dict(t=round(t, 2), ps=st['ps'], pi=st['pi'], sync=st['rds_sync'], stereo=st['stereo'],
                          cn=st['cn_m2m4_db'], foff=st['f_off_hz']))
    st = r.status()
    st['ct'] = None if st['ct'] is None else {k: str(v) for k, v in st['ct'].items()}
    nb = len(r.rdsd.log) / 26
    st['rds_blocks_expected'] = round(nb)
    st['rds_bler_eff'] = round(1 - (r.rds.n_blocks - r.rds.n_uncorr) / max(nb, 1), 3)
    st['t_ps_s'] = next((q['t'] for q in trace if q['ps']), None)
    st['t_stereo_s'] = next((q['t'] for q in trace if q['stereo']), None)
    st['station'] = name
    st['fs'] = fs
    a = np.concatenate(audio)
    st['audio_rms_dbfs'] = round(20 * np.log10(np.sqrt(np.mean(a[48000:] ** 2)) + 1e-12), 1)
    return st, a


if __name__ == '__main__':
    R = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    names = sys.argv[2:] or FILES
    out = []
    for nm in names:
        st, a = run(nm, R)
        out.append(st)
        print('==', nm, 'fs=%.1fk' % (st['fs'] / 1e3))
        for k, v in st.items():
            print('   %-18s %s' % (k, v))
    os.makedirs(os.path.join(HERE, 'results'), exist_ok=True)
    with open(os.path.join(HERE, 'results', 'real_R%d.json' % R), 'w') as f:
        json.dump(out, f, indent=1, default=str, ensure_ascii=False)
