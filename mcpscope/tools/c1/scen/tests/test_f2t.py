"""F2-T on the app model (c1model.c: the real lanecal.c, lanecal_calc.c, rxcal.c): calibration of lane zeros and gains LANECAL
(0x0013) — capture from the lane stream, check by a repeat measurement, section 2 written the same way as RXCAL; applying it (Ch-019) —
FAST comparator thresholds per place 0x0460… (place → lane 0x0108) at every level and hysteresis, the PC corrects the frame by section 2
(GET_CAPS lane_cal); refusals — nothing is written, generator off, CH1 coarse. Does not touch the device."""
import json
import struct

import pytest

from mcpscope.tools.c1.scen import f2frame as F, model as M, scenarios as S
from mcpscope.tools.l1 import link as L
from test_f14e import RXW, boot, cal_file, disk, disk_set, parse, rxsec, sec  # noqa: F401

LANECAL = 0x0013
RATES = (850000, 950000, 1000000)
ORDER = (0, 4, 1, 5, 2, 6, 3, 7)                     # c1model.c lane_order: place → lane
# lane zeros and gains as on the device (F2-T, 1000 MSa/s): places → lanes by ORDER
PLACE_OFF = (0.2, 0.9, 13.1, -1.6, -5.4, -5.6, 0.6, -2.1)
PLACE_GPPM = (1600, -3000, -17000, 15500, 19800, -9400, 0, -7500)
BUS_OFF = [0.0] * 8
BUS_GPPM = [0] * 8
for _p, _b in enumerate(ORDER):
    BUS_OFF[_b], BUS_GPPM[_b] = PLACE_OFF[_p], PLACE_GPPM[_p]


@pytest.fixture(scope='module')
def exe(tmp_path_factory):
    return M.build(cache=str(tmp_path_factory.mktemp('c1model')))


def rx_file():
    # Sh4: section 2 is tied to RXCAL (sections 8 and 1 of the exact rate) — the file needs both sections for every rate
    return cal_file([sec(1, 2, struct.pack('<I', r * 1000) + bytes([0] * 8 + [0, 3, 5, 0]) + bytes(16)) for r in RATES] +
                    [sec(8, 2, rxsec(r * 1000, [7] * 8, 0x01)) for r in RATES])


@pytest.fixture
def m(exe):
    link = M.ModelLink(exe=exe)
    link.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
    link.ctl(37, 1)
    f = rx_file()
    boot(link, f)
    disk_set(link, f)
    link.set_lane_errors(BUS_OFF, BUS_GPPM)
    o = link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert struct.unpack_from('<I', o)[0] == 1
    yield link
    link.close()


def status(m):
    o = m.request(LANECAL, bytes([0]))
    u = lambda k: struct.unpack_from('<I', o, k)[0]   # noqa: E731
    return dict(state=o[0], stage=o[1], ri=o[2], lane=o[3], write=o[5], apply=o[6], nfr=o[7], frames=u(8), id=u(12), ksps=u(16),
                order=list(o[20:28]), spread=[u(28 + 4 * i) for i in range(3)], gdev=[u(40 + 4 * i) for i in range(3)], clip=u(52))


def run(m, nfr=2, polls=100000):
    m.request(LANECAL, bytes([1, nfr]))
    r = m.ctl(63, *struct.pack('<I', polls))
    return status(m), r[4]


def safe_end(m):
    st = m.request(S.FPGA_STATUS)
    return st[130] == 0 and S.r16(m, 0x0300, 1)[0] == 0 and S.r16(m, 0x0A07, 1)[0] == 0


def buscorr(f):
    """Sections 2 of the file → {rate_hz: [(offset_q8, gain_q14)] × 8}."""
    res = {}
    for t, v, d in parse(f):
        if t == 2:
            rate = struct.unpack_from('<I', d, 8)[0]
            res[rate] = [struct.unpack_from('<hH', d, 12 + 4 * b) for b in range(8)]
    return res


def thr_now(m):
    b = S.r16(m, 0x0460, 32)
    return [b[2 * k] | (b[2 * k + 1] & 1) << 8 for k in range(16)]


