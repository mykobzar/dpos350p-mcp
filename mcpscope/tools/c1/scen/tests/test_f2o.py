"""F2-O: step K3 of the Ch-013 method (lane clocks, port 0x0104 / 0x0118+n) in the device program and section 1 "timing" of the calibration file.

  - pure computation in rxcal_calc.c (ctypes): a K3 round (step sign, clamping, line edge, converged lanes), mean of pairs without outliers, section 1 —
    file assembly and readback;
  - app model (c1model.c with the lane clock delay as a parameter: per-unit spread in ps, step 29 ps, step sign, a lane where
    the step has no effect, stream noise): K3 converges (residual ≤ 1 step by the device measure and by the model truth), section 1 is written and applied after
    TB_SET, no section — reset values; the "wrong-direction step" mutant and a lane with no step effect are caught, the result names the lane; K2 after K3 sees
    the shifted band (K4); f2_lanes on the fraction (threshold 0.1) fails before K3 and passes after.
  - F2-O3 (device F2-O): the K3 measure combines the lane-vs-reference differences by tone (not frame δ) — the ±p1/2 edge of the generator shift does not throw lanes off;
    the lane phase on tone 1 beyond time (device lane 7) enters neither K3 nor f2_lanes (the measure is time by the measuring tone), shown only.
Does not touch the device or the ESP module."""
import ctypes as C
import struct

import pytest

from mcpscope.tools.c1.scen import calrx, f2frame as F, model as M, scenarios as S
from test_f14e import RXW, boot, cal_file, calc, disk, disk_set, exe, parse, rxsec, sec  # noqa: F401

RATES = (850000, 950000, 1000000)
C0 = (78, 84, 84, 79, 77, 74, 72, 62)              # CLK_DLY of FAST build 0xF2E6 (fast.v), model reset values
STEP_PS = 29
SKEW = {6: 500, 4: -250, 5: 270, 1: 120}           # ps: lane 6 is late (like the device before F2-N), 4 and 5 — as in review D2; 1 — 4 steps
U16 = 65536.0


def tap(ksps):
    return STEP_PS * 1e-12 * ksps * 1e3 * 10        # step in ADC samples


# ---------------------------------------------------------------- pure computation
def k3_round(calc, e, use, t, pos):
    st = (C.c_int32 * 8)()
    tg, oor = C.c_int32(), C.c_uint32()
    conv = calc.rxcal_k3_round((C.c_int32 * 8)(*e), use, t, (C.c_uint8 * 8)(*pos), st, C.byref(tg), C.byref(oor))
    return conv, list(st), tg.value, oor.value


def test_k3_round_sign_clamp_edge(calc):
    """A lane is late (fraction > median) → "earlier" steps (< 0), round(d/step) of them; within 1 step — converged, no steps; more than
    24 per round — clamped; a position outside 0…127 — clamped to the edge and the lane goes to oor; lanes outside use are not touched."""
    calc.rxcal_k3_round.restype = C.c_uint32
    t = 1901                                        # 29 ps at 1000 MSa/s, Q16
    e = [0, 0, 0, 0, -10 * t, 17 * t + 100, 30 * t, t]
    conv, st, tg, oor = k3_round(calc, e, 0xFF, t, [64, 64, 64, 64, 64, 64, 64, 120])
    assert tg == 0 and conv == 0x8F
    assert st == [0, 0, 0, 0, 10, -17, -24, 0] and oor == 0
    conv, st, tg, oor = k3_round(calc, [0, 0, 0, 0, 0, 0, -20 * t, 0], 0xFF, t, [0, 0, 0, 0, 0, 0, 120, 0])
    assert st[6] == 7 and oor == 0x40                # +20 needed from 120: up to the edge 127
    conv, st, tg, oor = k3_round(calc, [0, 0, 0, 0, 0, 0, 20 * t, 0], 0xBF, t, [64] * 8)
    assert st[6] == 0 and not conv >> 6 & 1          # lane 6 not in use


