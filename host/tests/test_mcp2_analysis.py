"""dpos2.mcp2.analysis_*: calculations on synthetic signals (measurements, trend, frequency response, decoders) and tools on a record."""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
from dpos2.mcp2 import analysis_decode as AD  # noqa: E402
from dpos2.mcp2 import analysis_fra as AF  # noqa: E402
from dpos2.mcp2 import analysis_measure as AM  # noqa: E402
from dpos2.mcp2 import analysis_tools as T  # noqa: E402
from dpos2.mcp2 import analysis_trend as ATr  # noqa: E402
from dpos2.mcp2 import records as R  # noqa: E402

FS = 1e6


def square(n, period, duty=0.3, lo=40.0, hi=200.0, rise=10, noise=1.0, seed=1):
    t = np.arange(n)
    ph = (t % period) / period
    x = np.where(ph < duty, hi, lo).astype(np.float64)
    k = np.ones(rise) / rise                          # linear edge ~ rise samples (10–90 % ≈ 0.8·rise)
    x = np.convolve(x, k, mode='same')
    return x + np.random.default_rng(seed).normal(0, noise, n)


def test_measure_square():
    x = square(200_000, 1000, duty=0.3)
    r = AM.measure(x, FS)
    assert abs(r['frequency'] - 1000.0) < 0.5 and abs(r['duty_pct'] - 30) < 0.5
    assert abs(r['base'] - 40) < 3 and abs(r['top'] - 200) < 3 and r['levels_by'] == 'histogram'
    assert abs(r['rise_time'] * FS - 8) < 1.5 and abs(r['fall_time'] * FS - 8) < 1.5
    assert abs(r['pulse_pos']['median'] * FS - 300) < 2 and abs(r['pulse_neg']['median'] * FS - 700) < 2
    assert r['period_std'] * FS < 1


def test_phase_and_edge_delay():
    n = 100_000
    t = np.arange(n)
    a = np.sin(2 * np.pi * t / 500)
    b = np.sin(2 * np.pi * (t - 25) / 500)            # lags by 25 samples = 18°
    d, deg = AM.phase_delay(a, b, FS, FS / 500)
    assert abs(d * FS - 25) < 0.1 and abs(deg - 18) < 0.1
    s1 = np.r_[np.zeros(1000), np.ones(1000)]
    s2 = np.r_[np.zeros(1037), np.ones(963)]
    assert abs(AM.edge_delay(s1, s2, FS) * FS - 37) < 1


def test_trend_finds_outlier():
    x = square(400_000, 1000, noise=0.5)
    x[200_000:202_000] += 80                           # a burst in one window
    r = ATr.trend(x, FS, windows=200)
    assert r['windows'] == 200 and abs(r['summary']['frequency']['median'] - 1000) < 5
    assert any(o['metric'] == 'mean' and o['window'] == 100 for o in r['outliers'])


def test_transfer_rc_lowpass():
    rng = np.random.default_rng(3)
    x = rng.normal(0, 1, 1 << 19)
    fc = 20_000.0                                     # single-pole low-pass: y[n] = y[n−1] + α(x − y[n−1])
    a = 1 - np.exp(-2 * np.pi * fc / FS)
    y = np.empty_like(x)
    acc = 0.0
    for i in range(len(x)):                           # 0.5 M — fast
        acc += a * (x[i] - acc)
        y[i] = acc
    r = AF.transfer(x, y, FS, points=40)
    assert r['points'] and abs(r['ref_gain_db']) < 0.3
    assert abs(r['bandwidth_3db'] - fc) / fc < 0.08
    p = min(r['points'], key=lambda q: abs(q['f'] - fc))
    assert -55 < p['phase_deg'] < -35                  # about −45° at the cutoff frequency


def test_transfer_tone():
    n = 100_000
    t = np.arange(n)
    x = np.sin(2 * np.pi * t * 0.01)
    y = 0.5 * np.sin(2 * np.pi * t * 0.01 - np.pi / 3)
    r = AF.tone(x, y, FS)
    assert abs(r['f'] - 10_000) < 1 and abs(r['gain'] - 0.5) < 1e-3 and abs(r['phase_deg'] + 60) < 0.1


def uart_signal(data, baud, fs, bits=8, parity='none', stop=1, idle=200, lo=30.0, hi=220.0):
    sb = fs / baud
    lv = [1] * idle
    for byte in data:
        fr = [0] + [(byte >> k) & 1 for k in range(bits)]
        if parity != 'none':
            p = bin(byte).count('1') % 2
            fr.append(p if parity == 'even' else 1 - p)
        fr += [1] * stop
        for b in fr:
            lv += [b] * 1
        lv += [1] * 3
    # stretch to the exact bit length
    out = []
    pos = 0.0
    for b in lv:
        pos += sb
        out += [b] * (int(round(pos)) - len(out))
    x = np.where(np.array(out) > 0, hi, lo).astype(np.float64)
    return x + np.random.default_rng(4).normal(0, 2, len(x))