def thr_want(m, sec=None):
    """Thresholds that should be set: design level/hysteresis, place coefficients by section (per lane) and the 0x0108 order."""
    lv, hy = S.r16(m, 0x0414, 3)[0], S.r16(m, 0x0414, 3)[2]
    order = list(S.r16(m, 0x0108, 8))
    return F.ref_blk.thr_regs(lv, hy, [sec[order[p]] for p in range(8)] if sec else None)


def fast_spread(m):
    """Untriggered FAST frame corrected on the PC by GET_CAPS lane_cal (raw without calibration): generator sine (CH1 index 7,
    span 130), noise ±2 (as on the device — without it the quantization spread of a lane's DC component shows as a whole code), place
    offsets of the FAST model — 0 (lane errors — CTL 46, by lane number)."""
    m.set_fast_lane_offsets([0] * 8)
    m.set_fast_signal(0, 65, 2, 1000370)
    m.request(S.GEN_SINE, bytes([1]))
    S.w16(m, 0x0300, [S.CH1_START])
    try:
        F.setup(m, 64, 1000, en=0, auto_w=0)
        f = F.fast_frame(m, mode=1)
        assert f['res'] == 0
        return F.lane_spread(F.pc_correct(F.data_of(m, f), F.buscorr_of(m)))
    finally:
        m.request(S.GEN_OFF)
        S.w16(m, 0x0300, [0])


def test_calibrate_write_apply(m):
    """Capture at 850/950/1000 from the lane stream, check (spread of corrected zeros ≤ 1 code, amplitudes ±0.3 %), file — the previous one
    with sections 2 at the end, place thresholds 0x0460… by the correction, the PC section in GET_CAPS; FAST frame corrected on the PC — lane zeros within a code."""
    st, busy = run(m)
    assert not busy and st['state'] == 2 and st['write'] == RXW['OK'] and st['apply'] == 1, st
    assert all(s <= 256 for s in st['spread']) and all(g <= 3000 for g in st['gdev']), st
    assert safe_end(m)
    d = disk(m)
    secs = parse(d['file'])
    assert [x[:2] for x in secs] == [(1, 2)] * 3 + [(8, 2)] * 3 + [(2, 1)] * 3        # other sections — byte for byte, in the former order
    assert secs[:6] == parse(rx_file())
    bc = buscorr(d['file'])
    assert sorted(bc) == [r * 1000 for r in RATES]
    # coefficients — towards the means: a lane with a larger gain gets G < 1, etc.
    for b in range(8):
        o8, g14 = bc[1000000000][b]
        assert abs(g14 / 16384 * (1 + BUS_GPPM[b] * 1e-6) - 1 - sum(BUS_GPPM) * 1e-6 / 8) < 0.002, (b, g14)
    # the section of the clock set last is applied: design place thresholds = thresholds by correction; GET_CAPS — the PC section
    ks = (S.tb_get(m)['clk0'] + 50) // 100
    assert thr_now(m) == thr_want(m, bc[ks * 1000]) and st['order'] == list(ORDER)
    lc = json.loads(m.request(S.GET_CAPS).decode())['lane_cal']
    assert lc['apply'] == 'applied' and [tuple(x) for x in lc['buscorr']] == bc[ks * 1000] and lc['th'] == thr_now(m)
    # level and hysteresis from the PC — thresholds recomputed (hook on writes to 0x0414/0x0416)
    S.w16(m, 0x0414, [150])
    S.w16(m, 0x0416, [30])
    assert thr_now(m) == thr_want(m, bc[ks * 1000]) and thr_now(m) != F.ref_blk.thr_regs(150, 30)
    sp, sd = fast_spread(m)                                  # FAST frame, PC correction: lane zeros
    assert sp <= 1.0, (sp, sd)


def test_raw_frame_spread_without_correction(m):
    """The same model without calibration: in a FAST frame the lane zero spread is as on the device (≈ 19 codes); place thresholds — without correction."""
    S.w16(m, 0x0414, [150])
    assert thr_now(m) == thr_want(m) and F.buscorr_of(m) is None
    sp, _ = fast_spread(m)
    assert sp > 15


def test_refused_without_rxcal(m, exe):
    """No section 8 for the clock (RXCAL not done): refusal at the first clock, file untouched, generator off, CH1 coarse."""
    f = cal_file([sec(1, 1, bytes(range(32)))])
    boot(m, f)
    disk_set(m, f)
    m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    st, busy = run(m)
    assert not busy and st['state'] == 3 and st['write'] == RXW['NONE'], st
    assert disk(m)['file'] == f and safe_end(m)