def test_k3_mean_outliers(calc):
    """Mean of pairs without outliers farther than 0.5 sample from the median; fewer than half good — refusal ("frames disagree")."""
    v = [int(x * U16) for x in (0.10, 0.12, 0.08, 0.11, 4.0, -3.0)]
    m = C.c_int32()
    assert calc.rxcal_k3_mean((C.c_int32 * 6)(*v), 6, C.byref(m)) == 0 and abs(m.value / U16 - 0.1025) < 1e-3
    v = [int(x * U16) for x in (0.1, 2.0, -2.0, 3.5)]
    assert calc.rxcal_k3_mean((C.c_int32 * 4)(*v), 4, C.byref(m)) == -1


def k3_frame(fs, ts, slot, d0, seed, lf_rad=0.0, g2=1.0):
    """A lane frame of form K3 (like the model and the device): tone 1 (23/2048·CLK1, lane phase lf_rad beyond time) and the measuring tone (449/2048·CLK1,
    gain g2), harmonics 2, 3 of the measuring tone, DAC images C ± f, 2C ± f (amplitude f/f′), noise 1 code; δ = d0 samples."""
    import math
    import numpy as np
    clk1, n = 100000000, 12272
    f1, f2 = clk1 * 23 / 2048, clk1 * 449 / 2048
    rng = np.random.default_rng(seed)
    t = (ts * 16 + 8 * np.arange(n) + slot + d0) / fs
    w = 2 * math.pi * t
    a2 = 104 / 3 * g2
    y = 52 / 3 * np.sin(w * f1 + lf_rad) + a2 * (np.sin(w * f2) + 0.02 * np.sin(2 * w * f2) + 0.01 * np.sin(3 * w * f2))
    for mm in (1, 2):
        y += a2 * (f2 / (mm * clk1 - f2) * np.sin(w * (mm * clk1 - f2)) + f2 / (mm * clk1 + f2) * np.sin(w * (mm * clk1 + f2)))
    return np.clip(np.round(128 + y + rng.normal(0, 1, n)), 0, 255).astype(np.uint8)


def tone2_phase(calc, x, ts, slot, rd):
    clk1 = 100000000
    d1, d2 = C.c_int32(), C.c_int32()
    r = calc.rxcal_tone2_phase(x.ctypes.data_as(C.POINTER(C.c_uint8)), len(x), C.c_uint64(ts), slot, C.c_uint64(clk1 * 23),
                               C.c_uint64(clk1 * 449), C.c_uint64(rd), C.byref(d1), C.byref(d2))
    return r, d1.value, d2.value


