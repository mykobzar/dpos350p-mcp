"""F1.4-R (corrected after the device: on BASE 0xF104 the 0x0A01 lane stream is taken before mcb_word — 0x0130 has no effect on it) on the app model (c1model.c: the real rxcal.c, rxcal_calc.c): the whole lane shift — the word boundary 0x0130 (early_mask)
is captured from the sine, written to section 8 of each frequency, applied at TB_SET; no convergence — refusal without a write. Does not access the
device. Sign: a lane late by a word gives δ = −8, bit 0x0130 shifts by +8 (mcb_word.v: ep ? r1 : r2)."""
import struct

from mcpscope.tools.c1.scen import scenarios as S
from test_f14e import RXW, disk, disk_set, exe, m, parse, rx_regs, run, status  # noqa: F401

# word boundaries of the unit (the set changes with frequency — as on the device K1-G2): words of the lane at 850 / 950 / 1000
# (in the model place 0 — lane 0, 0x0108 = 0 4 1 5 2 6 3 7: it is the reference and on word 0)
LATE = {1: (-1, -1, -1), 2: (0, 0, -1), 3: (-1, -1, -1), 4: (-1, -1, -1), 5: (0, -1, -1), 7: (-1, -1, -1)}
RATES = (850000, 950000, 1000000)


def set_late(m, tab):
    for ln in range(8):
        m.ctl(41, ln, *[x & 255 for x in tab.get(ln, (0, 0, 0))])


def masks(secs):
    return [struct.unpack('<I8sBBBB8s', x[2][8:])[3] for x in secs if x[:2] == (8, 2)]


def want(tab):
    return [sum(1 << ln for ln, w in tab.items() if w[i] == -1) for i in (0, 1, 2, 0)]      # Sh4: the fourth clock, 800 — word boundaries as at 850


def test_early_mask_taken_written_applied(m):
    """Capture: one mask per frequency (bit for lanes with δ = −8), values in section 8 and after TB_SET in 0x0130; recomputation gives zeros —
    a lane early by a word is not aligned (margin 0, the bit is not set)."""
    tab = dict(LATE)
    tab[6] = (1, 1, 1)                                  # lane 6 is early by a word: 0x0130 does not align it → "not calibrated"
    set_late(m, tab)
    disk_set(m, None)
    st, busy = run(m)
    assert not busy and st['state'] == 2, status(m)
    assert st['write'] == RXW['OK'] and st['apply'] == 1
    secs = parse(disk(m)['file'])
    assert masks(secs) == want(LATE)                    # lane 6 is not in the mask
    for i in range(4):
        marg = struct.unpack('<I8sBBBB8s', secs[i][2][8:])[6]
        assert marg[6] == 0 and all(marg[k] >= 16 for k in range(8) if k != 6)
    for rate, w in zip(RATES, want(LATE)):
        S.tb_set(m, rate)
        assert rx_regs(m)['early'] == w, (rate, rx_regs(m))
    assert status(m)['apply'] == 1
    S.tb_set(m, 900000)                                 # frequencies without a section — FPGA design reset values
    assert rx_regs(m)['early'] == 0


def test_early_mask_not_converging_refused(m):
    """0x0130 written, but the lane stream moved by a word (an FPGA design other than BASE: the bit acts on the stream): the repeated measurement did not match the first —
    calibration failure, nothing to disk, generator off, CH1 — the coarsest, reset values."""
    set_late(m, {3: (-1, -1, -1), 5: (-1, -1, -1)})   # lane 0 — the reference
    m.ctl(42, 0x20)                                     # the lane 5 bit changes the stream
    disk_set(m, None)
    st, busy = run(m)
    assert not busy and st['state'] == 3, st
    o = m.request(0x0012, bytes([0]))
    assert (o[1], o[3]) == (9, 5)                       # failure at the "whole shift" stage, lane 5
    d = disk(m)
    assert not d['main'] and not d['new'] and d['ops'] == 0
    assert m.request(S.FPGA_STATUS)[130] == 0 and S.r16(m, 0x0300, 1)[0] == 0
    assert rx_regs(m)['early'] == 0

