"""Sh4: criterion K2 "from the truth" (residual from the sine, threshold T = 8.375 code and an absolute decision — recorded before the run),
the RXCAL ↔ LANECAL link, the K5 word in a FAST frame, full-scale signal, clock 800. Expectations — from what was injected into the model or from an independent count
(RV-E), not from the app output (P2). No device needed."""
import ctypes as C
import json
import os
import struct

import pytest

from mcpscope.tools.c1.scen.tests.test_f14e import exe, m, calc, run, RXCAL, disk, ROOT   # noqa: F401  (fixtures)
from mcpscope.tools.c1.scen import calrx

RUNS = os.path.join(ROOT, 'mcpscope', 'runs')
N8 = 8 * 12272
T_CODES = 134 / 16                                  # 8.375 — recorded before the run


def wrong(calc, x, period_adc, ts=0, slot=0):
    """rxcal_wrong on the lane samples x; the sine period — in ADC samples (rn/rd = 2^20 / (period·2^20))."""
    n = len(x)
    a = (C.c_uint8 * n)(*x)
    w, e, lo, hi = (C.c_uint32() for _ in range(4))
    calc.rxcal_wrong.restype = C.c_int
    r = calc.rxcal_wrong(a, C.c_uint32(n), C.c_uint64(ts), C.c_uint32(slot), C.c_uint64(1 << 20), C.c_uint64(int(round(period_adc * (1 << 20)))),
                         C.byref(w), C.byref(e), C.byref(lo), C.byref(hi))
    return r, w.value, e.value / 16.0, lo.value, hi.value


def independent_count(x, thr):
    """Independent count (like rv-e/frames.py): a sine fit with a free frequency, screening |r| < 4; wrong — |r| > thr."""
    np = pytest.importorskip('numpy')
    x = np.asarray(x, dtype=float)
    n = len(x)
    t = np.arange(n)
    X = np.fft.rfft((x - x.mean()) * np.hanning(n))
    f0 = (np.argmax(abs(X[1:])) + 1) / n
    ok = np.ones(n, bool)
    for it in range(4):
        fs = np.linspace(f0 - 0.6 / n, f0 + 0.6 / n, 241) if it == 0 else np.linspace(f0 - 0.02 / n, f0 + 0.02 / n, 81)
        best = None
        for f in fs:
            A = np.c_[np.sin(2 * np.pi * f * t), np.cos(2 * np.pi * f * t), np.ones(n)]
            c = np.linalg.lstsq(A[ok], x[ok], rcond=None)[0]
            s = np.sum((x - A @ c)[ok] ** 2)
            if best is None or s < best[0]:
                best = (s, f, c)
        _, f0, c = best
        A = np.c_[np.sin(2 * np.pi * f0 * t), np.cos(2 * np.pi * f0 * t), np.ones(n)]
        r = x - A @ c
        ok = abs(r) < 4
    return int((abs(r) > thr).sum()), 1.0 / f0


def test_recorded_failure_frame_rx44b_is_refused(calc):
    """F2-U7/rx44b (lane 4, 950, 4/4): the independent count of RV-E — 801 samples farther than 8 codes from the sine. The app measure at T = 8.375 sees
    the same ones (the independent fit count at the same T — 790; tolerance 2 %), the decision — refusal. The previous measure (second difference > 32) saw 22."""
    x = open(os.path.join(RUNS, 'F2-U7', 'rx44b', 'rxcal_fail_frame.bin'), 'rb').read()[16:]
    ref, per = independent_count(list(x), 8)
    assert ref == 801                                                    # the RV-E number
    ref_t, _ = independent_count(list(x), T_CODES)
    r, w, em, lo, hi = wrong(calc, x, per * 8)
    assert r == 0 and w > 0                                              # refusal: there are wrong ones
    assert abs(w - ref_t) <= 0.02 * ref_t and w <= 801
    assert em > 16 and hi - lo < 200                                      # errors ~16 codes; the span of this frame — 129 codes (the signal is not full scale)


def test_recorded_clean_frames_d35_850_pass(calc):
    """F2-U5/d35_850000 (3/5, 850): the independent count (truth.txt of RV-E) — 0 samples farther than 8 codes on all lanes; the app measure — 0."""
    j = json.load(open(os.path.join(RUNS, 'F2-U5', 'd35_850000', 'f2_duty_0.json')))
    for k in range(8):
        for h in j['frames']:
            r, w, em, _, _ = wrong(calc, list(bytes.fromhex(h)[k::8]), j['period'])
            assert r == 0 and w == 0 and em < T_CODES


