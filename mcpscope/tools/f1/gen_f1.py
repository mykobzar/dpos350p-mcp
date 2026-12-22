"""Vectors and expectations for the simulation bench of the OSNOVA (base) FPGA design (F1-A) — from the S1 reference (mcpscope/tools/c1/ref/s1ref.py) and the model
of the service part (mcpscope/tools/c1/sim/svcmodel.py). The C1 tools are only imported, not changed.

Vector file word (hex, 32 bits): [31:24] kind, [23:16] byte, [15:8] expected byte, [7:0] mask.
Kinds (as in tools/c1/sim/gen_vectors.py, plus our own):
  0 address byte · 1 data byte · 2 read (compared with the expectation by mask) · 3 end of exchange · 4 entering output for 5 us (P-E3)
  5 pause: {byte, exp.} — microseconds · 6 ADC clock: byte 0 — remove, 1 — apply (and wait for the clocks to start if exp. = 1)
  7 check of the power hold (pin 6) = byte · 8 strobe: 0 — S1 minimum of 2 SCLK cycles, 1 — slow 1 us, 2 — 51 ns
  15 end.
The expectation of each read is computed by the model: s1ref.BusState (address, auto-increment, ports, per the S1 spec) + svcmodel.Svc (service registers) with
the OSNOVA build identity (number 0xF104 — K1-G2; previously 0xF103 K1-G, 0xF102 K1-A, 0xF101, map 0x10, date, capability table per s1ref.Caps)."""
from __future__ import annotations

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
C1 = os.path.abspath(os.path.join(HERE, '..', 'c1'))
sys.path.insert(0, os.path.join(C1, 'ref'))
sys.path.insert(0, os.path.join(C1, 'sim'))
import s1ref as S  # noqa: E402
import svcmodel as M  # noqa: E402
import gen_vectors as GV  # noqa: E402

BUILD = 0xF104
DATE = 0x20261203
MAXMHZ = int(os.environ.get('OSNOVA_MAXMHZ', '100'))
OP = {'A': 0, 'W': 1, 'R': 2, 'I': 3, 'P': 4, 'WAIT': 5, 'CLK': 6, 'HOLD': 7, 'STB': 8, 'END': 15}


def caps(maxmhz=MAXMHZ) -> bytes:
    """S1 capability table for OSNOVA: kind 1, private part of version 1, generator 2 048 points, delay positions, header, counter,
    resolution 8 bits; no frame memory, segments, trigger or event sources."""
    return S.Caps(kind=S.KIND_BASE, part_ver=1, max_adc_mhz=maxmhz, common={'gen', 'dly_read', 'header', 'counter'},
                  gen_len_log2=11, widths={8}).to_bytes()


def svc(msps, **kw):
    return M.Svc(build=BUILD, map_ver=S.MAP_VERSION, date=DATE, msps=msps, caps=caps(), **kw)


def expected(seq, msps=950, noclock_caps_all=True, mask=None):
    """Expectations from the model. seq — [(kind, byte)]; kind 'CLK' changes the model clock (None — no clock)."""
    m = svc(msps, noclock_caps_all=noclock_caps_all)
    bus = S.BusState()
    out = []
    for k, b in seq:
        if k == 'A':
            bus.step(S.A, b)
            out.append((k, b, 0, 0))
        elif k == 'W':
            _, a, _ = bus.step(S.W, b)
            m.write(0, a, b)
            out.append((k, b, 0, 0))
        elif k == 'R':
            _, a, n = bus.step(S.R)
            v = m.read(0, a, n or 0)
            if a >= 0x0100 and a in S.RESET_VALUES:
                v = S.RESET_VALUES[a]           # the service part model does not know these registers — the reference value
            mk = 0xFF if mask is None else mask(a, n or 0)
            out.append((k, 0, v, mk))
        elif k == 'P':
            bus.step(S.PE1FALL)
            out.append((k, 0, 0, 0))
        elif k == 'CLK':
            m.msps = msps if b else None
            if b:
                m.starts += 1
            out.append((k, b, 1 if b else 0, 0))
        elif k == 'WAIT':
            out.append((k, b & 0xFF, b >> 8, 0))
        elif k in ('HOLD', 'STB'):
            out.append((k, b, 0, 0))
        else:
            out.append((k, 0, 0, 0))
    out.append(('END', 0, 0, 0))
    return out


