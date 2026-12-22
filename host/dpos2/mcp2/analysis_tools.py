"""MCP tools for analysing records on the PC (parity with MCP10 for the functions an oscilloscope needs, docs/60): measurements,
trends over a long record, transfer function over two channels, protocol decoders, report. The device is not needed —
only the .npy + .json record. Registration: server.py calls register(tool, data_dir, RO)."""
import numpy as np

from . import analysis_decode as AD
from . import analysis_fra as AF
from . import analysis_measure as AM
from . import analysis_report as AR
from . import analysis_trend as AT
from . import records as R

PROTOCOLS = ('uart', 'i2c', 'spi', 'nec', 'pulses')


def _cut(rec, s, e, cav, limit):
    if e - s > limit:
        cav.append('chunk cut to %d samples (set start/stop)' % limit)
        return s, s + limit
    return s, e


def _fs(rec, cav):
    if not rec.fs:
        cav.append('sample rate unknown in the record description: times are in samples, frequencies as fractions of fs')
    return rec.fs


def _holes(rec, s, e, cav):
    if rec.holes(s, e):
        cav.append('the chunk has gaps (filled with zeros) — measurements next to them are wrong; list: scope_view')


def analyze(rec, channels=None, start=None, stop=None, t0=None, t1=None, units='auto'):
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    s, e = _cut(rec, s, e, cav, AM.MAX_N)
    fs = _fs(rec, cav)
    _holes(rec, s, e, cav)
    chs = [c - 1 for c in channels] if channels else list(range(rec.nch))
    out, vals, unit = {}, {}, None
    for c in chs:
        v, unit, cv = rec.values(c, s, e, units)
        cav += cv
        vals[c] = np.asarray(v, np.float64)
        r = AM.measure(vals[c], fs)
        r['units'] = unit
        out[rec.ch_names[c]] = r
        if r.get('rise_time') is not None and r['rise_time'] * (fs or 1) < 4:
            cav.append('%s: edge < 4 samples — rise time is limited by the sample rate' % rec.ch_names[c])
    if len(chs) == 2:
        a, b = chs
        f0 = out[rec.ch_names[a]].get('frequency') or out[rec.ch_names[b]].get('frequency')
        d, deg = AM.phase_delay(vals[a], vals[b], fs or 1.0, f0) if f0 else (None, None)
        out['%s_vs_%s' % (rec.ch_names[b], rec.ch_names[a])] = dict(
            phase_delay=d, phase_deg=deg, at=f0, edge_delay=AM.edge_delay(vals[a], vals[b], fs),
            sign='+ — the second one lags', time_unit='s' if fs else 'samples')
    return dict(file=rec.base + '.npy', start=s, stop=e, sample_rate=fs, channels=out, caveats=sorted(set(cav)))


def trend(rec, channel=1, windows=200, start=None, stop=None, t0=None, t1=None, units='auto', k_sigma=5.0):
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    fs = _fs(rec, cav)
    _holes(rec, s, e, cav)
    v, unit, cv = rec.values(channel - 1, s, e, units)
    cav += cv
    r = AT.trend(v, fs, windows, k_sigma)
    npz = '%s_trend_%d_%d.npz' % (rec.base, s, e)
    np.savez_compressed(npz, **{k: v for k, v in r.pop('arrays').items()})
    r.update(file=rec.base + '.npy', channel=rec.ch_names[channel - 1], start=s, stop=e, units=unit, arrays_npz=npz,
             t_offset=s / (fs or 1.0), caveats=sorted(set(cav)),
             note='t in the arrays — from the chunk start; frequency — NaN in windows shorter than two periods')
    return r


def transfer(rec, input_channel=1, start=None, stop=None, t0=None, t1=None, units='auto', points=60, coh_min=0.9):
    if rec.nch < 2:
        raise R.RecordError('a two-channel record is needed (input and output), this one has %d' % rec.nch)
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    s, e = _cut(rec, s, e, cav, AM.MAX_N)
    fs = _fs(rec, cav)
    _holes(rec, s, e, cav)
    a = input_channel - 1
    b = 1 - a
    x, ux, c1 = rec.values(a, s, e, units)
    y, uy, c2 = rec.values(b, s, e, units)
    cav += c1 + c2
    if ux != uy:
        cav.append('channels in different units (%s, %s) — gain is not in voltage dB' % (ux, uy))
    r = AF.transfer(x, y, fs, points, coh_min)
    t = AF.tone(x, y, fs)
    r.update(file=rec.base + '.npy', input=rec.ch_names[a], output=rec.ch_names[b], start=s, stop=e, tone=t,
             caveats=sorted(set(cav + ['phase: − — the output lags; one frame of two channels — a common time scale, '
                                      'but bus and probe delays are not subtracted'])))
    return r