def test_not_a_sine_is_not_valid(calc):
    """A constant code and a frame shorter than 64 samples — "not a sine" (−1): the data are invalid, not "0 wrong"."""
    assert wrong(calc, [120] * 3000, 842.0)[0] == -1
    assert wrong(calc, [100, 130] * 20, 842.0)[0] == -1


@pytest.mark.parametrize('k', [0, 1, 3, 12])
def test_model_injected_receive_errors_equal_outcome(m, k):
    """Model, step 8, 1 frame: exactly k receive errors (±24 codes) are injected into each of the 8 check frames of lane 5. The outcome equals the injection:
    k = 0 — pass (data valid, position chosen); k > 0 — output (b) refusal: lane 5 is marked "not calibrated" (the rest is captured and written)."""
    for e in (0, 1):
        m.ctl(49, 5, e, 63, 63, 255, k)
    st, _ = run(m, step=4, reps=2)
    o = m.request(RXCAL, bytes([0]))
    if not k:
        assert st['state'] == 2
        p = calrx.parse_status(o)
        assert p['out']['data_ok'] & (1 << 5) and p['out']['pos_ok'] & (1 << 5)
        return
    assert st['state'] == 2 and st['write'] == 1                         # P-3b: a lane data refusal — not a stop, the lane is marked
    p = calrx.parse_status(o)
    assert all(not s['lanes'][5]['calibrated'] and not s['verified'] for s in p['sections'])
    assert p['out']['data_ok'] & (1 << 5) == 0 and p['out']['pos_ok'] & (1 << 5) == 0


def test_model_adc_hole_is_not_a_residual_error(m):
    """An ADC hole (3 codes) is injected, no receive errors: the residual from the sine does not see it (error ≤ 2 codes ≪ T) — no refusal; missing codes
    are judged by the bench acceptance measure (missing_codes, below), not by K2."""
    m.ctl(50, 5, 157, 159)
    st, _ = run(m, step=4, reps=2)
    assert st['state'] == 2


def test_acceptance_names_measure_and_covers_whole_scale():
    """Bench acceptance (RV-A, P8): a full-scale sine (codes 20…235) with code 30 cut out (near the edge, farther than 4 codes) and code 200 — both
    found, the lane does not pass; without cuts and with span 215 — passes; a narrow sine (span 114, like the F2 bench) — does not pass by span,
    although there are no holes and no wrong samples: "passed" names the share of the scale."""
    import math
    from mcpscope.tools.c1.scen import f2frame as F
    per = 997.3

    def frames(amp, cut=()):
        out = []
        for _ in range(6):
            xs = [min(255, max(0, round(127.5 + amp * math.sin(2 * math.pi * (8 * j + 3) / per) + ((j * 7919) % 3 - 1) * 0.6))) for j in range(30000)]
            out.append(bytes(x for x in xs if x not in cut))
        return out

    def stats(fr):
        data = [bytes(b for q in zip(*[f] * 8) for b in q) for f in fr]       # place k = every 8th sample: one lane in all 8 places
        return F.code_stats(data, per, list(range(8)))
    ok, txt = F.acceptance(stats(frames(107, (30, 200))))
    assert not ok and 'wrong samples' in txt and 'not measured' in txt
    ok, txt = F.acceptance(stats(frames(107)))
    assert ok, txt
    ok, txt = F.acceptance(stats(frames(57)))
    assert not ok and 'span' in txt


def test_rxcal_link_id_and_lanecal_link_roundtrip(calc):
    """The RXCAL ↔ LANECAL link (RV-I): the number — the CRC of sections 8 and 1 of the exact frequency: the same RXCAL — the same number, another line position or
    duty — another; no section 1 — 0. Section 2 stores the number and the duty (44 bytes) and reads back; a 36-byte section (before Sh4) — no link."""
    from mcpscope.tools.c1.scen.tests.test_f14e import cal_file, sec, rxsec
    calc.rxcal_link_id.restype = C.c_uint32

    def lid(f, rate=950000000):
        d = C.c_uint32()
        i = calc.rxcal_link_id(f, C.c_uint32(len(f)), C.c_uint32(rate), C.byref(d))
        return i, d.value

    def tim(rate, duty=(3, 5)):
        return sec(1, 2, struct.pack('<I', rate) + bytes(8) + bytes([0, duty[0], duty[1], 0]) + bytes(16))
    base = cal_file([tim(950000000), sec(8, 2, rxsec(950000000, [7] * 8, 1))])
    i0, d0 = lid(base)
    assert i0 and d0 == 2 and lid(base) == (i0, d0)
    assert lid(cal_file([tim(950000000), sec(8, 2, rxsec(950000000, [8] + [7] * 7, 1))]))[0] != i0
    i1, d1 = lid(cal_file([tim(950000000, (4, 4)), sec(8, 2, rxsec(950000000, [7] * 8, 1))]))
    assert i1 != i0 and d1 == 0
    assert lid(cal_file([sec(8, 2, rxsec(950000000, [7] * 8, 1))]))[0] == 0 and lid(base, 850000000)[0] == 0


