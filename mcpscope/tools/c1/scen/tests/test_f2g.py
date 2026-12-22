"""F2-Zh: observability of an RXCAL check failure (rxcal.c J_VER): frame fault count, background, choice, frame number, clock, lane choices, raw frame
via MEM_READ. App model (c1model.c, the real rxcal.c); the calibration criterion did not change (Ch-013 K2). No device needed."""
import struct

from mcpscope.tools.c1.scen.tests.test_f14e import exe, m, run, status, disk, RXCAL, RXW   # noqa: F401  (fixtures)
from mcpscope.tools.c1.scen import calrx


def test_check_failure_marks_lane_and_continues(m):
    """A weak zone of lane 2 (below the band threshold: visible only to the check) → the data check fails on lane 2 at every clock (P-3b): no stop,
    lane 2 is marked "not calibrated" at all clocks, the others are good, the file is written."""
    for e in (0, 1):
        m.ctl(43, 2, e, 40, 90, *struct.pack('<H', 1))          # 1/1000 faulty samples around the middle of the lane 2 travel
    st, _ = run(m, step=8, reps=1)
    assert st['state'] == 2 and st['write'] == RXW['OK']
    p = calrx.parse_status(m.request(RXCAL, bytes([0])))
    assert len(p['sections']) == 4
    for s in p['sections']:
        assert [ln['calibrated'] for ln in s['lanes']] == [l != 2 for l in range(8)] and not s['verified']
    assert '2(V)' in calrx.job_why(m)[0]


def test_no_diag_when_ok_or_running(m):
    st, _ = run(m)
    o = m.request(RXCAL, bytes([0]))
    assert st['state'] == 2 and o[98] == 0 and calrx.parse_status(o)['diag'] is None


def test_glitch_cells_by_fifo_cell_and_bit():
    """F2-Zh: fault "bit 7 dropped" on the falling slope of a sine in cell 10 of 32 — count by frame byte index mod 32 and by bit."""
    from mcpscope.tools.c1.scen import scenarios as S
    k = 90                                         # (16 + 90) % 32 == 10
    x = [0x7C + (k - n) for n in range(200)]       # falling slope through mid-scale, at place k — 0x7C
    bad = list(x)
    bad[k] |= 0x80
    g = S.glitch_cells([bad, x], hdr=16)
    assert g['frames'] == 2 and g['events'] == 1 and g['exceed'] >= 1 and g['by_mod'][10] == 1 and sum(g['by_mod']) == 1 and g['by_bit'][7] == 1
    assert S.glitch_cells([x])['events'] == 0


def test_no_stale_picks_from_previous_rate(m):
    """F2-Z (review of F2-Zh): failure at the second clock before the first lane choice — the state has no choices of the first clock (J.pk, J.dg_pkn
    are cleared at the start of the J_RATE clock)."""
    m.request(RXCAL, bytes([1, 8, 1]))
    for _ in range(200000):
        o = m.request(RXCAL, bytes([0]))
        if o[2] == 1 and o[1] in (2, 3):         # clock 1, stage J_RANGE or J_EDGE: no choices of this clock yet
            break
        assert o[0] == 1, 'calibration ended before the second clock'
        m.ctl(26, *struct.pack('<I', 1))
    else:
        raise AssertionError('the second clock did not start')
    m.ctl(27, 10)                                 # charge 10 % → refusal at the next step
    m.ctl(26, *struct.pack('<I', 1000))
    o = m.request(RXCAL, bytes([0]))
    assert o[0] == 3 and o[98] == 0              # refusal; no refusal data (lane choices) (F2-O: flag [98])
