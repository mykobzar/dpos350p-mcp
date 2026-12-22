"""patch/plugin/decode.c (the device's shared decoder code) — built with the PC gcc, checked with synthetic signals."""
import ctypes
import os
import subprocess

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SRC = os.path.join(ROOT, 'patch', 'plugin', 'decode.c')

(EV_UART, EV_START, EV_RESTART, EV_STOP, EV_ADDR, EV_DATA, EV_SPI, EV_IR, EV_IR_REPEAT, EV_OW_RESET, EV_OW_BYTE, EV_LED, EV_DHT,
 EV_MIDI, EV_DMX_BREAK, EV_DMX_SLOT, EV_MB, EV_CAN, EV_CAN_DATA, EV_OOK, EV_PS2, EV_SWD, EV_SWD_RESET) = range(1, 24)
IR_NEC, IR_SAMSUNG, IR_SONY, IR_RC5 = range(1, 5)
DF_FRAME, DF_NACK, DF_CUT, DF_CHECK = 1, 2, 4, 8


class Line(ctypes.Structure):
    _fields_ = [('t', ctypes.POINTER(ctypes.c_uint32)), ('n', ctypes.c_uint32), ('level0', ctypes.c_uint8)]


class Event(ctypes.Structure):
    _fields_ = [('start', ctypes.c_uint32), ('end', ctypes.c_uint32), ('kind', ctypes.c_uint8), ('line', ctypes.c_uint8),
                ('flags', ctypes.c_uint8), ('pad', ctypes.c_uint8), ('data', ctypes.c_uint32), ('aux', ctypes.c_uint32)]


class Out(ctypes.Structure):
    _fields_ = [('ev', ctypes.POINTER(Event)), ('n', ctypes.c_uint32), ('max', ctypes.c_uint32)]


@pytest.fixture(scope='module')
def lib(tmp_path_factory):
    so = str(tmp_path_factory.mktemp('dec') / 'libdecode.so')
    subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC', '-o', so, SRC], check=True)
    return ctypes.CDLL(so)


def line(levels):
    """A list of levels per sample → Line (transitions)."""
    t = [i for i in range(1, len(levels)) if levels[i] != levels[i - 1]]
    arr = (ctypes.c_uint32 * max(len(t), 1))(*t)
    ln = Line(arr, len(t), levels[0])
    ln._keep = arr
    return ln


def run(fn, *args, n=0):
    ev = (Event * 4096)()
    o = Out(ev, 0, 4096)
    fn(*args, n, ctypes.byref(o))
    return [ev[i] for i in range(o.n)]


def uart_wave(data, bit, idle=1, gap=3):
    lv = [idle] * (bit * gap)
    for b in data:
        frame = [1 - idle] + [((b >> k) & 1) ^ (1 - idle) for k in range(8)] + [idle]
        for x in frame:
            lv += [x] * bit
        lv += [idle] * (bit * gap)
    return lv


def test_uart_115200_autobaud(lib):
    fs = 1_000_000                                        # 8.68 samples per bit
    msg = b'Hello, DPOS! 0x55 \x00\xff'
    lv = []
    bit = fs / 115200
    t = 0.0
    lv = [1] * 30
    for b in msg:                                          # fractional bit length, as in real life
        frame = [0] + [(b >> k) & 1 for k in range(8)] + [1, 1]
        for x in frame:
            t += bit
            lv += [x] * (int(t) - len(lv) + 30) if int(t) + 30 > len(lv) else []
    lv += [1] * 40
    ln = line(lv)
    baud = ctypes.c_uint32()
    lib.dec_uart_bit.restype = ctypes.c_uint32
    b256 = lib.dec_uart_bit(ctypes.byref(ln), ctypes.c_uint64(fs * 1000), ctypes.byref(baud))
    assert baud.value == 115200
    ev = run(lib.dec_uart, ctypes.byref(ln), ctypes.c_uint8(0), ctypes.c_uint32(b256), 0, n=len(lv))
    assert bytes(e.data for e in ev) == msg and not any(e.flags for e in ev)