def test_tone2_rel_unwraps_differences_not_frames(calc):
    """K3 measure (F2-O3): lane-vs-reference difference per tone, whole periods of the measuring tone — by tone 1. A lane at ±8…±32 samples
    (whole words and more than half a period of the measuring tone) — no period error; ≤ 0.05 sample (3 σ of a pair) with noise 1 code, DAC images, harmonics,
    measuring tone at 0.39 (device). Generator shift from the mark at the ±p1/2 edge (lane and reference on different sides — the device case at 850,
    with the former measure the fraction was off by 2.6 samples) — the same accuracy. Tone 1 phase of the lane beyond time — in lf, rel does not see it.
    Forms without a tone — refusal."""
    import math
    import numpy as np
    clk1 = 100000000
    calc.rxcal_tone2_rel.restype = C.c_int32
    for fs, rd in ((850e6, 2048 * 850000000), (949999970.0, 20480 * 94999997), (1e9, 2048 * 1000000000)):
        f1, f2 = clk1 * 23 / 2048, clk1 * 449 / 2048
        p1, p2 = fs / f1, fs / f2
        P1, P2 = int(rd * 65536 // (clk1 * 23)), int(rd * 65536 // (clk1 * 449))
        for seed, (a0, d0) in enumerate(((0.0, 0.43), (3.1, -0.71), (-5.0, 8.2), (11.0, -8.3), (p1 / 2 - 3, 8.21), (-p1 / 2 + 3, -8.3),
                                         (p1 / 2 - 0.2, 0.37), (100.0, 16.4), (-200.0, -15.9), (7.0, 24.3), (-7.0, -31.6))):
            rng = np.random.default_rng(seed)
            ts, slot = int(rng.integers(1, 1 << 30)), seed % 8
            lf = 0.02 if seed % 2 else 0.0                      # rad: 0.02 at 1.12 MHz ≈ 2.4 samples at 850 (tone 1: σ of a pair ≈ 0.25)
            r0, d1r, d2r = tone2_phase(calc, k3_frame(fs, ts, 0, a0, 100 + seed, g2=0.39), ts, 0, rd)
            ts2 = ts + int(rng.integers(1000, 100000))
            r1, d1, d2 = tone2_phase(calc, k3_frame(fs, ts2, slot, a0 + d0, seed, lf_rad=lf, g2=0.39), ts2, slot, rd)
            assert r0 == 0 and r1 == 0
            lfo = C.c_int32()
            rel = calc.rxcal_tone2_rel(d1, d2, d1r, d2r, P1, P2, C.byref(lfo)) / U16
            assert abs(rel - d0) <= 0.05, (fs, a0, d0, rel)                     # σ of a pair ≈ 0.016 (measuring tone 13 codes)
            assert abs(lfo.value / U16 - lf / (2 * math.pi * f1) * fs) <= 1.0, (fs, lf, lfo.value / U16)    # 4 σ of a pair
    r, _, _ = tone2_phase(calc, np.full(12272, 128, np.uint8), 1, 0, 2048 * 1000000000)
    assert r == -1


def tsec(rate_hz, dly, rot=0, dn=3, dd=5, mask=0, tflags=0):
    return struct.pack('<I8sBBBB5HBBI', rate_hz, bytes(dly), rot, dn, dd, 0, 0, 0, 0, 0, 0, mask, tflags, 0)


class TSec(C.Structure):
    _fields_ = [('rate_hz', C.c_uint32), ('dly', C.c_uint8 * 8), ('rot', C.c_uint8), ('duty_num', C.c_uint8), ('duty_den', C.c_uint8),
                ('channels', C.c_uint8), ('pclk', C.c_uint16 * 5), ('cal_mask', C.c_uint8), ('tflags', C.c_uint8), ('res1', C.c_uint32)]


def test_timing_section_build_and_get(calc):
    """Section 1 (32 bytes): the former section 1 of the same rate is replaced, of another rate — byte for byte; the new one reads back via
    rxcal_tsec_get only at the exact rate. Version 2 (F2-O): mask of lanes calibrated by K3, and the "mask present" flag; a version 1 section —
    no mask (flag 0), even if bytes 26–27 are non-zero."""
    old = cal_file([sec(1, 1, tsec(1000000000, [1] * 8)), sec(1, 1, tsec(500000000, [2] * 8, mask=0x5A, tflags=1)), sec(9, 1, bytes(range(16)))])
    t = TSec(1000000000, (C.c_uint8 * 8)(*range(40, 48)), 0, 3, 5)
    t.cal_mask, t.tflags = 0xBF, 1
    out, n = C.create_string_buffer(65536), C.c_uint32()
    r8 = rxsec(1000000000, [5] * 8, 0)
    assert calc.rxcal_file_build_t(C.create_string_buffer(old, len(old)), len(old), (C.c_uint32 * 4)(*cal_sid()), M.MODEL_BUILD,
                                   r8, 1, C.byref(t), 1, out, 65536, C.byref(n)) == 0
    f = out.raw[:n.value]
    s = parse(f)
    assert s[:2] == parse(old)[1:] and [x[:2] for x in s[2:]] == [(8, 2), (1, 2)]
    assert s[3][2][8:] == tsec(1000000000, range(40, 48), mask=0xBF, tflags=1)
    g = TSec()
    calc.rxcal_tsec_get.restype = C.c_uint32
    assert calc.rxcal_tsec_get(f, len(f), 1000000000, C.byref(g)) == 1 and list(g.dly) == list(range(40, 48))
    assert (g.cal_mask, g.tflags) == (0xBF, 1)
    assert calc.rxcal_tsec_get(f, len(f), 500000000, C.byref(g)) == 1 and (g.cal_mask, g.tflags) == (0, 0)   # version 1
    assert calc.rxcal_tsec_get(f, len(f), 950000000, C.byref(g)) == 0
    assert [calc.rxcal_duty_code(a, b) for a, b in ((4, 4), (5, 3), (3, 5), (0, 0), (5, 5))] == [0, 1, 2, -1, -1]


def cal_sid():
    from test_f14e import SID
    return SID


# ---------------------------------------------------------------- app model
@pytest.fixture
def m(exe):
    link = M.ModelLink(exe=exe)
    link.ctl(23, 0, 0, 0, 1)
    link.ctl(21, 0, 30, 0)                          # the data line does not move the sampling point
    for ln in range(8):
        link.ctl(20, ln, 0)
    link.ctl(37, 1)
    o = link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert struct.unpack_from('<I', o)[0] == 1
    yield link
    link.close()


def model_setup(m, skew=SKEW, sign=1, stuck=0, noise10=10):
    for ln, v in skew.items():
        m.ctl(44, ln, *struct.pack('<h', v))
    m.ctl(45, sign & 255, STEP_PS, stuck, noise10)
    disk_set(m, None)


def regs(m):
    o = m.ctl(33)
    return dict(edge=o[0], early=o[1], pos=list(o[2:10]), line=list(o[10:18]), cpos=list(o[18:26]), creal=list(o[26:34]))


def run(m, pairs=8, step=8, reps=1):
    m.request(0x0012, bytes([1, step, reps, 0, pairs]))
    r = m.ctl(26, *struct.pack('<I', 1000000))
    assert not r[4]
    from mcpscope.tools.c1.scen import calrx as CX
    st = CX.parse_status(m.request(0x0012, bytes([0])))
    st['why'] = CX.job_why(m)[0]
    return st


def true_resid_ps(skew, creal):
    t = [skew.get(ln, 0) + (creal[ln] - C0[ln]) * STEP_PS for ln in range(8)]
    med = sorted(t)[3:5]
    return [x - sum(med) / 2 for x in t]


def tsecs(f):
    return {struct.unpack_from('<I', x[2], 8)[0]: struct.unpack_from('<8B', x[2], 12) for x in parse(f) if x[:2] == (1, 2)}


def tmasks(f):
    return {struct.unpack_from('<I', x[2], 8)[0]: tuple(x[2][34:36]) for x in parse(f) if x[:2] == (1, 2)}


def test_k3_converges_written_applied(m):
    """Per-unit spread 500 / −250 / 270 / 120 ps, stream noise ±1 code: at three clocks all lanes converge (fraction by the measure ≤ 1 step, model
    truth ≤ 2 steps — tolerance 1 step + measure noise), positions ≈ 72 − 17, 77 + 9, 74 − 9; section 1 per rate = state positions; after TB_SET —
    positions of the rate's section, at a rate without a section — the design reset values; result "all lanes calibrated"."""
    model_setup(m)
    st = run(m)
    assert st['state'] == 2 and st['write'] == RXW['OK'] and 'all lanes calibrated' in st['why'], st['why']
    ts = tsecs(disk(m)['file'])
    assert sorted(ts) == sorted([r * 1000 for r in RATES] + [800000000])
    assert set(tmasks(disk(m)['file']).values()) == {(0xFF, 1)}
    for r, k in zip(RATES, st['k3']):
        assert k['state'] == 1 and k['bad'] == 0 and 1 <= k['rounds'] <= 60, k
        assert all(abs(e) <= tap(r) + 0.005 for e in k['e']), (r, k['e'], tap(r))
        assert list(ts[r * 1000]) == k['dly'] and k['rot'] == 0 and k['duty'] == '3/5'
        assert abs(k['dly'][6] - (72 - 500 / STEP_PS)) <= 2 and abs(k['dly'][4] - (77 + 250 / STEP_PS)) <= 2, k['dly']
        assert abs(k['dly'][5] - (74 - 270 / STEP_PS)) <= 2 and abs(k['dly'][1] - (84 - 120 / STEP_PS)) <= 2 and k['spread'] <= 0.5
    for r in RATES:
        S.tb_set(m, r)
        g = regs(m)
        assert g['cpos'] == list(ts[r * 1000]) and st['k3'][RATES.index(r)]['dly'] == g['cpos']
        res = true_resid_ps(SKEW, g['creal'])
        assert max(abs(x) for x in res) <= 1.2 * STEP_PS, (r, res)     # Ch-013: residual ≤ 1 step (+ noise of the K3 tone measure, σ ≈ 0.1 step)
    S.tb_set(m, 900000)
    assert regs(m)['cpos'] == list(C0)


LF_URAD = {7: 1256, 3: -800}                       # µrad on tone 1: lane 7 "later" by ≈ 0.18 sample (1 GSa/s), lane 3 earlier — like device F2-O


def test_k3_device_f2o_case(m):
    """Device case F2-O: measuring tone at 0.39 (generator filter), phase of lanes 7 and 3 on tone 1 beyond time, lanes 1, 4, 7
    one word earlier (at 950/1000 also lane 5), generator shift from the mark −374.4 samples — at 850 the "one word" lanes and the reference are on different
    sides of the ±p1/2 edge (378.4). K3 at all clocks converges all lanes (by model truth ≤ 1.2 steps: the measure is time, tone 1 phase does not enter),
    the state holds the tone 1 time beyond time per lane (lane 7 ≈ +0.18·fs/1 GHz)."""
    model_setup(m)
    for ln, v in LF_URAD.items():
        m.ctl(47, ln, *struct.pack('<h', v))
    for ln in (1, 4, 7):
        m.ctl(41, ln, 0xFF, 0xFF, 0xFF)
    m.ctl(41, 5, 0, 0xFF, 0xFF)
    m.ctl(48, *struct.pack('<Hi', 390, -37440))
    st = run(m)
    assert st['state'] == 2 and st['write'] == RXW['OK'] and all(k['bad'] == 0 for k in st['k3'][:3]), st['why']   # Sh4: the device case — at 850…1000; at 800 the model does not reproduce the case (not checked)
    for r, k in zip(RATES, st['k3']):
        assert k['state'] == 1 and k['bad'] == 0, (r, k)
        assert abs(k['lf'][7] - 0.178 * r / 1e6) <= 0.3 and abs(k['lf'][3] + 0.113 * r / 1e6) <= 0.3, (r, k['lf'])
        S.tb_set(m, r)
        res = true_resid_ps(SKEW, regs(m)['creal'])
        assert max(abs(x) for x in res) <= 1.2 * STEP_PS, (r, res)


def test_k3_timing_from_boot_file_applied(m):
    """Section 1 from the loader file: after TB_SET at its rate — section positions and section 0x0102/0x0101; rates without a section —
    the design reset values both for lane clocks and for 0x0101/0x0102 (F2-O2: not leftovers of the previous rate's section); a section with duty cycle
    0/0 ("default") — 0x0101 to its reset value."""
    f = cal_file([sec(1, 1, tsec(950000000, [60, 61, 62, 63, 64, 65, 66, 67], rot=5, dn=5, dd=3)),
                  sec(1, 1, tsec(900000000, list(C0), rot=0, dn=0, dd=0))], sid=cal_sid())
    boot(m, f)
    m.ctl(28, 1, *struct.pack('<4I', *cal_sid()))
    S.tb_set(m, 950000)
    g = m.ctl(33)
    assert list(g[18:26]) == [60, 61, 62, 63, 64, 65, 66, 67] and (g[34], g[35]) == (1, 5)    # 0x0101 = 1 — 5/3, 0x0102 = 5
    S.tb_set(m, 1000000)
    g = m.ctl(33)
    assert list(g[18:26]) == list(C0) and (g[34], g[35]) == (2, 0)                             # reset: 3/5, shift 0
    S.tb_set(m, 950000)
    S.tb_set(m, 900000)
    g = m.ctl(33)
    assert (g[34], g[35]) == (2, 0)                                                            # 0/0 — reset, not 5/3 of the 950 section


def test_k3_wrong_sign_refused(m):
    """Mutant "wrong-direction step" (bit 7 decreases the delay): the fraction grows for all moved lanes — calibration refusal, nothing to disk."""
    model_setup(m, sign=-1)
    st = run(m)
    assert st['state'] == 3 and st['stage'] == 10 and 'do not bring the lanes closer' in st['why'], st['why']
    assert disk(m)['ops'] == 0 and st['write'] == RXW['NONE']


def test_k3_stuck_lane_named(m):
    """Lane 6, where the step moves the counter but not the delay: "not calibrated by K3" (step has no effect), clock — reset value;
    the others converge; the result line and the state name the lane at every rate."""
    model_setup(m, stuck=0x40)
    st = run(m)
    assert st['state'] == 2 and st['write'] == RXW['OK'], st['why']
    for r, k in zip(RATES, st['k3']):
        assert k['state'] == 2 and k['bad'] == 0x40 and k['why'][6] == 3 and k['dly'][6] == C0[6], k
        assert '%d: 6(K3)' % r in st['why'] or ('%d:' % r in st['why'] and '6(K3)' in st['why']), st['why']
    assert 'NOT calibrated lanes' in st['why']
    assert set(tmasks(disk(m)['file']).values()) == {(0xBF, 1)}             # section 1 version 2: lane 6 not calibrated by K3
    S.tb_set(m, 950000)
    assert calrx.parse_status(m.request(0x0012, bytes([0])))['timing_apply']['mask'] == 0xBF


def test_k3_out_of_range_lane(m):
    """A lane needs a position outside 0…127 (3 ns late): "not calibrated by K3" (line edge), the others converge."""
    model_setup(m, skew={2: 3000})
    st = run(m)
    assert st['state'] == 2
    for k in st['k3'][:3]:
        assert k['bad'] == 0x04 and k['why'][2] == 2 and k['dly'][2] == C0[2], k


def test_k2_starts_from_reset_clocks(m):
    """Every ADC clock starts with lane clocks at reset values (CLK_DLY of the build), whatever was set before: clocks shifted
    before RXCAL (as after applying the former timing section), and clocks shifted by K3 of the previous ADC clock. The check is at the moment
    of the first K2 of every clock (stage "edge"): 0x0118+n = CLK_DLY. An old calibration file with sections 1 for all three clocks — TB_SET
    at the start of a clock applies them (non-reset clocks), RXCAL itself must reset them. F2-O2: the same for the 0x0102 shift and the 0x0101 duty cycle —
    in the old file's sections shift 3 and 5/3, at the start of K2 of every clock — 0 and 3/5 (reset), and the same in the new sections."""
    model_setup(m, skew={6: 500, 2: -200})
    old = [(c + 9) & 127 for c in C0]
    boot(m, cal_file([sec(1, 2, tsec(r * 1000, old, rot=3, dn=5, dd=3, mask=0xFF, tflags=1)) for r in RATES], sid=cal_sid()))
    m.ctl(28, 1, *struct.pack('<4I', *cal_sid()))
    S.tb_set(m, 850000)
    g = m.ctl(33)
    assert list(g[18:26]) == old and (g[34], g[35]) == (1, 3)  # the old file's section applied: clocks, 5/3, shift 3
    S.w16(m, 0x0104, [0x80 | 2] * 20 + [0x05] * 9)            # lane 2 later by 20, lane 5 earlier by 9
    assert regs(m)['cpos'][2] == old[2] + 20 and regs(m)['cpos'][5] == old[5] - 9
    m.request(0x0012, bytes([1, 8, 1, 0, 8]))
    seen = {}
    for _ in range(200000):
        r = m.ctl(26, *struct.pack('<I', 1))
        o = m.request(0x0012, bytes([0]))
        if o[1] in (3, 4) and o[2] not in seen:                    # stage "edge"/"position", ADC clock o[2] — the first K2
            g = m.ctl(33)
            seen[o[2]] = (list(g[18:26]), g[34], g[35])
        if not r[4]:
            break
    assert sorted(seen) == [0, 1, 2, 3]
    for ri, c in seen.items():
        assert c == (list(C0), 2, 0), (RATES[ri], c)
    st = calrx.parse_status(m.request(0x0012, bytes([0])))
    assert st['state'] == 2 and all(k['rot'] == 0 and k['duty'] == '3/5' for k in st['k3']), st['k3']


def test_k4_band_follows_clock(m):
    """K2 after K3 (K4): the data fault band of lane 6 moves with its clock one to one (in the model the band is in the "effective"
    line: line + clock shift). Band 0…60 on both edges (more than half of the positions is not allowed — K2 would take it for background). The first K2
    (reset clock) chooses 95; K3 shifts the lane 6 clock by ≈ −24 (700 ps) — the former choice would be ≈ 11 from the band; K2
    must choose again with a margin ≥ 16 in the effective line (model: 107, margin 23)."""
    model_setup(m, skew={6: 700})
    m.ctl(36, 6, 0, 0, 60, 30)
    m.ctl(36, 6, 1, 0, 60, 30)
    st = run(m)
    assert st['state'] == 2, st['why']
    for r, s, k in zip(RATES, st['sections'], st['k3']):
        sh = k['dly'][6] - C0[6]
        p = s['lanes'][6]['pos']
        assert sh <= -20 and s['lanes'][6]['calibrated'], (r, sh)
        assert (p + sh) - 60 >= 16 and s['lanes'][6]['margin'] >= 16, (r, p, sh, s['lanes'][6])


# ---------------------------------------------------------------- f2_lanes on the fraction (FAST)
@pytest.fixture
def fast(exe):
    link = M.ModelLink(exe=exe, caps=M.CAPS_FAST)
    link.ctl(23, 0, 0, 0, 1)
    link.ctl(21, 0, 30, 0)
    for ln in range(8):
        link.ctl(20, ln, 0)
    link.ctl(37, 1)
    link.ctl(66, 1)                                     # Sh4: FAST frame — generator sine (the K5 word is checked in the app)
    link.set_fast_signal(0, 52, 2, 1000370)
    yield link
    link.close()


def test_f2_lanes_frac_check_before_and_after_k3(fast):
    """f2_lanes (8 FAST frames): with a spread of lane clocks the place fraction > 0.1 — refusal; after RXCAL with K3 and TB_SET — all places ≤ 0.1."""
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None)
    ok, _ = S.arm(fast, ctx)
    assert ok
    model_setup(fast, noise10=5)
    for ln, v in LF_URAD.items():                       # F2-O3: lane phase on tone 1 (device) — it must not be in the place measure
        fast.ctl(47, ln, *struct.pack('<h', v))
    fast.ctl(48, *struct.pack('<Hi', 390, 0))
    S.tb_set(fast, 1000000)
    r = S.ALL['f2_lanes'](fast, ctx)
    assert not r.ok and max(abs(x) for x in r.data['frac']) > 0.3, r.data['frac']
    fast.set_fast_signal(0, 52, 2, 1000370)             # Sh4: f2_lanes (form K3) changed the signal — sine again for the K5 word
    st = run(fast, pairs=4)
    assert st['state'] == 2, st['why']
    S.tb_set(fast, 1000000)
    r = S.ALL['f2_lanes'](fast, ctx)
    assert r.ok, ([t for ok_, t in r.steps if not ok_], r.data['frac'])
    assert max(abs(x) for x in r.data['frac']) <= F.FRAC_MAX
    order = r.data['order']                             # shown: tone 1 beyond the place time — lane 7 ≈ +0.2, lane 3 ≈ −0.13
    # F2-T (review of 0xF2EC, item 4): lf depends on the tone phase in 8 frames, and the phase — on model time (number of bus accesses before the frames):
    # +2…3 accesses in the threshold recomputation gave lane 7 0.305 / 0.193, lane 3 −0.066 on the same data — display tolerance 0.12, not 0.06
    assert abs(r.data['lf'][order.index(7)] - 0.2) <= 0.12 and abs(r.data['lf'][order.index(3)] + 0.127) <= 0.12, r.data['lf']