def test_lane_too_far_refused(m):
    """A lane with gain +30 % over the others — not an ADC lane mismatch: refusal, file untouched, correction as before (off)."""
    g = list(BUS_GPPM)
    g[3] = 300000
    m.set_lane_errors(BUS_OFF, g)
    before = disk(m)['file']
    st, busy = run(m)
    assert not busy and st['state'] == 3 and st['write'] == RXW['NONE'], st
    assert disk(m)['file'] == before and safe_end(m) and thr_now(m) == thr_want(m)


def test_low_battery_not_started(m):
    """Charge < 40 %: start rejected (E_STATE), nothing started."""
    m.ctl(27, 30)
    with pytest.raises(L.DeviceError):
        m.request(LANECAL, bytes([1]))
    st = status(m)
    assert st['state'] == 0 and st['frames'] == 0


def test_stop(m):
    """op 2 in the middle of capture: stopped, safe state, file untouched."""
    before = disk(m)['file']
    m.request(LANECAL, bytes([1, 2]))
    m.ctl(63, *struct.pack('<I', 5))
    m.request(LANECAL, bytes([2]))
    m.ctl(63, *struct.pack('<I', 10))
    st = status(m)
    assert st['state'] == 4 and st['write'] == RXW['NONE'] and disk(m)['file'] == before and safe_end(m)


def test_no_section_correction_off(m):
    """After calibration TB_SET to a clock without section 2 — thresholds without correction, "not calibrated"; back — by correction."""
    st, _ = run(m)
    assert st['state'] == 2
    sec = buscorr(disk(m)['file'])
    S.tb_set(m, 900000)
    assert thr_now(m) == thr_want(m) and status(m)['apply'] == 2 and F.buscorr_of(m) is None
    S.tb_set(m, 950000)
    assert thr_now(m) == thr_want(m, sec[950000000]) and status(m)['apply'] == 1


def test_stand_scenarios_on_model(m, tmp_path):
    """Bench scenarios: lanecal (LANECAL client) and f2_buscor (spread ≤ 1 code, hysteresis span/8, f2_hold) on the model."""
    from mcpscope.tools.c1.scen import callane as CL
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp_path))
    ctx.f2_lane_off = (0,) * 8               # lane errors — by lane number (CTL 46, fixture), not by place: as on the device
    ok, _ = S.arm(m, ctx)
    assert ok
    r = CL.s_lanecal(m, ctx, frames=2, poll_s=0)
    assert r.ok, [t for ok_, t in r.steps if not ok_]
    r = CL.s_f2_buscor(m, ctx)
    assert r.ok, [t for ok_, t in r.steps if not ok_]


def test_buscor_fails_without_calibration(m):
    """Without calibration (spread as on the device, thresholds without correction) f2_buscor — refusal (the scenario tells them apart)."""
    from mcpscope.tools.c1.scen import callane as CL
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None)
    ctx.f2_lane_off = (0,) * 8
    ok, _ = S.arm(m, ctx)
    assert ok
    r = CL.s_f2_buscor(m, ctx)
    assert r.ok is False


def test_drift_fails_check(m):
    """Lane 5 zero drifts by 1/4 code with every frame: pass 2 (check by a repeat measurement) sees spread > 1 code — refusal,
    file untouched, safe state."""
    m.ctl(64, 5, *struct.pack('<h', 4))
    before = disk(m)['file']
    st, busy = run(m)
    assert not busy and st['state'] == 3 and st['write'] == RXW['NONE'] and st['spread'][0] > 256, repr(st)
    assert disk(m)['file'] == before and safe_end(m)


def test_thresholds_after_load_and_two_channels(m):
    """Right after admission the place thresholds are written (without them there are no events: after loading "above" = 256); two channels (0x0107 bit 0) —
    thresholds without correction even with a section."""
    assert thr_now(m) == thr_want(m) and thr_now(m)[0] < 256
    st, _ = run(m)
    assert st['state'] == 2
    S.w16(m, 0x0107, [1])
    assert thr_now(m) == thr_want(m) and status(m)['apply'] == 2
    S.w16(m, 0x0107, [0])
    assert status(m)['apply'] == 1


