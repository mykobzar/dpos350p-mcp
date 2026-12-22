"""Waveforms for the device generator (SET_GEN_ARB, 24 INSTR 5): one period ≤ 2000 points, period frequency in whole Hz."""


def fit_period(n_min, fs, n_max=2000):
    """The smallest N ≥ n_min for which fs / N is an integer (period frequency in Hz). → N or None."""
    for n in range(n_min, n_max + 1):
        if fs % n == 0:
            return n
    return None


def uart(text, baud, invert=False, idle_bits=3):
    """A string as UART 8N1 (LSB first, idle "1", invert — idle "0") → (levels in ‰, freq_hz, description).
    Bit = s samples at fs = baud · s: the bit duration is exactly 1 / baud; s is chosen so that the period fits into 2000 points."""
    data = text.encode('latin-1') if isinstance(text, str) else bytes(text)
    bits = [1] * idle_bits
    for b in data:
        bits += [0] + [b >> k & 1 for k in range(8)] + [1]
    bits += [1] * idle_bits
    for s in (4, 2, 1, 3, 5, 6, 8):
        fs = baud * s
        if fs > 125_000_000:
            continue
        n = fit_period(len(bits) * s, fs)
        if n:
            levels = []
            for bit in bits:
                levels += [bit] * s
            levels += [1] * (n - len(levels))              # idle until the end of the period
            hi, lo = (-1000, 1000) if invert else (1000, -1000)
            return [hi if v else lo for v in levels], fs // n, dict(
                samples_per_bit=s, points=n, sample_rate=fs, period_s=n / fs, bytes=len(data))
    raise ValueError('the string does not fit into the generator period (2000 points): %d bits at %d baud' % (len(bits), baud))


IR_PROTOCOLS = ('nec', 'samsung', 'sony', 'rc5')


def ir_segments(protocol, address, command, bits=12, toggle=0):
    """A remote frame at the IR receiver (TSOP) output: [(mark, µs)], mark — the receiver sees bursts (level "0").
    NEC: address ≤ 0xFF → addr, ~addr, cmd, ~cmd; larger — extended 16-bit address. Samsung32: addr, addr, cmd, ~cmd.
    Sony SIRC: 7 command bits + 5/8/13 address bits (bits = 12/15/20). RC5: S1 S2 T, 5 address bits, 6 command bits."""
    seg = []
    if protocol in ('nec', 'samsung'):
        if protocol == 'samsung':
            a0, a1 = address & 0xff, address & 0xff
        elif address <= 0xff:
            a0, a1 = address, address ^ 0xff
        else:
            a0, a1 = address & 0xff, address >> 8 & 0xff
        word = a0 | a1 << 8 | (command & 0xff) << 16 | (command & 0xff ^ 0xff) << 24
        seg = [(1, 9000 if protocol == 'nec' else 4500), (0, 4500)]
        for k in range(32):
            seg += [(1, 562.5), (0, 1687.5 if word >> k & 1 else 562.5)]
        seg += [(1, 562.5)]
    elif protocol == 'sony':
        if bits not in (12, 15, 20):
            raise ValueError('Sony: 12, 15 or 20 bits')
        word = (command & 0x7f) | address << 7
        seg = [(1, 2400)]
        for k in range(bits):
            seg += [(0, 600), (1, 1200 if word >> k & 1 else 600)]
    elif protocol == 'rc5':
        word = 0b11 << 12 | (toggle & 1) << 11 | (address & 0x1f) << 6 | command & 0x3f
        for k in range(13, -1, -1):                       # MSB first; "1" = pause, then burst
            b = word >> k & 1
            seg += [(1 - b, 889), (b, 889)]
    else:
        raise ValueError('protocol: ' + ', '.join(IR_PROTOCOLS))
    return seg


