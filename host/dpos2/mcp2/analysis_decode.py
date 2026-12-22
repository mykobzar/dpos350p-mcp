"""Protocol decoders over a record on the PC (replacement for the device's built-in dpos_decode_* decoders for queue 1, docs/60):
UART (auto baud), I²C (two channels: SCL, SDA), SPI without CS (two channels: CLK, DATA; frames split by pause), IR NEC
(demodulated receiver output), pulses. Threshold — from the signal levels (30 % / 70 % between low and high,
hysteresis). The record has only two channels — SPI with MOSI+MISO+CS is not decoded (needs logic inputs, queue 3+).
For PulseView/sigrok — scope_export(format='sigrok'); sigrok-cli is not installed on the PC.

Pure functions of arrays; indices are in samples, time = index / fs."""
import numpy as np

from .analysis_measure import levels, schmitt, transitions

STD_BAUD = (300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 28800, 38400, 57600, 74880, 115200, 128000, 230400,
            250000, 256000, 460800, 500000, 921600, 1000000, 1500000, 2000000, 3000000, 4000000)


def digital(v, lo_frac=0.3, hi_frac=0.7):
    """Analog → logic with hysteresis by signal levels. → (int8 0/1, low, high)."""
    v = np.asarray(v, np.float64)
    base, top, _ = levels(v)
    if top <= base:
        return np.zeros(len(v), np.int8), base, top
    a = top - base
    return schmitt(v, base + lo_frac * a, base + hi_frac * a), base, top


def runs(st):
    """Lengths of constant-level runs (without the first and last — they are cut by the window)."""
    e = np.flatnonzero(np.diff(st)) + 1
    return np.diff(e)


def uart_baud(st, fs, min_run=3):
    """Baud estimate from the shortest run (= 1 bit): median of runs < 1.5 × the minimum."""
    r = runs(st)
    r = r[r >= min_run]
    if not len(r):
        return None, None
    b = float(np.median(r[r < 1.5 * r.min()]))
    baud = fs / b
    snap = min(STD_BAUD, key=lambda s: abs(s - baud))
    return (snap if abs(snap - baud) / baud < 0.04 else round(baud)), b


def uart(v, fs, baud=None, bits=8, parity='none', stop_bits=1, invert=False, max_events=1000):
    st, base, top = digital(v)
    if invert:
        st = 1 - st
    est, _ = uart_baud(st, fs)
    baud = baud or est
    if not baud:
        return dict(error='no transitions: the signal is constant', events=[])
    bit = fs / baud
    if bit < 3:
        return dict(error='fewer than 3 samples per bit (%.1f): sample rate too low for %d baud' % (bit, baud), events=[])
    npar = 0 if parity == 'none' else 1
    frame = 1 + bits + npar + stop_bits
    _, downs = transitions(st)
    n = len(st)
    ev, text = [], []
    errs = dict(framing=0, parity=0)
    i = 0
    j = 0
    while j < len(downs) and len(ev) < max_events:
        d = downs[j]
        if d < i:
            j += 1
            continue
        end = d + (frame - 0.5) * bit
        if end >= n:
            break
        if st[int(d + 0.5 * bit)] != 0:              # glitch, not a start bit
            j += 1
            continue
        val = 0
        for k in range(bits):
            val |= int(st[int(d + (1.5 + k) * bit)]) << k
        e = {}
        if npar:
            p = int(st[int(d + (1.5 + bits) * bit)])
            ones = bin(val).count('1') + p
            if (parity == 'even' and ones % 2) or (parity == 'odd' and not ones % 2):
                e['parity_error'] = True
                errs['parity'] += 1
        if st[int(d + (1.5 + bits + npar) * bit)] != 1:
            e['framing_error'] = True
            errs['framing'] += 1
        ev.append(dict(i=int(d), t=d / fs, byte=val, hex='%02X' % val,
                       char=chr(val) if 32 <= val < 127 else None, **e))
        text.append(chr(val) if 32 <= val < 127 or val in (9, 10, 13) else '\\x%02x' % val)
        i = int(d + (frame - 0.5) * bit)
        j = np.searchsorted(downs, i)
    return dict(protocol='uart', baud=baud, baud_estimated=est, bits=bits, parity=parity, stop_bits=stop_bits,
                inverted=invert, threshold=(base + top) / 2, count=len(ev), errors=errs, text=''.join(text), events=ev)