def test_event_restored_when_readback_fails(m):
    """Review F2-T3: event enabled, after writing "disabled" the readback of 0x0400 shows bit 0 = 1 (refusal) — thresholds are not
    written, the event is restored with the same byte (before, it stayed disabled)."""
    S.w16(m, 0x0400, [0x31])
    th0 = thr_now(m)
    m.ctl(65, 2)                                  # 2 reads of 0x0400 with bit 0 = 1: the initial one (1 anyway) and the readback
    n0 = len(m.writes())
    S.w16(m, 0x0414, [140])
    w = [v for a, v in m.writes()[n0:] if a == 0x0400]
    assert w == [0x30, 0x31], w
    assert S.r16(m, 0x0400, 1)[0] == 0x31 and thr_now(m) == th0


def test_rxcal_refused_while_lanecal(m):
    """Review F2-T: while LANECAL runs, RXCAL — status only (op 0); start (op 1) and the rest — E_BUSY (shared generator, relays, clock)."""
    from test_f14e import RXCAL
    m.request(LANECAL, bytes([1, 2]))
    m.ctl(63, *struct.pack('<I', 5))
    assert status(m)['state'] == 1
    with pytest.raises(L.DeviceError) as e:
        m.request(RXCAL, bytes([1]))
    assert e.value.status == L.E_BUSY
    m.request(RXCAL, bytes([0]))
    m.request(LANECAL, bytes([2]))
    m.ctl(63, *struct.pack('<I', 10))
    assert status(m)['state'] == 4 and safe_end(m)


def test_thresholds_rewritten_with_event_off(m):
    """Review F2-T: place thresholds act byte by byte — with the event enabled (0x0400 bit 0) the app disables it for
    the duration of the 0x0460… write and enables it with the same byte; thresholds — by the new level."""
    S.w16(m, 0x0400, [1])
    n0 = len(m.writes())
    S.w16(m, 0x0414, [100])
    w = m.writes()[n0:]
    thr = [i for i, (a, _) in enumerate(w) if 0x0460 <= a <= 0x047F]
    ev = [(i, v) for i, (a, v) in enumerate(w) if a == 0x0400]
    assert thr and ev, w
    off = [i for i, v in ev if not v & 1]
    on = [i for i, v in ev if v & 1]
    assert off and on and max(off) < min(thr) and min(on) > max(thr), ev
    assert S.r16(m, 0x0400, 1)[0] == 1 and thr_now(m) == thr_want(m)


def test_lanecal_not_applied_after_rxcal_changed(m):
    """Section link: section 2 stores the RXCAL number and the duty cycle. After LANECAL — applied; a new RXCAL (other line positions → another
    number) leaves section 2 as it was — it is not applied as valid ("not calibrated", thresholds without correction), the reason is named."""
    st, _ = run(m)
    assert st['state'] == 2 and st['apply'] == 1
    S.tb_set(m, 950000)
    assert json.loads(m.request(S.GET_CAPS).decode())['lane_cal']['apply'] == 'applied'
    m.ctl(66, 1)
    m.set_fast_signal(0, 52, 2, 1000370)
    m.request(0x0012, bytes([1, 8, 1]))
    m.ctl(26, *struct.pack('<I', 200000))
    assert m.request(0x0012, bytes([0]))[0] == 2
    S.tb_set(m, 950000)
    lc = json.loads(m.request(S.GET_CAPS).decode())['lane_cal']
    assert lc['apply'] == 'not calibrated' and 'another receive calibration' in lc['why'], lc['why']
    assert thr_now(m) == thr_want(m)                                   # thresholds without correction


def test_series_arm_busy_while_lanecal(m):
    """Review P-9 B1a N2: while lane calibration runs (generator, CH1 relay, output — owned by it), SERIES_ARM — E_BUSY, the calibration is not
    disrupted and ends safely."""
    m.request(LANECAL, bytes([1, 2]))
    m.ctl(63, *struct.pack('<I', 5))
    with pytest.raises(L.DeviceError) as e:
        m.request(0x0240, struct.pack('<IIIBBBBIIII', 5, 64, 100, 1, 0, 0, 0, 0, 0, 0, 0))
    assert e.value.status == 7
    assert status(m)['state'] in (1, 2)
    m.request(LANECAL, bytes([2]))
    m.ctl(63, *struct.pack('<I', 10))
    assert safe_end(m)