# ---------------------------------------------------------------- RXCAL on the model: the K5 word, clock 800, full-scale signal
@pytest.fixture
def mf(exe):
    """The model with the FAST FPGA design: the FAST frame — the generator sine (ctl 66), the span as in the stream (52 at 100 mV/div)."""
    from mcpscope.tools.c1.scen import model as M, scenarios as S
    link = M.ModelLink(exe=exe, caps=M.CAPS_FAST)
    link.ctl(23, 0, 0, 0, 1)
    link.ctl(21, 0, 30, 0)
    for ln in range(8):
        link.ctl(20, ln, 0)
    link.ctl(37, 1)
    link.ctl(66, 1)
    link.set_fast_signal(0, 52, 2, 1000370)
    assert struct.unpack_from('<I', link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD)))[0] == 1
    yield link
    link.close()


def full_status(m):
    return calrx.parse_status(m.request(RXCAL, bytes([0])))


def test_model_osnova_not_verified_800_present_full_scale(m):
    """BASE (no FAST frame, the word is not assembled): the section is taken, "verified" is NOT set — the K5 word is not checked (RV-I).
    The clock 800 section is present (4/4 during the data check — separately), the check signal span ≥ 200 codes on all lanes (the "full scale" flag)."""
    st, _ = run(m, step=8, reps=1)
    p = full_status(m)
    assert st['state'] == 2 and len(p['sections']) == 4 and p['sections'][3]['ksps'] == 800000
    assert all(s['taken'] and not s['verified'] and not s['word_checked'] for s in p['sections'])
    assert p['out']['word'].startswith('not checked') and p['out']['span_short'] == 0 and all(s['full_scale'] for s in p['sections'])
    assert p['out']['data_ok'] == 0xFF and p['out']['pos_ok'] == 0xFF


def test_model_fast_word_checked_then_verified(mf):
    """FAST: lane 3 has the word boundary one word earlier (injected into the model — both into the stream and the FAST frame). K5 sets bit 0x0130, the word after the mask in the FAST frame
    matched (lane 3 in place among the others) — "verified" is set; without the bit the word in the frame would be off by 8 samples."""
    mf.ctl(41, 3, 255, 255, 255)
    st, _ = run(mf, step=8, reps=1)
    p = full_status(mf)
    assert st['state'] == 2, calrx.job_why(mf)[0]
    assert all(s['early_mask'] & 8 and s['verified'] and s['word_checked'] for s in p['sections']) and p['out']['word'] == 'checked'


def test_model_fast_word_wrong_refused(mf):
    """The word is assembled wrongly where the stream does not show it (injected: lane 3 has an extra word in the FAST frame, the stream is clean): K5 does not set the bit from the stream,
    the word check in the FAST frame sees the lane a word aside — refusal, nothing to disk, "verified" not obtained."""
    mf.ctl(67, 3, 1)
    ops = disk(mf)['ops']
    st, _ = run(mf, step=8, reps=1)
    assert st['state'] == 3 and st['write'] == 0 and disk(mf)['ops'] == ops
    assert 'word check' in calrx.job_why(mf)[0] and full_status(mf)['out']['word'] == 'failed'


# ---------------------------------------------------------------- P-3b: a data refusal of one lane at one clock does not stop the calibration
def test_p3b_one_lane_one_rate_failure_marks_lane_and_continues(mf):
    """Injected (truth): receive errors of lane 5 at all positions, but only at clock 800 (ADC 80 MHz), 3 per frame. Expected: the calibration does not
    stop, the whole set of clocks is captured (800, 850, 950, 1000), the file is written; lane 5 at 800 — "not calibrated" (margin < 16, the clock is not
    "verified", not in cal_mask), the other lanes at 800 and all lanes at other clocks — valid and verified; applying 800 sets the reset values
    of lane 5 (not the chosen ones)."""
    for e in (0, 1):
        mf.ctl(49, 5, e, 0, 255, 255, 3)
    mf.ctl(68, 5, *struct.pack('<II', 79000000, 81000000))
    st, _ = run(mf, step=8, reps=1)
    assert st['state'] == 2, calrx.job_why(mf)[0]
    assert st['write'] == 1
    p = full_status(mf)
    secs = {s['ksps']: s for s in p['sections']}
    assert sorted(secs) == [800000, 850000, 950000, 1000000]
    assert not secs[800000]['verified'] and all(secs[k]['verified'] for k in (850000, 950000, 1000000))
    assert not secs[800000]['lanes'][5]['calibrated'] and all(secs[800000]['lanes'][l]['calibrated'] for l in range(8) if l != 5)
    assert all(secs[k]['lanes'][l]['calibrated'] for k in (850000, 950000, 1000000) for l in range(8))
    assert 'NOT calibrated' in calrx.job_why(mf)[0] and '5(V)' in calrx.job_why(mf)[0]