def test_uart_inverted_and_framing(lib):
    lv = uart_wave(b'AZ', 10, idle=0)
    ev = run(lib.dec_uart, ctypes.byref(line(lv)), ctypes.c_uint8(1), ctypes.c_uint32(10 * 256), 1, n=len(lv))
    assert bytes(e.data for e in ev) == b'AZ' and ev[0].line == 1
    bad = uart_wave(b'A', 10)
    stop = 10 * 3 + 9 * 10                                 # stop bit → 0
    bad[stop:stop + 10] = [0] * 10
    ev = run(lib.dec_uart, ctypes.byref(line(bad)), ctypes.c_uint8(0), ctypes.c_uint32(10 * 256), 0, n=len(bad))
    assert ev[0].flags & DF_FRAME


def i2c_wave(transactions, half=5):
    """[(addr, rw, [bytes], [acks])] → (scl, sda) per sample, with a repeated start between transactions without STOP for rw=1 after a write."""
    scl, sda = [1] * 20, [1] * 20

    def tick(bit):
        nonlocal scl, sda
        scl += [0] * half; sda += [sda[-1]] * half
        sda[-(half // 2):] = [bit] * (half // 2)          # SDA changes while SCL is low
        scl += [1] * half; sda += [bit] * half
    for k, (addr, rw, data, acks) in enumerate(transactions):
        if k and not transactions[k - 1][4:]:             # repeated start: SDA up while SCL is low, SCL up, SDA down
            scl += [0] * half; sda += [1] * half
            scl += [1] * half; sda += [1] * half
        sda += [0] * half; scl += [1] * half              # START: SDA down while SCL is high
        for byte, ack in zip([addr << 1 | rw] + data, acks):
            for i in range(7, -1, -1):
                tick(byte >> i & 1)
            tick(0 if ack else 1)
    scl += [0] * half; sda += [0] * half
    scl += [1] * half; sda += [0] * half
    sda += [1] * half; scl += [1] * half                  # STOP
    return scl, sda


def test_i2c_write_then_read(lib):
    scl, sda = i2c_wave([(0x76, 0, [0xF4], [1, 1]), (0x76, 1, [0x6E, 0x3A], [1, 1, 0])])
    ev = run(lib.dec_i2c, ctypes.byref(line(scl)), ctypes.byref(line(sda)), n=len(scl))
    kinds = [e.kind for e in ev]
    assert kinds == [EV_START, EV_ADDR, EV_DATA, EV_RESTART, EV_ADDR, EV_DATA, EV_DATA, EV_STOP]
    assert (ev[1].data, ev[1].aux) == (0x76, 0) and ev[2].data == 0xF4
    assert (ev[4].data, ev[4].aux) == (0x76, 1) and [ev[5].data, ev[6].data] == [0x6E, 0x3A]
    assert not ev[5].flags & DF_NACK and ev[6].flags & DF_NACK          # the last byte read is NACK


@pytest.mark.parametrize('mode', [0, 1, 2, 3])
def test_spi_modes_and_frames(lib, mode):
    cpol, cpha = mode >> 1, mode & 1
    half = 4
    sck, mosi = [cpol] * 10, [0] * 10
    frames = [[0x9F, 0x00, 0xA5], [0x03, 0x12]]
    for fi, fr in enumerate(frames):
        for byte in fr:
            for i in range(7, -1, -1):
                bit = byte >> i & 1
                if cpha == 0:                              # data before the first edge
                    sck += [cpol] * half; mosi += [bit] * half
                    sck += [1 - cpol] * half; mosi += [bit] * half
                else:                                      # data after the first edge
                    sck += [1 - cpol] * half; mosi += [bit] * half
                    sck += [cpol] * half; mosi += [bit] * half
        sck += [cpol] * 100; mosi += [0] * 100             # pause between frames
    ev = run(lib.dec_spi, ctypes.byref(line(sck)), ctypes.byref(line(mosi)), mode, 1, n=len(sck))
    assert [e.data for e in ev] == [0x9F, 0x00, 0xA5, 0x03, 0x12]
    assert [e.aux for e in ev] == [0, 0, 0, 1, 1]


def test_generator_uart_waveform_decodes(lib):
    """Generator waveform (dposlib.awg.uart) → the same device UART decoder → the original string; the period frequency is an integer."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    for text, baud in (('Hello DPOS!\r\n', 9600), ('0123456789', 115200), ('U', 300)):
        levels, freq, info = awg.uart(text, baud)
        assert len(levels) <= 2000 and freq * info['points'] == info['sample_rate']
        lv = [1 if v > 0 else 0 for v in levels] * 2           # two periods in a row, as the generator outputs
        ev = run(lib.dec_uart, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint32(info['samples_per_bit'] * 256), 0,
                 n=len(lv))
        assert bytes(e.data for e in ev if not e.flags).decode() == text * 2


@pytest.mark.parametrize('proto,addr,cmd,bits,want', [
    ('nec', 0x04, 0x08, 12, (IR_NEC, 32, 0x04 | 0xFB << 8 | 0x08 << 16 | 0xF7 << 24)),
    ('nec', 0x1234, 0x45, 12, (IR_NEC, 32, 0x1234 | 0x45 << 16 | 0xBA << 24)),
    ('samsung', 0x07, 0x02, 12, (IR_SAMSUNG, 32, 0x0707 | 0x02 << 16 | 0xFD << 24)),
    ('sony', 0x01, 0x15, 12, (IR_SONY, 12, 0x15 | 0x01 << 7)),
    ('sony', 0x1A, 0x15, 15, (IR_SONY, 15, 0x15 | 0x1A << 7)),
    ('sony', 0x1234, 0x15, 20, (IR_SONY, 20, 0x15 | 0x1234 << 7)),
    ('rc5', 0x05, 0x35, 12, (IR_RC5, 14, 0b11 << 12 | 0x05 << 6 | 0x35)),
])
@pytest.mark.parametrize('over', [1, 7])
def test_ir_generator_waveforms_decode(lib, proto, addr, cmd, bits, want, over):
    """Generator waveform (dposlib.awg.ir) → the device IR decoder; over — how many times higher the scope sample rate is."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.ir(proto, addr, cmd, bits)
    lv = ([1] * 100 + [1 if v > 0 else 0 for v in levels]) * 2           # idle before the message: the record start does not cut it
    lv = [v for v in lv for _ in range(over)]
    ev = run(lib.dec_ir, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(info['sample_rate'] * over * 1000), n=len(lv))
    assert [(e.kind, e.aux & 0xff, e.aux >> 8, e.data, e.flags) for e in ev] == [(EV_IR, want[0], want[1], want[2], 0)] * 2


def test_ir_nec_repeat_and_inverted_input(lib):
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.ir('nec', 0x04, 0x08, repeat=True)
    for pol in (1, 0):                                     # 0: inverted input (idle low) — polarity detected automatically
        lv = [pol if v > 0 else 1 - pol for v in [1] * 100 + levels]
        ev = run(lib.dec_ir, ctypes.byref(line(lv)), ctypes.c_uint8(1), ctypes.c_uint64(info['sample_rate'] * 1000), n=len(lv))
        assert [e.kind for e in ev] == [EV_IR, EV_IR_REPEAT] and ev[0].data & 0xff == 4 and ev[0].line == 1


def test_ir_frame_with_cut_pauses(lib):
    """A device window with a whole message: pauses at the edges cut, the longest interval is the 9 ms start (on the device 2026-10-25)."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.ir('nec', 0x04, 0x08)
    body = [1 if v > 0 else 0 for v in levels][:int(69e-3 * info['sample_rate'])]
    for pol in (1, 0):
        lv = [pol if v else 1 - pol for v in [1] * 40 + body + [1] * 40]
        ev = run(lib.dec_ir, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(info['sample_rate'] * 1000), n=len(lv))
        assert [(e.kind, e.data & 0xff, e.data >> 16 & 0xff) for e in ev] == [(EV_IR, 4, 8)]


def awg_lines(levels, sample_rate, over, idle):
    """Generator period ×2 (with idle before it), over — how many times higher the scope sample rate is."""
    lv = ([idle] * 50 + [1 if v > 0 else 0 for v in levels]) * 2
    return [v for v in lv for _ in range(over)], sample_rate * over * 1000


@pytest.mark.parametrize('over', [1, 5])
def test_onewire_generator(lib, over):
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.onewire()
    lv, fs = awg_lines(levels, info['sample_rate'], over, 1)
    ev = run(lib.dec_onewire, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    want = [(EV_OW_RESET, 0, 1)] + [(EV_OW_BYTE, int(b, 16), i) for i, b in enumerate(info['bytes'])]
    assert [(e.kind, e.data, e.aux) for e in ev] == want * 2 and not any(e.flags for e in ev)
    levels, freq, info = awg.onewire([0xCC, 0x44], presence=False)
    lv, fs = awg_lines(levels, info['sample_rate'], over, 1)
    ev = run(lib.dec_onewire, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    assert [(e.kind, e.data, e.aux) for e in ev][:3] == [(EV_OW_RESET, 0, 0), (EV_OW_BYTE, 0xCC, 0), (EV_OW_BYTE, 0x44, 1)]


@pytest.mark.parametrize('over', [1, 4])
def test_ws2812_generator(lib, over):
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    colors = [0xFF0000, 0x00FF00, 0x0000FF, 0x123456]
    levels, freq, info = awg.ws2812(colors)
    lv, fs = awg_lines(levels, info['sample_rate'], over, 0)
    ev = run(lib.dec_ws2812, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    grb = [(c >> 8 & 0xff) << 16 | (c >> 16 & 0xff) << 8 | c & 0xff for c in colors]
    assert [(e.kind, e.data, e.aux, e.flags) for e in ev] == [(EV_LED, g, i, 0) for i, g in enumerate(grb)] * 2


@pytest.mark.parametrize('model,rh,t', [('dht22', 45.6, 23.4), ('dht22', 99.9, -12.5), ('dht11', 45, 23)])
def test_dht_generator(lib, model, rh, t):
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.dht(rh, t, model)
    lv, fs = awg_lines(levels, info['sample_rate'], 3, 1)
    ev = run(lib.dec_dht, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    b = awg.dht_bytes(rh, t, model)
    assert [(e.kind, e.data, e.aux, e.flags) for e in ev] == [(EV_DHT, b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3], b[4], 0)] * 2


def awg_mod():
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    return awg


def test_midi_messages(lib):
    awg = awg_mod()
    levels, freq, info = awg.midi()
    lv, fs = awg_lines(levels, info['sample_rate'], 3, 1)
    ln = line(lv)
    bytes_ = run(lib.dec_uart, ctypes.byref(ln), ctypes.c_uint8(0), ctypes.c_uint32(int(fs / 1000 / 31250 * 256)), 0, n=len(lv))
    ev = (Event * 64)()
    o = Out(ev, 0, 64)
    lib.dec_midi(bytes_ and (Event * len(bytes_))(*bytes_), len(bytes_), ctypes.c_uint8(0), ctypes.byref(o))
    got = [(ev[i].data, ev[i].aux) for i in range(o.n)]
    assert got == [(0x643C90, 2), (0x644090, 2 | 1 << 8), (0x003C80, 2), (0x05C0, 1), (0xF8, 0)] * 2


def test_dmx_packet(lib):
    awg = awg_mod()
    levels, freq, info = awg.dmx()
    lv, fs = awg_lines(levels, info['sample_rate'], 4, 1)
    ev = run(lib.dec_dmx, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    want = [(EV_DMX_BREAK, 0, 0)] + [(EV_DMX_SLOT, v, i) for i, v in enumerate([0] + info['values'])]
    assert [(e.kind, e.data, e.aux) for e in ev] == want * 2 and not any(e.flags for e in ev)


@pytest.mark.parametrize('parity,want_par', [('even', 2), (None, 0)])
def test_modbus_frames_and_parity(lib, parity, want_par):
    awg = awg_mod()
    levels, freq, info = awg.modbus(parity=parity)
    lv, fs = awg_lines(levels, info['sample_rate'], 5, 1)
    ev = (Event * 64)()
    o = Out(ev, 0, 64)
    baud = ctypes.c_uint32()
    lib.dec_modbus.restype = ctypes.c_int
    par = lib.dec_modbus(ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), len(lv), ctypes.byref(o), ctypes.byref(baud))
    assert par == want_par and baud.value == 9600
    got = [(ev[i].data & 0xff, ev[i].data >> 8 & 0xff, ev[i].data >> 16, ev[i].aux, ev[i].flags) for i in range(o.n)]
    assert got == [(1, 3, 8, 0x0A000000, 0), (1, 3, 25, 0x14, 0)] * 2


@pytest.mark.parametrize('rate,ext,cid,data,rtr', [
    (125000, False, 0x123, (0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88), False),
    (500000, True, 0x18DAF110, (0x02, 0x01, 0x0C), False),
    (250000, False, 0x7DF, (), True),
    (1000000, False, 0x000, (0x00, 0x00, 0xFF), False),     # stuffing: long runs of identical bits
])
def test_can_frames(lib, rate, ext, cid, data, rtr):
    awg = awg_mod()
    levels, freq, info = awg.can(cid, data, ext, rtr, rate)
    over = max(1, int(20 * rate / info['sample_rate']))        # ≥ 20 samples per bit at the scope
    lv, fs = awg_lines(levels, info['sample_rate'], over, 1)
    ev = (Event * 64)()
    o = Out(ev, 0, 64)
    r = ctypes.c_uint32()
    lib.dec_can(ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), len(lv), ctypes.byref(o), ctypes.byref(r))
    assert r.value == rate
    frames = [ev[i] for i in range(o.n) if ev[i].kind == EV_CAN]
    assert len(frames) == 2 and all((f.data, f.aux & 15, f.aux >> 4 & 1, f.aux >> 5 & 1, f.flags) == (cid, len(data), ext, rtr, 0)
                                    for f in frames)
    dat = [ev[i] for i in range(o.n) if ev[i].kind == EV_CAN_DATA]
    got = b''.join(d.data.to_bytes(4, 'big')[:d.aux & 0xff] for d in dat)
    assert got == bytes(data) * 2


def test_can_bad_crc_and_no_ack(lib):
    awg = awg_mod()
    levels, freq, info = awg.can(0x55, (1, 2), ack=False)
    lv, fs = awg_lines(levels, info['sample_rate'], 8, 1)
    ev = (Event * 64)()
    o = Out(ev, 0, 64)
    lib.dec_can(ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), len(lv), ctypes.byref(o), None)
    assert ev[0].kind == EV_CAN and ev[0].flags == DF_NACK


def test_ook_remote(lib):
    awg = awg_mod()
    levels, freq, info = awg.ook(0x5A5A5A, 24, 350)
    lv, fs = awg_lines(levels, info['sample_rate'], 2, 0)
    ev = run(lib.dec_ook, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
    assert ev and all((e.data, e.aux & 0xff) == (0x5A5A5A, 24) and abs((e.aux >> 8) - 350) < 30 for e in ev)


def ps2_wave(data, half=20):
    clk, dat = [1] * 50, [1] * 50
    for b in data:
        bits = [0] + [b >> k & 1 for k in range(8)] + [1 - bin(b).count('1') % 2] + [1]
        for v in bits:                                   # device: data changes while CLK is high, read on the falling edge
            clk += [1] * half; dat += [v] * half
            clk += [0] * half; dat += [v] * half
        clk += [1] * 200; dat += [1] * 200
    return clk, dat


def test_ps2_scan_codes(lib):
    codes = [0x1C, 0xF0, 0x1C, 0xE0, 0x75]                # A pressed, A released, arrow up
    clk, dat = ps2_wave(codes)
    fs = 1_000_000 * 1000                                 # 1 MS/s: half period 20 µs
    ev = run(lib.dec_ps2, ctypes.byref(line(clk)), ctypes.byref(line(dat)), ctypes.c_uint64(fs), n=len(clk))
    assert [(e.kind, e.data, e.flags) for e in ev] == [(EV_PS2, c, 0) for c in codes]
    clk, dat = ps2_wave([0x1C])
    i = 50 + 9 * 40 + 5                                   # parity bit corrupted
    dat[i:i + 30] = [1 - dat[i + 10]] * 30
    ev = run(lib.dec_ps2, ctypes.byref(line(clk)), ctypes.byref(line(dat)), ctypes.c_uint64(fs), n=len(clk))
    assert ev[0].flags & DF_CHECK


def swd_wave(transfers, half=4):
    """[(apndp, rnw, a, ack, value)] → (swclk, swdio): line reset, then requests; SWD reads and writes."""
    clk, dio = [0] * 20, [1] * 20

    def bit(v):
        clk.extend([0] * half); dio.extend([v] * half)
        clk.extend([1] * half); dio.extend([v] * half)     # read on the rising edge
    for _ in range(52):
        bit(1)
    bit(0); bit(0)
    for apndp, rnw, a, ack, value in transfers:
        a2, a3 = a >> 2 & 1, a >> 3 & 1
        for v in [1, apndp, rnw, a2, a3, (apndp + rnw + a2 + a3) & 1, 0, 1]:
            bit(v)
        bit(1)                                           # turnaround
        for k in range(3):
            bit(ack >> k & 1)
        if ack == 1:
            if not rnw:
                bit(1)
            for k in range(32):
                bit(value >> k & 1)
            bit(bin(value).count('1') & 1)
            if rnw:
                bit(1)
        else:
            bit(1)
        bit(0); bit(0)
    return clk, dio


def test_swd_transfers(lib):
    tr = [(0, 1, 0x0, 1, 0x2BA01477), (0, 0, 0x8, 1, 0x000000F0), (1, 1, 0xC, 1, 0x24770011), (1, 1, 0x0, 2, 0)]
    clk, dio = swd_wave(tr)
    ev = run(lib.dec_swd, ctypes.byref(line(clk)), ctypes.byref(line(dio)), ctypes.c_uint64(10**9), n=len(clk))
    assert ev[0].kind == EV_SWD_RESET
    got = [(e.aux & 2 and 1, e.aux >> 2 & 1, e.aux >> 1 & 0xc | 0, e.aux >> 8, e.data, e.flags) for e in ev[1:]]
    assert [(g[3], g[4]) for g in got] == [(1, 0x2BA01477), (1, 0xF0), (1, 0x24770011), (2, 0)]
    assert [e.flags for e in ev[1:]] == [0, 0, 0, DF_NACK]
    assert [(e.aux >> 1 & 1, e.aux >> 2 & 1, (e.aux >> 3 & 3) << 2) for e in ev[1:]] == [(t[0], t[1], t[2]) for t in tr]


def test_onewire_crc(lib):
    awg = awg_mod()
    rom = [0x28, 0xFF, 0x4C, 0x65, 0x0A, 0x00, 0x00]
    pad = [0x50, 0x05, 0x4B, 0x46, 0x7F, 0xFF, 0x0C, 0x10]
    for data, bad in (([0x33] + rom + [awg.crc8_maxim(rom)], 0), ([0x33] + rom + [awg.crc8_maxim(rom) ^ 1], 1),
                      ([0xCC, 0xBE] + pad + [awg.crc8_maxim(pad)], 0)):
        levels, freq, info = awg.onewire(data)
        lv, fs = awg_lines(levels, info['sample_rate'], 2, 1)
        ev = run(lib.dec_onewire, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs), n=len(lv))
        assert [bool(e.flags & DF_CHECK) for e in ev[:len(data) + 1]] == [False] * len(data) + [bool(bad)]


def test_awg_pwm_expr_points():
    awg = awg_mod()
    lv, f, info = awg.pwm(50, pulse_us=1500)                     # servo: 50 Hz, 1.5 ms
    assert f == 50 and info['points'] == 2000 and info['pulse_us'] == 1500.0 and lv.count(1000) == 150
    lv, f, info = awg.pwm(100000, duty_percent=33.3)
    assert info['points'] == 1250 and abs(info['duty_percent'] - 33.3) <= info['step_percent']
    lv, f, info = awg.expr(1000, 'sin(2*pi*x)')
    assert len(lv) == 2000 and max(lv) == 1000 and min(lv) == -1000 and info['clipped_points'] == 0
    with pytest.raises(Exception):
        awg.expr(1000, '__import__("os")')
    lv, f, info = awg.points(10, [0, 1, 0, -1])
    assert lv[:500] == [0] * 500 and lv[500:1000] == [1000] * 500
    lv, f, info = awg.points(10, [0, 1], interpolate=True)
    assert lv[0] == 0 and lv[1000] == 1000 and lv[500] == 500


def test_ccu_decode():
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib.client import Dpos
    w = {i: 0 for i in range(0, 0x60, 4)}
    w[0x000] = 1 << 31 | 1 << 28 | (21 - 1) << 8 | (2 - 1) << 4          # 24·21·2 = 1008 MHz
    w[0x020] = 1 << 31 | (25 - 1) << 8 | (2 - 1) << 4 | (3 - 1)          # 24·25·2/3 = 400 MHz
    w[0x028] = 1 << 31 | (25 - 1) << 8 | (2 - 1) << 4                     # 24·25·2/2 = 600 MHz
    w[0x050] = 2 << 16 | 2                                                # CPU from PLL_CPU, AXI = CPU/3
    w[0x054] = 3 << 12 | (3 - 1) << 6 | 0 << 4 | 1 << 8                  # AHB1 = 600/3 = 200, APB1 = /2
    r = Dpos.decode_ccu(w)
    assert (r['pll_cpu_mhz'], r['cpu_mhz'], r['axi_mhz'], r['pll_ddr_mhz'], r['pll_periph0_mhz']) == (1008, 1008, 336, 400, 600)
    assert (r['ahb1_mhz'], r['apb1_mhz']) == (200, 100)


@pytest.mark.parametrize('proto,addr,cmd,khz', [('nec', 0x04, 0x08, 38), ('sony', 0x01, 0x15, 40), ('rc5', 0x05, 0x35, 36)])
def test_ir_with_carrier(lib, proto, addr, cmd, khz):
    """A signal with a carrier (generator output via GEN_KEY, a photodiode on the probe): the analyzer extracts the envelope itself, the frequency is in aux."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib import awg
    levels, freq, info = awg.ir(proto, addr, cmd)
    env = [v <= 0 for v in [1] * 100 + levels]                # TSOP: a mark is the low level → carrier
    fs = 950000
    k = fs / info['sample_rate']
    lv = []
    for i in range(int(len(env) * k)):
        mark = env[int(i / k)]
        lv.append(1 if mark and (i * khz * 2000 // fs) % 2 == 0 else 0)
    ev = run(lib.dec_ir, ctypes.byref(line(lv)), ctypes.c_uint8(0), ctypes.c_uint64(fs * 1000), n=len(lv))
    ref = run(lib.dec_ir, ctypes.byref(line([1 if v > 0 else 0 for v in [1] * 100 + levels])), ctypes.c_uint8(0),
              ctypes.c_uint64(info['sample_rate'] * 1000), n=len(env))
    assert [(e.kind, e.aux & 0xffff, e.data) for e in ev] == [(e.kind, e.aux & 0xffff, e.data) for e in ref] and ev
    assert all(abs((e.aux >> 16) - khz) <= 1 for e in ev)


@pytest.mark.parametrize('proto,addr,cmd,bits', [('NEC', 0x04, 0x08, None), ('NEC', 0x1234, 0x45, None), ('Samsung', 0x07, 0x02, None),
                                                  ('Sony', 0x01, 0x15, 12), ('Sony', 0x1A, 0x15, 15), ('RC5', 0x05, 0x35, None),
                                                  ('RC5', 0x05, 0x45, None)])
def test_ir_data_is_inverse_of_fields(proto, addr, cmd, bits):
    """IR Send (dpos_ir_send): address / command → data as from the decoder; back — the same address and command."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'host'))
    from dposlib.client import Dpos
    p, nbits, data = Dpos.ir_data(proto, addr, cmd, bits)
    f = Dpos.ir_fields(data, p | nbits << 8, 0)
    assert f['protocol'] == proto and f['address'] == addr and f['command'] == (cmd & 0x3f if proto == 'RC5' else cmd)
