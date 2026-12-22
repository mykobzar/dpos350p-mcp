"""Records on the PC (docs/41 §5a, §5b): NAME.npy (codes) + NAME.json (record description, calibration, gaps) → record chunk,
volts, CSV/WAV/sigrok export, spectrum. The file is self-contained: the device is not needed for conversion.

Understands three kinds of .json: dpos2.stream (Wi-Fi: 'descriptions', 'gaps' with index), dpos2.usbrec (USB: 'description') and
its own (the same usbrec + 'calibration', 'caps', 'status').

Volts — `dpos2.calfile.volts` from the device's C3 calibration file (NAME.cal next to it, read with GET_CAL at record time; docs/54) and
the input settings at record time ('settings' — SETTINGS_GET: vdiv_idx, probe, duty per channel). The probe is set by the user
(the device cannot see it). No calibration or settings — values stay as codes, the reason is in the reply.
Record channels: the 'channels' description (numbers 1/2) or by the settings channel mode; two channels — 'layout': 'interleaved'
(+ 'nch'), samples alternate one by one.
"""
import io
import json
import os
import struct
import wave
import zipfile

import numpy as np

from .modes import deep_stat_warnings


class RecordError(ValueError):
    pass


class Record:
    def __init__(self, base):
        self.base = base
        if not os.path.exists(base + '.npy'):
            raise RecordError('no file %s.npy' % base)
        self.a = np.load(base + '.npy', mmap_mode='r')
        self.meta = json.load(open(base + '.json')) if os.path.exists(base + '.json') else {}
        m = self.meta
        self.desc = m.get('description') or {}
        if not self.desc:
            for d in m.get('descriptions') or []:
                self.desc = d.get('desc') or d
                break
        self.cal_info = m.get('calibration') if isinstance(m.get('calibration'), dict) else None
        self.cal = None
        f = (self.cal_info or {}).get('file')
        if f:
            from .. import calfile
            p = f if os.path.isabs(f) else os.path.join(os.path.dirname(base), f)
            try:
                self.cal = calfile.CalFile.from_bytes(open(p, 'rb').read())
            except (OSError, ValueError) as e:
                self.cal_error = str(e)
        self.settings = m.get('settings') if isinstance(m.get('settings'), dict) else None
        self.fs = float(self.desc.get('sample_rate') or 0) or None
        self.fs_source = 'description' if self.fs else None
        if not self.fs and self.desc.get('source') not in ('pattern',):      # not in the description: record settings / GET_STATUS
            st = m.get('status_before') or {}
            se = m.get('settings') if isinstance(m.get('settings'), dict) else {}
            if se.get('rate_ksps'):
                self.fs, self.fs_source = float(se['rate_ksps']) * 1000, 'settings.rate_ksps (at record time)'
            elif st.get('sample_rate'):
                self.fs, self.fs_source = float(st['sample_rate']), 'GET_STATUS (at record time)'
        self._rec_rate(m)
        self.rate_caveats += deep_stat_warnings(m.get('deep_stat'))   # T-069: suspect frames, FIFO, P2 record losses
        self.bits = int(self.desc.get('bits') or m.get('bits') or (32 if self.a.dtype.itemsize == 4 else 8))
        lay = self.desc.get('layout') or 'single'
        self.nch = int(self.desc.get('nch') or (2 if lay == 'interleaved' else 1))
        phys = self.desc.get('channels')
        if not (isinstance(phys, list) and phys and all(isinstance(c, int) for c in phys)):
            mode = (self.settings or {}).get('chmode', 0)
            phys = [2] if mode == 2 and self.nch == 1 else [1, 2][:self.nch]
        self.phys = [c - 1 for c in phys[:self.nch]]                 # 0 = CH1
        self.ch_names = ['CH%d' % (c + 1) for c in self.phys]
        self.gaps = []
        for g in m.get('gaps') or []:
            if 'index' in g:
                self.gaps.append((int(g['index']), int(g['n_samples']), g.get('cause')))
            elif 'first' in g and g.get('length'):
                self.gaps.append((int(g['first']), int(g['length']), 'device'))

    STREAM_RATE_95 = 118_750_000                     # "sample_rate" of the rec/csi stream in the core: 95 MHz clock (stream.c, FRAMES_SRC)

    def _rec_rate(self, m):
        """A P2 record stores the rate and settings_seq at DEEP_START (desc.rec, DEEP_STAT [16], [17]; SEC-T-033 R3):
        the time axis follows the record, not the current rate; a mismatch with the settings in .json is a warning."""
        self.rate_caveats = []
        rec = self.desc.get('rec') if isinstance(self.desc.get('rec'), dict) else {}
        r = rec.get('rate_ksps') or (m.get('deep_stat') or {}).get('rate_ksps')
        self.rec_rate_ksps = int(r) if r else None
        if not self.rec_rate_ksps:
            return
        if self.fs and self.fs_source == 'description' and abs(self.fs - self.STREAM_RATE_95) < 1 \
                and self.rec_rate_ksps != 950_000:
            self.fs = self.fs * self.rec_rate_ksps / 950_000
            self.fs_source = 'description × rec.rate_ksps/950000'
            self.rate_caveats.append('the stream description gives the rate for a 95 MHz clock, the record was made at %d kS/s: the time '
                                     'axis is recomputed from the record' % self.rec_rate_ksps)
        cur = (self.settings or {}).get('rate_ksps')
        if cur and int(cur) != self.rec_rate_ksps:
            self.rate_caveats.append('the P2 record was made at %d kS/s, the saved settings have %d (the rate was changed after '
                                     'DEEP_START): time axis and calibration follow the record' % (self.rec_rate_ksps, int(cur)))
        seq, cseq = rec.get('settings_seq'), (self.settings or {}).get('settings_seq')
        if seq is not None and cseq is not None and int(seq) != int(cseq):
            self.rate_caveats.append('settings changed after the record started (settings_seq %d → %d): V/div and offset in '
                                     '.json may not match the record' % (int(seq), int(cseq)))

    @property
    def n(self):
        """Samples per channel."""
        return len(self.a) // self.nch

    def rng(self, start=None, stop=None, t0=None, t1=None):
        if t0 is not None or t1 is not None:
            if not self.fs:
                raise RecordError('the record description has no sample rate: give the range in samples via start/stop')
            start = int(round((t0 or 0) * self.fs))
            stop = int(round(t1 * self.fs)) if t1 is not None else self.n
        start = max(0, int(start or 0))
        stop = self.n if stop is None else min(self.n, int(stop))
        if stop <= start:
            raise RecordError('empty range: the record has %d samples per channel' % self.n)
        return start, stop

    def codes(self, ch, start, stop):
        """Codes of channel ch (0…nch−1) in [start, stop) — an array (reads from disk)."""
        if not 0 <= ch < self.nch:
            raise RecordError('channel %d does not exist (the record has %d)' % (ch + 1, self.nch))
        if self.nch == 1:
            return np.asarray(self.a[start:stop])
        return np.asarray(self.a[start * self.nch + ch:stop * self.nch:self.nch])

    def volt_args(self, ch):
        """→ (calfile.volts arguments, None) or (None, reason)."""
        if self.bits > 16:
            return None, 'samples are a test counter (bits %d), not a voltage' % self.bits
        if self.desc.get('source') in ('pattern', 'synth'):
            return None, 'source %s — device numbers, not the input voltage' % self.desc['source']
        if self.cal is None:
            why = (self.cal_info or {}).get('error') or getattr(self, 'cal_error', None) or 'the record has no calibration file'
            return None, 'no calibration (%s): scale unknown' % why
        if not self.settings:
            return None, 'the record has no input settings (SETTINGS_GET): V/div and probe unknown'
        chs = self.settings.get('channels') or []
        k = self.phys[ch]
        if k >= len(chs):
            return None, 'no settings for channel %s' % self.ch_names[ch]
        c = chs[k]
        if not c.get('probe'):
            return None, 'probe of channel %s not set (1X/10X/100X is set by the user)' % self.ch_names[ch]
        return dict(channel=k, vdiv_idx=c.get('vdiv_idx'), pwm=c.get('duty'), probe=c['probe'],
                    rate_hz=int(self.rec_rate_ksps or self.settings.get('rate_ksps', 0)) * 1000 or None), None

    def values(self, ch, start, stop, units):
        """→ (float array or codes, units ('V'|'code'), caveats)."""
        x = self.codes(ch, start, stop)
        cav = list(self.rate_caveats)
        if units == 'codes':
            return x, 'code', cav
        kw, why = self.volt_args(ch)
        if kw is None:
            if units == 'volts':
                raise RecordError('cannot compute volts: %s' % why)
            cav.append('values are codes without conversion: %s' % why)
            return x, 'code', cav
        from .. import calfile
        q = 1 << (8 - self.bits) if self.bits < 8 else 1
        if q > 1:
            cav.append('B = %d: codes are quantised, step %d 8-bit codes' % (self.bits, q))
        try:
            v = calfile.volts(x.astype(np.float64) * q, self.cal, **kw)
        except calfile.CalError as e:
            if units == 'volts':
                raise RecordError('cannot compute volts: %s' % e) from None
            cav.append('values are codes without conversion: %s' % e)
            return x, 'code', cav
        cav.append('volts at the input of a %dX probe per calibration %08x; per-lane ADC nonlinearity not accounted for' %
                   (kw['probe'], self.cal.crc or 0))
        return v, 'V', cav

    def holes(self, start, stop):
        return [dict(index=g[0], n_samples=g[1], cause=g[2]) for g in self.gaps if g[0] < stop and g[0] + g[1] > start]