def i2c(scl, sda, fs, max_events=500):
    c, _, _ = digital(scl)
    d, _, _ = digital(sda)
    n = min(len(c), len(d))
    c, d = c[:n], d[:n]
    cu, _ = transitions(c)
    du, dd = transitions(d)
    starts = dd[c[dd] == 1]
    stops = du[c[du] == 1]
    ev = sorted([(int(i), 'S') for i in starts] + [(int(i), 'P') for i in stops] + [(int(i), 'b') for i in cu])
    tr, cur, bitsv = [], None, []
    for i, k in ev:
        if k == 'S':
            if cur:
                cur['repeated_start_after'] = True
                tr.append(cur)
            cur, bitsv = dict(i=i, t=i / fs, addr=None, rw=None, data=[], acks=[]), []
        elif k == 'P':
            if cur:
                cur['stop_i'] = i
                tr.append(cur)
            cur, bitsv = None, []
        elif cur is not None:
            bitsv.append(int(d[i]))
            if len(bitsv) == 9:
                byte = int(''.join(map(str, bitsv[:8])), 2)
                ack = bitsv[8] == 0
                if cur['addr'] is None:
                    cur['addr'], cur['rw'] = byte >> 1, 'read' if byte & 1 else 'write'
                    cur['addr_hex'] = '0x%02X' % (byte >> 1)
                    cur['addr_ack'] = ack
                else:
                    cur['data'].append(byte)
                    cur['acks'].append(ack)
                bitsv = []
        if len(tr) >= max_events:
            break
    if cur and len(tr) < max_events:
        cur['incomplete'] = True
        tr.append(cur)
    for t in tr:
        t['data_hex'] = ' '.join('%02X' % b for b in t['data'])
    return dict(protocol='i2c', count=len(tr), transactions=tr)


def spi(clk, data, fs, cpol=0, cpha=0, bits=8, msb_first=True, gap_periods=4.0, max_events=500):
    c, _, _ = digital(clk)
    dd, _, _ = digital(data)
    n = min(len(c), len(dd))
    ups, downs = transitions(c[:n])
    edge = ups if (cpol ^ cpha) == 0 else downs        # modes 0 and 3 — on rise, 1 and 2 — on fall
    if len(edge) < bits:
        return dict(error='too few clocks (%d)' % len(edge), frames=[])
    per = float(np.median(np.diff(edge)))
    gaps = np.flatnonzero(np.diff(edge) > gap_periods * per) + 1
    frames = []
    for seg in np.split(edge, gaps):
        if len(frames) >= max_events:
            break
        b = dd[seg].astype(int)
        words = []
        for k in range(0, len(b) - bits + 1, bits):
            w = b[k:k + bits]
            if not msb_first:
                w = w[::-1]
            words.append(int(''.join(map(str, w)), 2))
        frames.append(dict(i=int(seg[0]), t=seg[0] / fs, clocks=int(len(seg)), words=words,
                           hex=' '.join('%0*X' % ((bits + 3) // 4, x) for x in words),
                           leftover_bits=int(len(b) % bits)))
    return dict(protocol='spi', mode=cpol * 2 + cpha, bits=bits, msb_first=msb_first, clock_hz=fs / per,
                count=len(frames), frames=frames,
                note='without CS: frames separated by a pause > %.0f clocks; one data line (MOSI or MISO)' % gap_periods)


def nec(v, fs, active_low=True, max_events=200):
    """IR NEC from the receiver output (demodulated): 9 ms pulse + 4.5 ms pause, 32 bits (562 µs + 562/1687 µs),
    repeat: 9 ms + 2.25 ms."""
    st, _, _ = digital(v)
    if active_low:
        st = 1 - st                                   # 1 = pulse (carrier present)
    e = np.flatnonzero(np.diff(st)) + 1
    if len(e) < 2:
        return dict(protocol='nec', count=0, events=[])
    lv = st[e]
    dur = np.diff(e) / fs * 1e6                       # µs; dur[k] — duration of level lv[k]
    ev = []
    k = 0
    near = lambda x, ref, tol=0.25: abs(x - ref) <= tol * ref
    while k < len(dur) - 1 and len(ev) < max_events:
        if lv[k] == 1 and near(dur[k], 9000) and lv[k + 1] == 0:
            if near(dur[k + 1], 2250):
                ev.append(dict(i=int(e[k]), t=e[k] / fs, repeat=True))
                k += 2
                continue
            if near(dur[k + 1], 4500) and k + 2 + 64 <= len(dur):
                val = 0
                ok = True
                for b in range(32):
                    m, s = dur[k + 2 + 2 * b], dur[k + 3 + 2 * b]
                    if not near(m, 562, 0.4):
                        ok = False
                        break
                    val |= (1 if s > 1124 else 0) << b
                if ok:
                    a, na, c, nc = val & 0xFF, val >> 8 & 0xFF, val >> 16 & 0xFF, val >> 24 & 0xFF
                    ev.append(dict(i=int(e[k]), t=e[k] / fs, address=a, command=c, raw='0x%08X' % val,
                                   valid=(c ^ nc) == 0xFF, extended=(a ^ na) != 0xFF,
                                   address16=(a | na << 8) if (a ^ na) != 0xFF else None))
                    k += 2 + 64
                    continue
        k += 1
    return dict(protocol='nec', count=len(ev), events=ev)


def pulses(v, fs, max_events=500):
    st, base, top = digital(v)
    ups, downs = transitions(st)
    ev = []
    for u in ups[:max_events]:
        j = np.searchsorted(downs, u)
        if j < len(downs):
            ev.append(dict(i=int(u), t=u / fs, width=(downs[j] - u) / fs))
    w = np.array([x['width'] for x in ev]) if ev else np.array([])
    return dict(protocol='pulses', count=len(ev), low=base, high=top,
                width=dict(min=float(w.min()), median=float(np.median(w)), max=float(w.max())) if len(w) else None,
                events=ev)