# ---------------------------------------------------------------- P-3v: a position selection refusal and a refusal after K3 do not stop the calibration
def _only_800(mf, lane, lo, hi, per, band=0):
    """Receive errors of lane lane — only at ADC clock 80 MHz (800 000 kS/s), at positions lo…hi: per in a frame (49) or a glitch band band % (36)."""
    for e in (0, 1):
        if band:
            mf.ctl(36, lane, e, lo, hi, band)
        else:
            mf.ctl(49, lane, e, lo, hi, 255, per)
    mf.ctl(68, lane, *struct.pack('<II', 79000000, 81000000))


def _check_marked_on_800(mf, lane):
    from mcpscope.tools.c1.scen.tests.test_f2o import tsecs, tmasks
    st, _ = run(mf, step=8, reps=1)
    assert st['state'] == 2, calrx.job_why(mf)[0]
    assert st['write'] == 1
    p = full_status(mf)
    secs = {s['ksps']: s for s in p['sections']}
    assert sorted(secs) == [800000, 850000, 950000, 1000000]
    assert not secs[800000]['verified'] and all(secs[k]['verified'] for k in (850000, 950000, 1000000))
    assert not secs[800000]['lanes'][lane]['calibrated'] and all(secs[800000]['lanes'][l]['calibrated'] for l in range(8) if l != lane)
    assert all(secs[k]['lanes'][l]['calibrated'] for k in (850000, 950000, 1000000) for l in range(8))
    f = disk(mf)['file']
    assert not tmasks(f)[800000000][0] >> lane & 1 and all(tmasks(f)[k][0] == 0xFF for k in (850000000, 950000000, 1000000000))
    return p, tsecs(f)


def test_p3c_position_failure_one_lane_one_rate_marks_lane_and_continues(mf):
    """Injected (truth): lane 5 glitches at any position of both edges (band 0…127, 50 % of samples), but only at 800 (ADC 80 MHz) — like lane 6 on the device.
    Expected: the calibration does not stop, the whole set is captured, the file is written; lane 5 at 800 — "not calibrated" (margin < 16, the clock is not "verified",
    not in cal_mask, clock — reset), the other lanes and clocks — valid."""
    _only_800(mf, 5, 0, 127, 0, band=50)
    p, ts = _check_marked_on_800(mf, 5)
    assert 'NOT calibrated' in calrx.job_why(mf)[0] and '5(P)' in calrx.job_why(mf)[0]
    assert ts[800000000][5] == 74                                    # the reset value of lane 5 (model CLK_DLY), not K3


def test_p3c_position_failure_lane_at_place_0_word_reference_moves(mf):
    """The same for lane 0 — it is at place 0 of the order 0x0108 (model: 0, 4, 1, 5, 2, 6, 3, 7). The reference of the K5 word and K3 — the first calibrated lane in
    order (lane 4 at place 1): the calibration does not stop, the word is checked at the other clocks and at 800 (lane 0 is not judged)."""
    _only_800(mf, 0, 0, 127, 0, band=50)
    p, ts = _check_marked_on_800(mf, 0)
    assert p['out']['word'] == 'checked' and secs_word(p)
    assert ts[800000000][0] == 78                                      # the reset value of lane 0


def secs_word(p):
    return all(s['word_checked'] for s in p['sections'] if s['ksps'] != 800000)


def test_p3c_failure_after_k3_timing_section_has_reset_value(mf):
    """Injected: lane 4 at 800 glitches (3 per frame) only at data line positions 92…94 — it reaches them only after K3 (K3 moves the lane 4 clock at 800
    77 → 107, and the chosen position 63 → 93). The check after K3 refuses: the lane is "not calibrated", section 1 has the reset value
    77, not the K3 value; the other lanes and clocks are valid."""
    _only_800(mf, 4, 92, 94, 3)
    p, ts = _check_marked_on_800(mf, 4)
    assert ts[800000000][4] == 77
    assert p['k3'][3]['dly'][4] == 77 and p['k3'][3]['bad'] >> 4 & 1