def resolve(path, data_dir=None):
    p = os.path.expanduser(path)
    if not os.path.isabs(p) and not os.path.exists(p + '.npy') and not os.path.exists(p) and data_dir:
        p = os.path.join(data_dir, p)
    for ext in ('.npy', '.json', '.dps2'):
        if p.endswith(ext):
            p = p[:-len(ext)]
    return Record(p)


def view(rec, start=None, stop=None, t0=None, t1=None, points=200, units='auto', max_points=2000):
    """Record chunk: min/max up to points points per channel, statistics, gaps."""
    s, e = rec.rng(start, stop, t0, t1)
    points = max(1, min(int(points), max_points))
    k = e - s
    step = max(1, -(-k // points))
    idx = np.arange(0, k, step)
    out = dict(file=rec.base + '.npy', n_samples=rec.n, start=s, stop=e, step=step, points=len(idx),
               sample_rate=rec.fs, t_start=s / rec.fs if rec.fs else None, dt_point=step / rec.fs if rec.fs else None,
               bits=rec.bits, channels={})
    cav = []
    for ch in range(rec.nch):
        v, u, c = rec.values(ch, s, e, units)
        cav += c
        mn = np.minimum.reduceat(v, idx)
        mx = np.maximum.reduceat(v, idx)
        r = (lambda a: [round(float(t), 6) for t in a]) if u == 'V' else (lambda a: [int(t) for t in a])
        out['channels'][rec.ch_names[ch]] = dict(units=u, min=r(mn), max=r(mx), stats=dict(
            min=float(v.min()), max=float(v.max()), mean=round(float(v.mean()), 6), std=round(float(v.std()), 6)))
    h = rec.holes(s, e)
    if h:
        cav.append('%d gaps in the range (zeros in place of lost blocks)' % len(h))
    if k > 50_000_000:
        cav.append('the range is large (%d samples): narrow it' % k)
    out['gaps'] = h[:50]
    out['caveats'] = sorted(set(cav))
    return out


MAX_EXPORT = 20_000_000


def export(rec, fmt, out_path, start=None, stop=None, t0=None, t1=None, units='auto'):
    """CSV (time, channels), WAV (16-bit PCM, rate = sample rate; codes or volts, scale in the reply) or sigrok
    (.sr, srzip v2: analog float32 channels, opens in PulseView). → summary."""
    s, e = rec.rng(start, stop, t0, t1)
    if e - s > MAX_EXPORT:
        raise RecordError('chunk of %d samples exceeds the export limit %d: narrow the range' % (e - s, MAX_EXPORT))
    cols, cav, us = [], [], []
    for ch in range(rec.nch):
        v, u, c = rec.values(ch, s, e, units)
        cols.append(v)
        us.append(u)
        cav += c
    res = dict(path=out_path, format=fmt, start=s, stop=e, n_samples=e - s, channels=rec.ch_names, units=us,
               sample_rate=rec.fs)
    if fmt == 'csv':
        with open(out_path, 'w') as f:
            hdr = (['t_s'] if rec.fs else ['index']) + ['%s_%s' % (n, u) for n, u in zip(rec.ch_names, us)]
            f.write(','.join(hdr) + '\n')
            idx = np.arange(s, e)
            t = idx / rec.fs if rec.fs else idx
            data = np.column_stack([t] + [np.asarray(c, np.float64) for c in cols])
            np.savetxt(f, data, delimiter=',', fmt=['%.12g'] + ['%.6g' if u == 'V' else '%d' for u in us])
    elif fmt == 'wav':
        fs = int(round(rec.fs)) if rec.fs else 1
        if not rec.fs:
            cav.append('sample rate unknown: 1 Hz written to the WAV')
        if fs > 0xFFFFFFFF:
            raise RecordError('rate %d does not fit into WAV' % fs)
        pcm, scales = [], []
        for c, u in zip(cols, us):
            c = np.asarray(c, np.float64)
            if u == 'code':
                mid = 1 << (min(rec.bits, 16) - 1)
                k = 32767.0 / mid
                pcm.append(np.clip((c - mid) * k, -32768, 32767).astype('<i2'))
                scales.append(dict(full_scale='code %d = 0, ±%d codes = ±1' % (mid, mid)))
            else:
                m = float(np.max(np.abs(c))) or 1.0
                pcm.append(np.clip(c / m * 32767, -32768, 32767).astype('<i2'))
                scales.append(dict(full_scale_V=m))
        with wave.open(out_path, 'wb') as w:
            w.setnchannels(len(pcm))
            w.setsampwidth(2)
            w.setframerate(fs)
            w.writeframes(np.column_stack(pcm).astype('<i2').tobytes())
        res['scale'] = scales
    elif fmt == 'sigrok':
        if not rec.fs:
            raise RecordError('sigrok needs the sample rate: it is neither in the record description nor in the record settings/GET_STATUS')
        if not rec.fs_source.startswith('description'):
            cav.append('sample rate taken from %s — it is not in the record description' % rec.fs_source)
        meta = '[global]\nsigrok version=0.5.2\n\n[device 1]\nsamplerate=%d\ntotal analog=%d\n' % (
            int(round(rec.fs)), len(cols))
        meta += ''.join('analog%d=%s\n' % (i + 1, n) for i, n in enumerate(rec.ch_names))
        with zipfile.ZipFile(out_path, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('version', '2')
            z.writestr('metadata', meta)
            for i, c in enumerate(cols):
                z.writestr('analog-1-%d-1' % (i + 1), np.asarray(c, '<f4').tobytes())
        if 'code' in us:
            cav.append('sigrok: values are codes (volts unavailable), PulseView will show them as numbers')
    else:
        raise RecordError('format: csv, wav or sigrok')
    res['bytes'] = os.path.getsize(out_path)
    h = rec.holes(s, e)
    if h:
        cav.append('%d gaps in the chunk (zeros in place of losses)' % len(h))
    res['caveats'] = sorted(set(cav))
    return res


MAX_FFT = 1 << 22


def spectrum(rec, ch=0, start=None, stop=None, t0=None, t1=None, units='auto', max_peaks=10, out_npz=None):
    """Spectrum of a chunk (Hann window, dposlib.analysis.fft): fundamental, harmonics, SNR/SINAD/ENOB, peaks; full spectrum — in .npz."""
    from dposlib import analysis
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    if e - s > MAX_FFT:
        e = s + MAX_FFT
        cav.append('chunk cut to %d samples' % MAX_FFT)
    if e - s < 64:
        raise RecordError('the spectrum needs ≥ 64 samples')
    v, u, c = rec.values(ch, s, e, units)
    cav += c
    fs = rec.fs or 1.0
    if not rec.fs:
        cav.append('sample rate unknown: frequencies as fractions of the sample rate (fs = 1)')
    r = analysis.fft(np.asarray(v, np.float64), fs, max_peaks=max_peaks)
    if 'error' in r:
        raise RecordError(r['error'])
    enob = (r['sinad_db'] - 1.76) / 6.02 if r.get('sinad_db') is not None else None
    if out_npz:
        np.savez_compressed(out_npz, f=r['f'], amp=r['amp'], dbv=r['dbv'])
    unit = 'V' if u == 'V' else 'code'
    out = {k: r[k] for k in ('resolution_hz', 'fundamental_hz', 'harmonics', 'thd_pct', 'snr_db', 'sinad_db', 'peaks')}
    out.update(channel=rec.ch_names[ch], start=s, stop=e, units=unit, sample_rate=rec.fs,
               fundamental_amplitude=r['fundamental_v'], noise_floor_db_per_bin=r['noise_floor_dbv_per_bin'],
               enob=round(enob, 3) if enob is not None else None, spectrum_npz=out_npz)
    if unit == 'code':
        cav.append('amplitudes and dB are in codes (the *_v fields and dBV of the function are codes, not volts)')
    if rec.holes(s, e):
        cav.append('the chunk has gaps (zeros) — the spectrum is distorted')
    out['caveats'] = sorted(set(cav))
    return out