def test_rxcal_at_given_duty_written_applied_and_back(m):
    """F2-U5: RXCAL started with byte 5 = 1 — at every clock capture at 4/4 (0x0101 = 0 from the first K2), sections 1 of all rates — 4/4,
    TB_SET sets 4/4; RXCAL without byte 5 — the reset value 3/5 again both in the sections and after TB_SET. 5/3 (2) and codes > 3 — refusal without starting."""
    model_setup(m, skew={6: 300})
    for bad in (2, 4, 255):
        with pytest.raises(Exception):
            m.request(0x0012, bytes([1, 8, 1, 0, 8, bad]))
        assert calrx.parse_status(m.request(0x0012, bytes([0])))['state'] != 1
    m.request(0x0012, bytes([1, 8, 1, 0, 8, 1]))
    seen = {}
    for _ in range(200000):
        r = m.ctl(26, *struct.pack('<I', 1))
        o = m.request(0x0012, bytes([0]))
        if o[1] in (3, 4) and o[2] not in seen:
            seen[o[2]] = m.ctl(33)[34]
        if not r[4]:
            break
    assert seen == {0: 0, 1: 0, 2: 0, 3: 0}, seen
    st = calrx.parse_status(m.request(0x0012, bytes([0])))
    assert st['state'] == 2 and st['write'] == RXW['OK'] and all(k['duty'] == '4/4' for k in st['k3']), (st['why'], st['k3'])
    assert calrx.job_why(m)[1]['job_duty'] == 0
    duties = {struct.unpack_from('<I', x[2], 8)[0]: tuple(x[2][21:23]) for x in parse(disk(m)['file']) if x[:2] == (1, 2)}
    assert duties == {r * 1000: (4, 4) for r in RATES + (800000,)}, duties
    for r in RATES:
        S.tb_set(m, r)
        assert m.ctl(33)[34] == 0
    st = run(m)                                    # without byte 5: reset value — job_duty shows it (review F2-U5), not −1
    assert st['state'] == 2 and all(k['duty'] == '3/5' for k in st['k3']), st['k3']
    assert calrx.job_why(m)[1]['job_duty'] == 2
    duties = {struct.unpack_from('<I', x[2], 8)[0]: tuple(x[2][21:23]) for x in parse(disk(m)['file']) if x[:2] == (1, 2)}
    assert duties == {r * 1000: (3, 5) for r in RATES + (800000,)}, duties
    S.tb_set(m, 1000000)
    assert m.ctl(33)[34] == 2