def test_uart_autobaud_and_parity():
    msg = b'Hello, DPOS!\r\n'
    x = uart_signal(msg, 115200, 10e6)
    r = AD.uart(x, 10e6)
    assert r['baud'] == 115200 and r['text'] == 'Hello, DPOS!\r\n' and r['errors'] == dict(framing=0, parity=0)
    x = uart_signal(b'\x55\xa3\x00\xff', 9600, 1e6, parity='even')
    r = AD.uart(x, 1e6, parity='even')
    assert [e['byte'] for e in r['events']] == [0x55, 0xA3, 0x00, 0xFF] and r['errors']['parity'] == 0
    r = AD.uart(x, 1e6, parity='odd')
    assert r['errors']['parity'] == 4


def i2c_signal(addr, rw, data, half=50):
    scl, sda = [1] * half * 2, [1] * half * 2
    def bit(b):
        scl.extend([0] * half + [1] * half)
        sda.extend([b] * (2 * half))
    sda[-half:] = [0] * half                          # START: SDA ↓ while SCL = 1
    for byte in [(addr << 1) | rw] + list(data):
        for k in range(7, -1, -1):
            bit((byte >> k) & 1)
        bit(0)                                        # ACK
    scl.extend([0] * half + [1] * half)               # STOP: SDA ↑ while SCL = 1
    sda.extend([0] * (half + half // 2) + [1] * (half // 2))
    scl.extend([1] * half)
    sda.extend([1] * half)
    return np.array(scl, float) * 180 + 20, np.array(sda, float) * 180 + 20


def test_i2c():
    c, d = i2c_signal(0x48, 0, [0x01, 0xA5])
    r = AD.i2c(c, d, FS)
    t = r['transactions'][0]
    assert r['count'] == 1 and t['addr'] == 0x48 and t['rw'] == 'write' and t['data'] == [0x01, 0xA5]
    assert t['addr_ack'] and all(t['acks']) and 'stop_i' in t


def test_spi_mode0():
    words = [0x3C, 0x81, 0x7E]
    half = 20
    clk, dat = [0] * 200, [0] * 200
    for w in words:
        for k in range(7, -1, -1):
            b = (w >> k) & 1
            clk += [0] * half + [1] * half
            dat += [b] * (2 * half)
    clk += [0] * 500
    dat += [0] * 500
    r = AD.spi(np.array(clk, float) * 200, np.array(dat, float) * 200, FS)
    assert r['frames'][0]['words'] == words and abs(r['clock_hz'] - FS / 40) < 1


def test_nec():
    fs = 100_000.0
    us = lambda d, lvl: [lvl] * int(round(d * fs / 1e6))
    a, c = 0x04, 0x08
    val = a | (a ^ 0xFF) << 8 | c << 16 | (c ^ 0xFF) << 24
    s = us(5000, 1) + us(9000, 0) + us(4500, 1)       # receiver output: active low
    for b in range(32):
        s += us(562, 0) + us(1687 if (val >> b) & 1 else 562, 1)
    s += us(562, 0) + us(20000, 1)
    r = AD.nec(np.array(s, float) * 200, fs)
    e = r['events'][0]
    assert r['count'] == 1 and e['address'] == 4 and e['command'] == 8 and e['valid']


def test_tools_on_record(tmp_path):
    """A two-channel record (interleaved) → scope_analyze/decode/trend/transfer/report on the file."""
    n = 200_000
    a = square(n, 1000, duty=0.5).clip(0, 255)
    b = np.roll(a, 50)
    x = np.empty(2 * n, np.uint8)
    x[0::2], x[1::2] = a.astype(np.uint8), b.astype(np.uint8)
    base = str(tmp_path / 'rec')
    np.save(base + '.npy', x)
    json.dump(dict(description=dict(source='csi', sample_rate=FS, bits=8, layout='interleaved', nch=2,
                                    channels=[1, 2])), open(base + '.json', 'w'))
    rec = R.resolve(base)
    r = T.analyze(rec)
    assert abs(r['channels']['CH1']['frequency'] - 1000) < 1
    assert abs(r['channels']['CH2_vs_CH1']['phase_delay'] * FS - 50) < 1
    assert any('codes' in c for c in r['caveats'])
    assert T.decode(rec, 'pulses')['count'] > 100
    assert T.trend(rec, windows=50)['windows'] == 50
    tr = T.transfer(rec)
    assert tr['tone'] is None and tr['points']        # a square wave is not a single tone; the harmonics give frequency response points (delay → phase)
    p1k = min(tr['points'], key=lambda p: abs(p['f'] - 1000))
    assert abs(p1k['gain_db']) < 0.2 and abs(p1k['phase_deg'] + 18) < 0.5      # 50 µs at 1 kHz = −18°
    rep = T.report(rec, stop=50_000)
    assert os.path.exists(rep['png']) and os.path.exists(rep['html'])
