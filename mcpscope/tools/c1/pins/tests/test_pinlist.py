"""Our own list against the sources — each one separately (pin table; cst; package pinout; chain table)."""
import csv
import os
import re

from mcpscope.tools.c1.pins import pinlist as PL
from mcpscope.tools.c1.pins import snapshot as S

CST = os.path.join(PL.ROOT, PL.CST_PATH)


def test_counts_s0():
    P = PL.PINS
    assert len(P) == 148
    d = [p for p in P.values() if p.described]
    assert len(d) == 128                                                      # pin table: 128 ports
    assert sum(p.dir == PL.IN for p in d) == 72                               # 72 inputs
    assert sum(p.dir == PL.IO for p in d) == 11                               # 11 bidirectional
    assert sum(p.dir == PL.OUT for p in d) == 45                              # 45 outputs
    u = sorted(p.num for p in P.values() if not p.described)
    assert u == sorted([47, 67, 69, 91, 93, 113, 116, 139, 8, 10, 16, 17, 19, 20, 9, 21, 23, 172, 173, 174])   # undescribed pins


def test_s0_groups():
    """Rows of the pin table — direction by pin groups."""
    P = PL.PINS
    rng = lambda a, b: list(range(a, b + 1))                                  # noqa: E731
    adc = rng(49, 64) + rng(71, 86) + rng(96, 109) + [111, 112] + rng(118, 129) + rng(135, 138)
    assert len(adc) == 64 and all(P[n].dir == PL.IN and P[n].port.startswith('adc[') for n in adc)
    assert all(P[n].dir == PL.OUT for n in (48, 68, 70, 92, 94, 114, 117, 140))
    assert all(P[n].dir == PL.IO for n in rng(158, 165) + [169, 167, 166])
    assert P[168].dir == PL.IN
    outs = [14, 15, 24, 37, 38, 39, 35, 31, 25, 28, 29, 30, 33, 36, 11, 12, 6, 41, 26, 18, 27, 32] + rng(141, 153) + [156, 157]
    assert all(P[n].dir == PL.OUT for n in outs)
    assert all(P[n].dir == PL.IN for n in (7, 5, 4, 3, 42, 170, 171))
    assert P[5].pull == 'NONE' and all(P[n].pull == 'DOWN' for n in (42, 170, 171))
    assert all(P[n].drive == '16' for n in rng(158, 165) + [169, 167, 166])
    assert all(p.type == 'LVCMOS33' for p in P.values())


def test_against_cst():
    """Port ↔ pin and attributes — the same as in the repository cst (the cst itself is pinned by a checksum)."""
    assert PL.file_sha256(CST) == PL.CST_SHA256
    t = open(CST).read()
    loc = {m[0]: int(m[1]) for m in re.findall(r'IO_LOC "([^"]+)" (\d+);', t)}
    attrs = {m[0]: m[1] for m in re.findall(r'IO_PORT "([^"]+)" ([^;]*);', t)}
    by_port = {p.port: p for p in PL.PINS.values() if p.described}
    assert set(loc) == set(by_port) == set(attrs)
    for port, p in by_port.items():
        assert loc[port] == p.num, port
        a = attrs[port]
        assert 'IO_TYPE=LVCMOS33' in a
        m = re.search(r'DRIVE=(\d+)', a)
        assert (m.group(1) if m else None) == (p.drive if p.drive == '16' else None), port
        m = re.search(r'PULL_MODE=(\w+)', a)
        assert (m.group(1) if m else 'UP') == p.pull, port            # not set → UP by default (pin table)


def test_against_package_table():
    rows = list(csv.DictReader(open(os.path.join(PL.ROOT, 'dpos350p/ref/agent_work/fpga_research/eq176_pins.csv'))))
    io = {int(r['pin']) for r in rows if r['ball'].startswith('IO')}
    assert io == set(PL.PINS)
    cfg = {int(r['pin']): r['config_funcs'] for r in rows}
    for n, p in PL.PINS.items():
        if p.cfg:
            assert p.cfg.split('/')[0] in cfg[n] or (n in (16, 17, 19, 20, 9) and cfg[n]), (n, p.cfg, cfg[n])


def test_bsr_bits():
    """Chain bits: 144 pins (without JTAG), each with its own control bit; matches the stock pin analysis for the known ones."""
    P = PL.PINS
    seen = set()
    for n, p in P.items():
        if n in PL.JTAG_PINS:
            assert p.ctl is None
            continue
        assert 0 <= p.ctl < 544 and 0 <= p.dat < 544 and p.ctl not in seen
        seen.add(p.ctl)
    # PE3…PE0 166…169 — bits 505 507 509 511; pin 6 — bit 7 (control 6, the module reads it the same way, main.c:924-925)
    assert [P[n].dat for n in (166, 167, 168, 169)] == [505, 507, 509, 511]
    assert (P[6].ctl, P[6].dat) == (6, 7)
    assert (P[8].dat, P[8].ctl) == (11, 10)                                  # pin 8: data bit 11, control bit 10


def test_snapshot_lists():
    new, stock = S.LISTS['new'], S.LISTS['stock']
    assert len(new) == len(stock) == 144
    assert {n for n, e in new.items() if e != stock[n]} == {8, 10}           # the stock design drives the protection chip lines
    assert S.not_compared('new') == [] and S.not_compared('stock') == [8]
