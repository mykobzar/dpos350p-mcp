"""Exchange sequence for the simulation bench (tb_c1.v) and the expected read bytes — from the S1 reference (s1ref.BusState) and
the model of the service part (svcmodel.Svc). C1-A, item 2; the "exchange" row of the test list.

Covers the test-list row "exchange: one- and two-byte address, broken-off address, auto-increment, ports and resetting their count
by an address byte, PE1 falling in the middle of an address" and the power-off lock 0x006C (Pwr-4, bit 2 of signature byte 6).
File word (hex, 32 bits): [31:24] kind, [23:16] byte, [15:8] expected byte, [7:0] compare mask.
Kinds: 0 — address byte; 1 — data byte; 2 — read; 3 — end of exchange (D as inputs, PE3 = 0, PE2 = 0);
4 — enter streaming and leave per P-E3 (PE1 = 1 for 5 us, then 2.5 us wait); 15 — end.
FPGA design under test — scope9 (the predecessor of S1 part A): identity — its parameters (map version 1, USERCODE 0xC300,
date 0x20261108, CAPS 0); exchange mechanics — per S1."""
from __future__ import annotations

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'ref'))
import s1ref as S  # noqa: E402
import svcmodel as M  # noqa: E402

OP = {'A': 0, 'W': 1, 'R': 2, 'I': 3, 'P': 4, 'END': 15}


def scenario():
    """[(kind, byte)] — the scenario; expectations are computed by expected()."""
    s = []
    A = lambda b: s.append(('A', b))                       # noqa: E731
    Wd = lambda b: s.append(('W', b))                      # noqa: E731
    R = lambda n=1: s.extend([('R', None)] * n)            # noqa: E731
    I = lambda: s.append(('I', None))                      # noqa: E731
    P = lambda: s.append(('P', None))                      # noqa: E731

    def wr(a, data):
        A(a >> 8), A(a & 0xFF)
        for x in data:
            Wd(x)
        I()

    def rd(a, n):
        A(a >> 8), A(a & 0xFF)
        I()
        R(n)

    A(0x21), Wd(0x5A), I()                                 # first byte after load: a single address byte — 0x0021
    rd(0x0021, 1)
    wr(0x0020, [0x11, 0x22, 0x33, 0x44])                    # two address bytes, auto-increment, low byte first
    rd(0x0020, 4)
    wr(0x0020, [0x01]), A(0x22), Wd(0x77), I()               # a single byte after a data byte — 0x0022
    rd(0x0022, 1)
    A(0x0B), I(), A(0x23), Wd(0x99), I()                     # broken-off address: {0B, 23} — 0x0B23, not 0x0023
    rd(0x0023, 1)
    A(0x55), A(0x00), A(0x20), Wd(0x42), I()                 # three address bytes — the last two take effect
    rd(0x0020, 1)
    wr(0x0025, [0])                                          # reset the count of 0x0024
    wr(0x0024, [0xA0 + i for i in range(10)])                # port: all into 0x0024
    rd(0x0024, 3)
    rd(0x0025, 2)                                            # 10, 0 (high byte latch)
    wr(0x0022, [0x61, 0x62, 0x63, 0x64])                     # auto-increment up to port 0x0024 and stop there
    rd(0x0022, 3)
    rd(0x0025, 1)
    rd(0x006C, 3)                                            # signature port, then count reset by an address byte
    A(0x00), A(0x20), I()
    rd(0x006C, 9)                                            # again from byte 0; the ninth wraps around to "S"
    rd(0x0001, 2)
    rd(0x0001, 4)                                            # count reset of 0x0001
    A(0x0B), I(), P(), A(0x22), Wd(0x31), I()                # PE1 falls in the middle of an address: a single byte after — 0x0022
    rd(0x0022, 1)
    wr(0x006C, [1])                                          # Pwr-4: lock
    rd(0x006C, 8)
    rd(0x0B00, 1)
    wr(0x006C, [0])
    rd(0x006C, 8)
    rd(0x0010, 2)                                            # build number, low byte first
    rd(0x0018, 4)                                            # date
    for v in (0x00, 0x01, 0xFF):                             # Pwr-5: non-0xA5 in 0x0003 does not power off (the hold
        wr(0x0003, [v])                                      # is checked by the bench on the power_hold output)
    rd(0x0020, 4)
    return s


def expected(seq, build=0xC300, map_ver=1, date=0x20261108):
    svc = M.Svc(build=build, map_ver=map_ver, date=date, msps=950,
                caps=bytes(16))
    bus = S.BusState()
    out = []
    for k, b in seq:
        if k == 'A':
            bus.step(S.A, b)
            out.append((k, b, 0, 0))
        elif k == 'W':
            _, a, _ = bus.step(S.W, b)
            svc.write(0, a, b)
            out.append((k, b, 0, 0))
        elif k == 'R':
            _, a, n = bus.step(S.R)
            v = svc.read(0, a, n or 0)
            # scope9 ≠ S1 in one place of the signature: byte 5 of scope9 is CAPS[7:0] (s9_svc.v:88), in S1 it is 0; byte 7 is the
            # checksum, depends on byte 5. The bench does not compare these two bytes (the port mechanics is checked by the rest)
            m = 0x00 if a == 0x006C and (n or 0) % 8 in (5, 7) else 0xFF
            out.append((k, 0, v, m))
        elif k == 'P':
            bus.step(S.PE1FALL)
            out.append((k, 0, 0, 0))
        else:
            out.append((k, 0, 0, 0))
    out.append(('END', 0, 0, 0))
    return out


def write_hex(path):
    ex = expected(scenario())
    with open(path, 'w') as f:
        for k, b, e, m in ex:
            f.write(f'{OP[k]:02x}{b:02x}{e:02x}{m:02x}\n')
    return ex


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    a = ap.parse_args()
    ex = write_hex(a.out)
    print(f'{len(ex)} words, reads {sum(1 for x in ex if x[0] == "R")}')