def ex_rd(s, a, n):
    s += [('A', a >> 8), ('A', a & 0xFF), ('I', None)] + [('R', None)] * n


def ex_wr(s, a, data):
    s += [('A', a >> 8), ('A', a & 0xFF)] + [('W', x) for x in data] + [('I', None)]


def seq_exchange():
    """S1 test "exchange": the C1 scenario (gen_vectors.scenario — one- and two-byte address, broken address, auto-increment, ports and
    resetting their count, PE1 falling edge in the middle of an address, lock 0x006C, Pwr-5 non-0xA5), then the capability table (0x0030, 0x0040) and the reset values of our build."""
    s = list(GV.scenario())
    ex_rd(s, 0x0000, 1)
    ex_rd(s, 0x0030, 16)                     # capability table — the whole table (a series of 16 bytes does not pass through the port)
    ex_rd(s, 0x0040, 2)                      # 0x0040 table
    ex_rd(s, 0x0012, 3)                      # scope9 registers 0x0012…0x0014 — 0
    ex_rd(s, 0x0B01, 1)
    ex_rd(s, 0x0B03, 1)
    for a in sorted(S.RESET_VALUES):         # reset values (common part, as numbers) — one register at a time
        ex_rd(s, a, 1)
    ex_rd(s, 0x0001, 4)
    return s


def seq_noclock():
    """S1 test "no ADC clock: the whole no-clock behaviour": slow strobe only; read 0x0001, 0x006C, 0x0002, 0x0030…0x003F, 0x0040;
    write 0x006C (lock and release), 0x0003 non-0xA5; power-off 0xA5 — in a separate run (seq_poweroff)."""
    s = [('STB', 1)]
    ex_rd(s, 0x0001, 8)
    ex_rd(s, 0x006C, 8)
    ex_rd(s, 0x0002, 1)
    ex_rd(s, 0x0030, 16)
    ex_rd(s, 0x0040, 1)
    ex_wr(s, 0x006C, [1])
    ex_rd(s, 0x006C, 8)
    ex_rd(s, 0x0040, 1)
    ex_wr(s, 0x006C, [0])
    ex_rd(s, 0x006C, 8)
    for v in (0x00, 0x01, 0xFF, 0x5A):
        ex_wr(s, 0x0003, [v])
    s.append(('HOLD', 1))
    # a single address byte after a data byte — 0x00XX (per the S1 spec) and a PE1 falling edge in the middle of an address — the same without a clock
    s += [('A', 0x0B), ('I', None), ('P', None), ('A', 0x01), ('I', None), ('R', None)]
    ex_rd(s, 0x006C, 3)
    s += [('A', 0x00), ('A', 0x01), ('I', None), ('R', None), ('R', None), ('R', None)]
    return s


def seq_poweroff(fast):
    """Pwr-5: 0xA5 into 0x0003 powers off (with a fast strobe when the ADC clock is present, with a slow one without it)."""
    s = [('STB', 0 if fast else 1), ('HOLD', 1)]
    ex_wr(s, 0x0003, [0xA5])
    s += [('WAIT', 2), ('HOLD', 0)]
    return s