def ir(protocol, address, command, bits=12, repeat=False):
    """A remote frame in a loop → (levels in ‰, freq_hz, description). Idle is high, bursts are low (as at a TSOP).
    Period in whole Hz, ≤ 2000 points; edges are rounded to the nearest point (error ≤ half a step, decoder tolerance ±25 %).
    repeat (NEC): 108 ms after the frame comes a repeat code (9 ms + 2.25 ms + 562 µs), as when a button is held."""
    seg = ir_segments(protocol, address, command, bits)
    frame_us = sum(d for _, d in seg)
    if repeat:
        if protocol != 'nec':
            raise ValueError('only NEC has a repeat code')
        seg += [(0, 108000 - frame_us), (1, 9000), (0, 2250), (1, 562.5)]
    pause = {'nec': 108000, 'samsung': 108000, 'sony': 45000, 'rc5': 113778}[protocol]
    total = sum(d for _, d in seg)
    period_us = max(total + 20000, pause * (2 if repeat else 1))   # pause after the frame ≥ 20 ms — used for synchronization
    freq = max(1, int(1e6 // period_us))
    n = 2000
    step = 1e6 / freq / n
    levels, t = [], 0.0
    for mark, d in seg:
        t += d
        end = int(round(t / step))
        levels += [-1000 if mark else 1000] * (end - len(levels))
    levels += [1000] * (n - len(levels))
    return levels, freq, dict(protocol=protocol, address=address, command=command, points=n, sample_rate=freq * n,
                              step_us=round(step, 2), frame_ms=round(frame_us / 1000, 2), period_ms=round(1000 / freq, 1),
                              repeat=repeat)


def _raster(seg, idle, min_period_us, n=2000):
    """[(level 0/1, µs)] → (levels in ‰, freq_hz, step_us): period in whole Hz (≥ min_period_us), n points, edges to the nearest
    point, after the frame until the end of the period — idle level idle."""
    freq = max(1, int(1e6 // min_period_us))
    step = 1e6 / freq / n
    levels, t = [], 0.0
    for lv, d in seg:
        t += d
        levels += [1000 if lv else -1000] * (int(round(t / step)) - len(levels))
    if len(levels) > n:
        raise ValueError('the frame is longer than the generator period')
    levels += [1000 if idle else -1000] * (n - len(levels))
    return levels, freq, step


def crc8_maxim(data):
    """1-Wire CRC-8 (polynomial 0x31, reflected 0x8C) — the last byte of the ROM code."""
    c = 0
    for b in data:
        for _ in range(8):
            c = (c >> 1) ^ 0x8C if (c ^ b) & 1 else c >> 1
            b >>= 1
    return c


def onewire(data=None, presence=True):
    """1-Wire (standard speed): reset 480 µs + presence 120 µs, then bytes LSB first, slot 70 µs
    ("1" — low for 10 µs, "0" — 60 µs). By default Read ROM 0x33 and a DS18B20 reply (family 0x28, valid CRC-8)."""
    if data is None:
        rom = [0x28, 0xFF, 0x4C, 0x65, 0x0A, 0x00, 0x00]
        data = [0x33] + rom + [crc8_maxim(rom)]
    data = [int(b) & 0xff for b in data]
    seg = [(1, 100), (0, 480), (1, 30)] + ([(0, 120), (1, 330)] if presence else [(1, 450)])
    for b in data:
        for k in range(8):
            seg += [(0, 10), (1, 60)] if b >> k & 1 else [(0, 60), (1, 10)]
    total = sum(d for _, d in seg)
    levels, freq, step = _raster(seg, 1, total + 1500)
    return levels, freq, dict(protocol='onewire', bytes=['0x%02X' % b for b in data], presence=presence, points=len(levels),
                              sample_rate=freq * len(levels), step_us=round(step, 3), period_ms=round(1000 / freq, 2))


def ws2812(colors):
    """WS2812: colours 0xRRGGBB → LED chain (on the wire G, R, B, MSB first), bit 1.25 µs
    ("0" — high 0.42 µs, "1" — 0.83 µs), then reset (low ≥ 60 µs). Idle is low."""
    seg, u = [], 1.25 / 3
    for c in colors:
        grb = (c >> 8 & 0xff) << 16 | (c >> 16 & 0xff) << 8 | c & 0xff
        for k in range(23, -1, -1):
            seg += [(1, 2 * u), (0, u)] if grb >> k & 1 else [(1, u), (0, 2 * u)]
    total = sum(d for _, d in seg)
    levels, freq, step = _raster(seg, 0, total + 60)
    return levels, freq, dict(protocol='ws2812', colors=['#%06X' % c for c in colors], points=len(levels),
                              sample_rate=freq * len(levels), step_us=round(step, 4), period_us=round(1e6 / freq, 1))


def dht_bytes(rh, temp_c, model='dht22'):
    if model == 'dht11':
        b = [int(rh), int(round(rh % 1 * 10)), int(temp_c), int(round(abs(temp_c) % 1 * 10))]
    else:
        h, t = int(round(rh * 10)), int(round(abs(temp_c) * 10)) | (0x8000 if temp_c < 0 else 0)
        b = [h >> 8, h & 0xff, t >> 8, t & 0xff]
    return b + [sum(b) & 0xff]


def dht(rh=45.6, temp_c=23.4, model='dht22'):
    """DHT22 (AM2302) / DHT11: host request (low for 1 ms; 18 ms for DHT11), sensor response 80 + 80 µs, 40 bits (low 50 µs,
    high 27 µs = 0 / 70 µs = 1): humidity, temperature, checksum. Idle is high."""
    b = dht_bytes(rh, temp_c, model)
    seg = [(1, 200), (0, 18000 if model == 'dht11' else 1000), (1, 30), (0, 80), (1, 80)]
    for byte in b:
        for k in range(7, -1, -1):
            seg += [(0, 50), (1, 70 if byte >> k & 1 else 27)]
    seg += [(0, 50)]
    total = sum(d for _, d in seg)
    levels, freq, step = _raster(seg, 1, total + 2000)
    return levels, freq, dict(protocol='dht', model=model, rh=rh, temp_c=temp_c, bytes=['0x%02X' % x for x in b],
                              points=len(levels), sample_rate=freq * len(levels), step_us=round(step, 2),
                              period_ms=round(1000 / freq, 2))


def uart_segments(data, baud, parity=None, stop_bits=1):
    """Bytes as UART (idle "1", LSB first): [(level, µs)]; parity — None / 'even' / 'odd'."""
    bit, seg = 1e6 / baud, []
    for b in data:
        bits = [0] + [b >> k & 1 for k in range(8)]
        if parity:
            bits.append((bin(b).count('1') + (1 if parity == 'odd' else 0)) & 1)
        bits += [1] * stop_bits
        seg += [(v, bit) for v in bits]
    return seg


def _raster_baud(seg, idle, min_period_us, baud, n_max=2000):
    """Like _raster, but the point rate is a multiple of the UART baud rate (a bit is an integer number of points, as in uart())."""
    for s in (8, 6, 5, 4, 3, 2, 1):
        fs = baud * s
        n = fit_period(int(min_period_us * fs / 1e6) + 1, fs, n_max)
        if n:
            levels, t = [], 0.0
            for lv, d in seg:
                t += d
                levels += [1000 if lv else -1000] * (int(round(t * fs / 1e6)) - len(levels))
            levels += [1000 if idle else -1000] * (n - len(levels))
            return levels, fs // n, 1e6 / fs
    raise ValueError('the frame does not fit into the generator period (2000 points)')


def _bus_result(protocol, seg, idle, gap_us, baud=None, **info):
    total = sum(d for _, d in seg)
    levels, freq, step = _raster_baud(seg, idle, total + gap_us, baud) if baud else _raster(seg, idle, total + gap_us)
    return levels, freq, dict(protocol=protocol, points=len(levels), sample_rate=freq * len(levels), step_us=round(step, 3),
                              period_ms=round(1000 / freq, 3), **info)


def midi(data=None):
    """MIDI (UART 31250 baud): by default Note On C4 100, the same status (running) E4 100, Note Off C4, Program Change 5,
    Clock (F8)."""
    data = list(data if data is not None else [0x90, 0x3C, 0x64, 0x40, 0x64, 0x80, 0x3C, 0x00, 0xC0, 0x05, 0xF8])
    return _bus_result('midi', [(1, 200)] + uart_segments(data, 31250), 1, 1000, baud=31250, bytes=['0x%02X' % b for b in data])


def dmx(values=None, start_code=0):
    """DMX512 (250 kbaud 8N2): break 100 µs, MAB 12 µs, start code, then channel values (8 channels by default)."""
    values = list(values if values is not None else [255, 128, 0, 64, 32, 16, 8, 1])
    seg = [(1, 50), (0, 100), (1, 12)] + uart_segments([start_code] + values, 250000, stop_bits=2)
    return _bus_result('dmx', seg, 1, 200, baud=250000, start_code=start_code, values=values)


def crc16_modbus(data):
    c = 0xFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = c >> 1 ^ 0xA001 if c & 1 else c >> 1
    return c


def modbus(frames=None, baud=9600, parity='even'):
    """Modbus RTU: frames (bytes without CRC — it is appended), 4 ms pause between them. By default the request "device 1, Read
    Holding Registers 0x0000, 10 regs" and a reply with 10 registers 0, 100, 200, …"""
    if frames is None:
        regs = [i * 100 for i in range(10)]
        frames = [[0x01, 0x03, 0x00, 0x00, 0x00, 0x0A],
                  [0x01, 0x03, 20] + [x for r in regs for x in (r >> 8, r & 0xFF)]]
    seg, out = [(1, 500)], []
    for f in frames:
        c = crc16_modbus(f)
        f = list(f) + [c & 0xFF, c >> 8]
        out.append(' '.join('%02X' % b for b in f))
        seg += uart_segments(f, baud, parity) + [(1, 4000)]
    r = _bus_result('modbus', seg, 1, 1000, baud=baud, parity=parity, frames=out)
    r[2]['baud'] = baud
    return r


def can_bits(can_id, data=(), ext=False, rtr=False):
    """CAN frame (no bit stuffing): SOF … CRC-15; → list of bits (0 is dominant)."""
    bits = [0]
    if ext:
        bits += [can_id >> (28 - k) & 1 for k in range(11)] + [1, 1] + [can_id >> (17 - k) & 1 for k in range(18)]
        bits += [int(rtr), 0, 0]
    else:
        bits += [can_id >> (10 - k) & 1 for k in range(11)] + [int(rtr), 0, 0]
    dlc = len(data)
    bits += [dlc >> (3 - k) & 1 for k in range(4)]
    if not rtr:
        for b in data:
            bits += [b >> (7 - k) & 1 for k in range(8)]
    crc = 0
    for b in bits:
        nxt = b ^ (crc >> 14 & 1)
        crc = (crc << 1 & 0x7FFF) ^ (0x4599 if nxt else 0)
    return bits + [crc >> (14 - k) & 1 for k in range(15)]


def can_stuffed(bits):
    out, same, last = [], 0, None
    for b in bits:
        out.append(b)
        same = same + 1 if b == last else 1
        last = b
        if same == 5:
            out.append(1 - b)
            last, same = 1 - b, 1
    return out


def can(can_id=0x123, data=(0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88), ext=False, rtr=False, rate=125000, ack=True):
    """CAN 2.0 at the transceiver output (RX: recessive "1"): a frame with bit stuffing and CRC-15, ACK dominant (as if a node
    acknowledged), EOF, interframe space."""
    bits = can_stuffed(can_bits(can_id, data, ext, rtr)) + [1, 0 if ack else 1, 1] + [1] * 10
    bit = 1e6 / rate
    seg = [(1, 11 * bit)] + [(b, bit) for b in bits]
    return _bus_result('can', seg, 1, 20 * bit, can_id='0x%X' % can_id, data=['0x%02X' % b for b in data], ext=ext, rtr=rtr,
                       rate=rate, bits=len(bits))


def ook(code=0x5A5A5A, bits=24, t_us=350):
    """433 MHz remote at the receiver output (carrier = "1"), like rc-switch protocol 1 / EV1527: bit "1" — 3T high + 1T low,
    "0" — 1T + 3T, then a sync pulse 1T + 31T; frames follow back to back, as when a button is held."""
    seg = []
    for k in range(bits - 1, -1, -1):
        seg += [(1, 3 * t_us), (0, t_us)] if code >> k & 1 else [(1, t_us), (0, 3 * t_us)]
    seg += [(1, t_us), (0, 31 * t_us)]
    return _bus_result('ook', seg, 0, 0.001, code='0x%X' % code, bits=bits, t_us=t_us)


def onewire_tx(transactions, presence=True):
    """Several 1-Wire transactions in a row: each is reset + presence + bytes (like onewire()), with a 1 ms pause between them."""
    seg = [(1, 100)]
    for data in transactions:
        seg += [(0, 480), (1, 30)] + ([(0, 120), (1, 330)] if presence else [(1, 450)])
        for b in data:
            for k in range(8):
                seg += [(0, 10), (1, 60)] if b >> k & 1 else [(0, 60), (1, 10)]
        seg += [(1, 1000)]
    return _bus_result('onewire', seg, 1, 1000, transactions=[' '.join('%02X' % b for b in t) for t in transactions])


def ds18b20(temp_c=23.5):
    """DS18B20: Skip ROM + Convert T, then Skip ROM + Read Scratchpad with a reply (T ×16, TH 75, TL 70, 12 bits, CRC-8)."""
    raw = int(round(temp_c * 16)) & 0xFFFF
    pad = [raw & 0xFF, raw >> 8, 75, 70, 0x7F, 0xFF, 0x0C, 0x10]
    pad.append(crc8_maxim(pad))
    r = onewire_tx([[0xCC, 0x44], [0xCC, 0xBE] + pad])
    r[2].update(device='ds18b20', temp_c=temp_c)
    return r


def _uart_device(name, frame, baud, **info):
    levels, freq, inf = uart(bytes(frame), baud, idle_bits=20)
    inf.update(device=name, frame=' '.join('%02X' % b for b in frame), **info)
    return levels, freq, inf


def pms5003(pm1=12, pm25=35, pm10=48):
    """PMS5003: 42 4D, length 28, 13 words (PM CF1, PM atm., particle counts), sum16."""
    words = [pm1, pm25, pm10, pm1, pm25, pm10, 2100, 650, 120, 18, 4, 1, 0]
    f = [0x42, 0x4D, 0x00, 0x1C] + [x for w in words for x in (w >> 8 & 0xFF, w & 0xFF)]
    s = sum(f)
    return _uart_device('pms5003', f + [s >> 8 & 0xFF, s & 0xFF], 9600, pm1=pm1, pm25=pm25, pm10=pm10)


def mhz19(co2=812, temp_c=24):
    f = [0xFF, 0x86, co2 >> 8 & 0xFF, co2 & 0xFF, temp_c + 40, 0, 0, 0]
    return _uart_device('mhz19', f + [(0x100 - sum(f[1:8])) & 0xFF], 9600, co2=co2, temp_c=temp_c)


def sds011(pm25=12.3, pm10=45.6, dev_id=0xA1B2):
    a, b = int(round(pm25 * 10)), int(round(pm10 * 10))
    f = [0xAA, 0xC0, a & 0xFF, a >> 8, b & 0xFF, b >> 8, dev_id & 0xFF, dev_id >> 8]
    return _uart_device('sds011', f + [sum(f[2:8]) & 0xFF, 0xAB], 9600, pm25=pm25, pm10=pm10)


def ld2410(target=3, moving_cm=120, moving_en=80, still_cm=95, still_en=60, distance_cm=110):
    data = [0x02, 0xAA, target, moving_cm & 0xFF, moving_cm >> 8, moving_en, still_cm & 0xFF, still_cm >> 8, still_en,
            distance_cm & 0xFF, distance_cm >> 8, 0x55, 0x00]
    f = [0xF4, 0xF3, 0xF2, 0xF1, len(data) & 0xFF, len(data) >> 8] + data + [0xF8, 0xF7, 0xF6, 0xF5]
    return _uart_device('ld2410', f, 256000, target=target, moving_cm=moving_cm, still_cm=still_cm, distance_cm=distance_cm)


def rdm6300(tag=0x0112345678):
    b = [tag >> (8 * k) & 0xFF for k in range(4, -1, -1)]
    x = 0
    for v in b:
        x ^= v
    f = [0x02] + list(('%010X%02X' % (tag, x)).encode()) + [0x03]
    return _uart_device('rdm6300', f, 9600, tag='0x%010X' % tag, card=tag & 0xFFFFFFFF)


FS_MAX = 125_000_000                                      # generator point rate (SET_GEN_ARB), device limit


def _n_for(freq, n_max=2000):
    if freq < 1 or int(freq) != freq:
        raise ValueError('period frequency must be whole Hz, ≥ 1')
    n = min(n_max, FS_MAX // int(freq))
    if n < 2:
        raise ValueError('frequency %d Hz is too high for a custom waveform (fs ≤ 125 MHz, ≥ 2 points)' % freq)
    return n


def pwm(freq, duty_percent=None, pulse_us=None):
    """PWM: period 1/freq, high level for duty_percent % (or pulse_us µs). Duty in steps of 1/N (N ≤ 2000)."""
    n = _n_for(freq)
    if pulse_us is not None:
        duty = pulse_us * 1e-6 * freq
    elif duty_percent is not None:
        duty = duty_percent / 100
    else:
        raise ValueError('a duty cycle or a pulse width is required')
    if not 0 <= duty <= 1:
        raise ValueError('duty cycle 0…100 %')
    k = int(round(duty * n))
    levels = [1000] * k + [-1000] * (n - k)
    return levels, int(freq), dict(kind='pwm', points=n, sample_rate=int(freq) * n, duty_percent=round(100 * k / n, 4),
                                   pulse_us=round(k / n / freq * 1e6, 4), step_percent=round(100 / n, 4))


def expr(freq, expression):
    """Waveform from a formula of phase x ∈ [0, 1): numpy (sin, cos, exp, abs, sqrt, where, minimum, maximum, sign, pi, e, mod);
    the result is clipped to −1…1 (= full swing). No Python built-ins — only these names."""
    import re
    import numpy as np
    if '__' in expression or re.search(r'[A-Za-z_)\]]\s*\.', expression) or len(expression) > 300:
        raise ValueError('formula: only numbers, x, functions from the list and + - * / ** ( ) , — no attributes')
    n = _n_for(freq)
    x = np.arange(n) / n
    names = {k: getattr(np, k) for k in ('sin', 'cos', 'tan', 'exp', 'log', 'abs', 'sqrt', 'where', 'minimum', 'maximum',
                                          'sign', 'pi', 'e', 'mod', 'floor', 'tanh', 'arctan')}
    names['x'] = x
    y = eval(compile(expression, '<expr>', 'eval'), {'__builtins__': {}}, names)
    y = np.broadcast_to(np.asarray(y, dtype=float), x.shape)
    if not np.all(np.isfinite(y)):
        raise ValueError('the formula did not produce a number (division by 0, log of a negative?)')
    clipped = int(np.sum(np.abs(y) > 1))
    levels = [int(round(v * 1000)) for v in np.clip(y, -1, 1)]
    return levels, int(freq), dict(kind='expr', expression=expression, points=n, sample_rate=int(freq) * n,
                                   clipped_points=clipped)


def points(freq, values, interpolate=False):
    """A custom period from a list of levels −1…1: as steps (each level is an equal share of the period) or with linear interpolation."""
    import numpy as np
    v = np.clip(np.asarray(values, dtype=float), -1, 1)
    if len(v) < 2:
        raise ValueError('≥ 2 levels are required')
    n = _n_for(freq)
    if len(v) > n:
        raise ValueError('more levels than period points (%d)' % n)
    if interpolate:
        y = np.interp(np.arange(n) / n * len(v), np.arange(len(v) + 1), np.append(v, v[0]))
    else:
        y = v[(np.arange(n) * len(v)) // n]
    return [int(round(a * 1000)) for a in y], int(freq), dict(kind='points', points=n, sample_rate=int(freq) * n,
                                                             levels=len(v), interpolate=interpolate)


def _nmea(body):
    x = 0
    for ch in body.encode():
        x ^= ch
    return '$%s*%02X\r\n' % (body, x)


def _nmea_angle(v, lat):
    a = abs(v)
    deg = int(a)
    minutes = (a - deg) * 60
    return ('%02d%09.6f' if lat else '%03d%09.6f') % (deg, minutes), ('N' if v >= 0 else 'S') if lat else ('E' if v >= 0 else 'W')


def gps(lat=50.450123, lon=30.523456, alt_m=172.3, sats=8, speed_kmh=5.9, course=90.0, utc='123456', date='261026'):
    """GPS receiver: $GPGGA and $GPRMC (NMEA 0183, 9600 8N1) with valid checksums."""
    la, ns = _nmea_angle(lat, True)
    lo, ew = _nmea_angle(lon, False)
    gga = _nmea('GPGGA,%s.00,%s,%s,%s,%s,1,%02d,0.9,%.1f,M,0.0,M,,' % (utc, la, ns, lo, ew, sats, alt_m))
    rmc = _nmea('GPRMC,%s.00,A,%s,%s,%s,%s,%.2f,%.1f,%s,,,A' % (utc, la, ns, lo, ew, speed_kmh / 1.852, course, date))
    text = gga + rmc
    levels, freq, inf = uart(text, 9600, idle_bits=20)
    inf.update(device='gps', sentences=[gga.strip(), rmc.strip()])
    return levels, freq, inf


def pzem004t(volts=230.1, amps=1.234, watts=283.9, wh=12345, hz=50.0, pf=0.98, addr=0xF8):
    """PZEM-004T v3: request "addr 04 0000 000A" and a reply with 10 registers (Modbus RTU 9600 8N1, CRC-16)."""
    regs = [int(round(volts * 10))]
    i = int(round(amps * 1000))
    p = int(round(watts * 10))
    regs += [i & 0xFFFF, i >> 16, p & 0xFFFF, p >> 16, wh & 0xFFFF, wh >> 16, int(round(hz * 10)), int(round(pf * 100)), 0]
    req = [addr, 0x04, 0x00, 0x00, 0x00, 0x0A]
    ans = [addr, 0x04, 0x14] + [x for r in regs for x in (r >> 8 & 0xFF, r & 0xFF)]
    out = []
    for f in (req, ans):
        c = crc16_modbus(f)
        out += f + [c & 0xFF, c >> 8]
    levels, freq, inf = uart(bytes(out), 9600, idle_bits=20)
    inf.update(device='pzem004t', frame=' '.join('%02X' % b for b in out))
    return levels, freq, inf