def decode(rec, protocol, channel=1, channel2=2, start=None, stop=None, t0=None, t1=None, baud=None, bits=8,
           parity='none', stop_bits=1, invert=False, cpol=0, cpha=0, msb_first=True, active_low=True, max_events=200):
    if protocol not in PROTOCOLS:
        raise R.RecordError('protocol: %s' % ', '.join(PROTOCOLS))
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    s, e = _cut(rec, s, e, cav, AM.MAX_N)
    fs = _fs(rec, cav) or 1.0
    _holes(rec, s, e, cav)
    v = rec.codes(channel - 1, s, e).astype(np.float64)          # decoders do not need volts: the threshold is by levels
    if protocol in ('i2c', 'spi'):
        if rec.nch < 2:
            raise R.RecordError('%s: two channels are needed (the record has %d)' % (protocol, rec.nch))
        v2 = rec.codes(channel2 - 1, s, e).astype(np.float64)
    if protocol == 'uart':
        r = AD.uart(v, fs, baud, bits, parity, stop_bits, invert, max_events)
    elif protocol == 'i2c':
        r = AD.i2c(v, v2, fs, max_events)
        cav.append('channel — SCL, channel2 — SDA')
    elif protocol == 'spi':
        r = AD.spi(v, v2, fs, cpol, cpha, bits, msb_first, max_events=max_events)
        cav.append('channel — CLK, channel2 — data')
    elif protocol == 'nec':
        if not rec.fs:
            raise R.RecordError('nec: the sample rate is needed (durations in µs)')
        r = AD.nec(v, fs, active_low, max_events)
    else:
        r = AD.pulses(v, fs, max_events)
    r.update(file=rec.base + '.npy', start=s, stop=e, t_offset=s / fs, caveats=sorted(set(cav + [
        'indices i and time t — from the chunk start; threshold — midway between the signal levels (hysteresis 30/70 %)'])))
    return r


def report(rec, start=None, stop=None, t0=None, t1=None, units='auto', title='DPOS350P'):
    s, e = rec.rng(start, stop, t0, t1)
    cav = []
    s, e = _cut(rec, s, e, cav, AM.MAX_N)
    fs = _fs(rec, cav)
    _holes(rec, s, e, cav)
    chans, unit = {}, 'code'
    for c in range(rec.nch):
        v, unit, cv = rec.values(c, s, e, units)
        cav += cv
        chans[rec.ch_names[c]] = np.asarray(v, np.float64)
    meta = {k: rec.desc.get(k) for k in ('source', 'sample_rate', 'bits', 'codec', 'layout') if rec.desc.get(k)}
    r = AR.report(chans, fs, '%s_report_%d_%d' % (rec.base, s, e), title, unit, meta, sorted(set(cav)))
    r.update(file=rec.base + '.npy', start=s, stop=e, caveats=sorted(set(cav)))
    return r


def register(tool, data_dir, RO):
    """Registers the record analysis tools in MCP (the tool decorator and the RO annotation come from server.py)."""
    res = lambda f: R.resolve(f, data_dir())        # noqa: E731

    @tool(annotations=RO)
    def scope_analyze(file: str, channels: list[int] | None = None, start: int | None = None, stop: int | None = None,
                      t0: float | None = None, t1: float | None = None, units: str = 'auto') -> dict:
        """Measurements of a record chunk on the PC: min/max/peak-to-peak, mean, RMS, low/high levels, frequency and period (with spread),
        duty cycle, pulse widths, 10–90 % rise/fall, overshoots; two channels — delay and phase of the second relative to the first
        (by the fundamental and by the first edge). Up to 8 M samples. units: auto / volts / codes."""
        return analyze(res(file), channels, start, stop, t0, t1, units)

    @tool(annotations=RO)
    def scope_trend(file: str, channel: int = 1, windows: int = 200, start: int | None = None, stop: int | None = None,
                    t0: float | None = None, t1: float | None = None, units: str = 'auto', k_sigma: float = 5.0) -> dict:
        """Trends over a long record (instead of a measurement log): the record is split into windows windows, each with min, max,
        peak-to-peak, mean, AC RMS, frequency; summary and outliers (windows farther than k_sigma·σ from the median). Arrays — .npz."""
        return trend(res(file), channel, windows, start, stop, t0, t1, units, k_sigma)

    @tool(annotations=RO)
    def scope_transfer(file: str, input_channel: int = 1, start: int | None = None, stop: int | None = None,
                       t0: float | None = None, t1: float | None = None, units: str = 'auto', points: int = 60,
                       coh_min: float = 0.9) -> dict:
        """Magnitude/phase response from a two-channel record (input — input_channel, output — the other): Welch method, only frequencies with
        coherence ≥ coh_min; maximum, −3 dB bandwidth; with a single tone at the input — gain and phase at it.
        The input signal must cover the band (noise, step, multitone); generator sweep — queue 2."""
        return transfer(res(file), input_channel, start, stop, t0, t1, units, points, coh_min)

    @tool(annotations=RO)
    def scope_decode(file: str, protocol: str, channel: int = 1, channel2: int = 2, start: int | None = None,
                     stop: int | None = None, t0: float | None = None, t1: float | None = None,
                     baud: int | None = None, bits: int = 8, parity: str = 'none', stop_bits: int = 1,
                     invert: bool = False, cpol: int = 0, cpha: int = 0, msb_first: bool = True,
                     active_low: bool = True, max_events: int = 200) -> dict:
        """Protocol decoder over a record: uart (auto baud, or baud; parity none/even/odd), i2c (channel = SCL,
        channel2 = SDA), spi (channel = CLK, channel2 = data; without CS — frames by pause; mode cpol/cpha), nec (IR,
        receiver output), pulses (pulse widths). For PulseView — scope_export(format='sigrok')."""
        return decode(res(file), protocol, channel, channel2, start, stop, t0, t1, baud, bits, parity, stop_bits,
                      invert, cpol, cpha, msb_first, active_low, max_events)

    @tool(annotations=RO)
    def scope_report(file: str, start: int | None = None, stop: int | None = None, t0: float | None = None,
                     t1: float | None = None, units: str = 'auto', title: str = 'DPOS350P') -> dict:
        """Report on a record chunk: PNG (channel envelope + spectrum of the first one) and HTML with measurements, spectrum and
        caveats — next to the record."""
        return report(res(file), start, stop, t0, t1, units, title)

    return ('scope_analyze', 'scope_trend', 'scope_transfer', 'scope_decode', 'scope_report')