def seq_clkchg():
    """S1 "ADC clock appearing and disappearing in the middle of an exchange": write series with a fast strobe with bytes 00 03 A5 6C 01 into
    test registers (if the OSC decoder accepted fast bytes, they would form address 0x0003 / 0x006C and a write of 0xA5 / 1);
    the ADC clock is removed and applied in the middle of the series; after that — a slow exchange: hold is present, the lock is not set, the registers are read."""
    s = [('STB', 0)]
    pat = [0x00, 0x03, 0xA5, 0x00, 0x6C, 0x01, 0x0B, 0x02, 0xA5, 0x0B, 0x00, 0x01]
    for k in range(6):
        s += [('A', 0x00), ('A', 0x20)]
        for i, x in enumerate(pat):
            if i % 4 == 0:
                s += [('A', 0x00), ('A', 0x20)]
            s.append(('W', x))
            if k in (1, 3) and i == 5:
                s += [('CLKX', 0)]                   # the clock disappeared in the middle of a series (no wait)
            if k in (2, 4) and i == 7:
                s += [('CLKX', 1)]                   # the clock appeared in the middle of a series
        s.append(('I', None))
    s += [('CLK', 1), ('STB', 1), ('HOLD', 1)]
    ex_rd(s, 0x006C, 8)                              # bit 2 of byte 6 — the lock is not set
    ex_rd(s, 0x0B00, 1)
    return s


def write_hex(path, ex):
    with open(path, 'w') as f:
        for k, b, e, m in ex:
            if k == 'CLKX':
                k, e = 'CLK', 0                      # without waiting for the start
            f.write(f'{OP[k]:02x}{b & 0xFF:02x}{e & 0xFF:02x}{m & 0xFF:02x}\n')


def expected_clkchg(seq, msps):
    """In the middle of the series the clock changes: the model does not predict the outcome of bytes during a clock change (per the S1 spec "an exchange in progress may be
    lost"), so expectations are only for the slow exchange at the end; hold and lock are checked separately."""
    out = []
    tail = None
    for i, (k, b) in enumerate(seq):
        if k == 'CLK' and b == 1 and tail is None and i > 0 and seq[i - 1][0] == 'I':
            tail = i
    head = [(('CLKX' if k == 'CLKX' else k), (b or 0), 0, 0) for k, b in seq[:tail]]
    head = [(k if k != 'CLKX' else 'CLKX', b, 0, 0) for k, b, _, _ in head]
    m = svc(msps)
    bus = S.BusState()
    rest = []
    for k, b in seq[tail:]:
        if k == 'A':
            bus.step(S.A, b); rest.append((k, b, 0, 0))
        elif k == 'R':
            _, a, n = bus.step(S.R)
            v = m.read(0, a, n or 0)
            mk = 0xFF
            if a == 0x006C and (n or 0) % 8 in (6, 7):
                mk = 0x04 if (n or 0) % 8 == 6 else 0x00     # byte 6: only bit 2 (lock); button/arming depend on time
            rest.append((k, 0, v, mk))
        elif k == 'CLK':
            rest.append((k, b, 1, 0))
        elif k in ('HOLD', 'STB'):
            rest.append((k, b, 0, 0))
        else:
            rest.append((k, 0, 0, 0))
    rest.append(('END', 0, 0, 0))
    return [(k if k != 'CLKX' else 'CLKX', b, e, mm) for k, b, e, mm in head] + rest


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('outdir')
    ap.add_argument('--msps', type=int, default=950)
    a = ap.parse_args()
    os.makedirs(a.outdir, exist_ok=True)
    info = {}
    ex = expected(seq_exchange(), msps=a.msps)
    write_hex(os.path.join(a.outdir, 'vec_exchange.hex'), ex)
    info['exchange'] = sum(1 for x in ex if x[0] == 'R')
    ex = expected(seq_noclock(), msps=None)
    write_hex(os.path.join(a.outdir, 'vec_noclock.hex'), ex)
    info['noclock'] = sum(1 for x in ex if x[0] == 'R')
    write_hex(os.path.join(a.outdir, 'vec_off_fast.hex'), expected(seq_poweroff(True), msps=a.msps))
    write_hex(os.path.join(a.outdir, 'vec_off_slow.hex'), expected(seq_poweroff(False), msps=None))
    ex = expected_clkchg(seq_clkchg(), a.msps)
    write_hex(os.path.join(a.outdir, 'vec_clkchg.hex'), ex)
    info['clkchg'] = sum(1 for x in ex if x[0] == 'R')
    info['caps'] = caps().hex()
    json.dump(info, open(os.path.join(a.outdir, 'vec_info.json'), 'w'))
    print(json.dumps(info))


if __name__ == '__main__':
    main()