class CapsIn(C.Structure):
    _fields_ = [(n, C.c_char_p) for n in ('apply', 'why', 'timing', 'twhy', 'job', 'job_why')] + \
               [(n, C.c_uint32) for n in ('cmd', 'rate_ksps', 'write', 'disk_write')] + [(n, C.c_int) for n in ('timing_mask', 'job_duty', 'ver_wrong', 'ver_span')]


def test_caps_block_worst_case_fits_and_is_json(calc):
    """Review F2-U5: the rx_cal GET_CAPS block with worst-case data (three texts of 400 bytes with quotes, \\, control and non-ASCII characters, the largest
    numbers) — fits in RXCAL_CAPS_LEN, valid JSON, texts truncated to 160 with "..."; a buffer smaller than needed — 0 (the block is not written
    halfway). Short texts — unchanged."""
    import json
    calc.rxcal_caps_fmt.restype = C.c_uint32
    bad = (b'"\\\x01\x7f\xd0\x9f' * 80)[:400]
    c = CapsIn(b'not calibrated', bad, b'not calibrated', bad, b'stopped', bad, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 1, *[-2147483648] * 4)
    import os
    import re
    from test_f14e import CORE
    lim = int(re.search(r'#define RXCAL_CAPS_LEN\s+(\d+)u', open(os.path.join(CORE, 'rxcal.h')).read()).group(1))
    buf = C.create_string_buffer(lim)
    n = calc.rxcal_caps_fmt(buf, lim, C.byref(c))
    assert 0 < n < lim and len(buf.value) == n
    d = json.loads('{' + buf.value.decode('ascii')[1:] + '}')['rx_cal']
    assert all(len(d[k]) == 160 and d[k].endswith('...') for k in ('why', 'timing_why', 'job_why'))
    assert d['cmd'] == d['rate_ksps'] == d['write'] == 0xFFFFFFFF and d['timing_mask'] == d['job_duty'] == d['ver_wrong'] == d['ver_span'] == -2147483648 and d['disk_write'] is True
    assert calc.rxcal_caps_fmt(buf, n, C.byref(c)) == 0 and buf.value == b''
    ok = CapsIn(b'applied', b'ok', b'applied', b'timing applied', b'done', b'x', 18, 1000000, 1, 0, 255, 0, -1, -1)
    n = calc.rxcal_caps_fmt(buf, lim, C.byref(ok))
    d = json.loads('{' + buf.value[:n].decode()[1:] + '}')['rx_cal']
    assert d == dict(cmd=18, apply='applied', rate_ksps=1000000, why='ok', timing='applied', timing_why='timing applied', timing_mask=255,
                     job='done', job_why='x', write=1, disk_write=False, method2='not made', job_duty=0, ver_wrong=-1, ver_span=-1)
