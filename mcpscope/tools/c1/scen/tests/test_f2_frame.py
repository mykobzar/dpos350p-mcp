"""F2, processor side: FAST_FRAME (one FAST frame per command) and scenarios Ts-3, Ts-4, Ts-12 (modes 1–5), Ts-10 (logic) on the PC
bus model with the real app files (fpga_cmds.c fast_frame) and a model of the FAST-specific part (c1model.c, ref_blk.py rules)."""
import struct

import pytest

from mcpscope.tools.c1.scen import f2frame as F, model as M, scenarios as S
from mcpscope.tools.l1 import link as L


@pytest.fixture
def fast():
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
    yield m
    m.close()


def ctx_armed(link):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None)
    ok, _ = S.arm(link, ctx)
    assert ok
    return ctx


def test_f2_scenarios_pass_on_model(fast):
    ctx = ctx_armed(fast)
    for name, kw in (('f2_depth', {}), ('f2_prepost', {}), ('f2_modes', {}), ('f2_place', dict(n=30))):
        r = S.ALL[name](fast, ctx, **kw)
        assert r.ok, (name, [t for ok, t in r.steps if not ok])
    assert fast.counters()['family_bad_writes'] == 0


def test_ch1_range_picked_and_restored(fast):
    """The scenario sets CH1 V/div for the generator itself (span 40…200 without clipping), relay — no more often than safety rule 11; at the end the generator is off,
    CH1 = 0. Model with an amplitude of 100 codes (F2-R4: default 65, like the device): 100 mV/div clips → 200 mV/div."""
    ctx = ctx_armed(fast)
    ctx.f2_amp = 100
    r = S.ALL['f2_prepost'](fast, ctx, pairs=((64, 64),))
    assert r.ok, [t for ok, t in r.steps if not ok]
    assert 'CH1 indices [7, 6]' in r.steps[0][1]
    n, bad = struct.unpack_from('<II', fast.ctl(17))
    assert n >= 3 and bad == 0
    assert S.r16(fast, 0x0300, 1)[0] == 0 and S.r16(fast, 0x0901, 1)[0] & 1 == 0


def test_output_off_after_frame_and_after_timeout(fast):
    """Safe state (safety rule 26): output disabled both after a frame and when there is no frame (design stopped)."""
    ctx_armed(fast)
    fast.set_fast_signal()
    F.setup(fast, 64, 100, en=0)
    f = F.fast_frame(fast, mode=1)
    assert f['res'] == 0 and f['chk'] == 0
    assert S.r16(fast, 0x0A00, 1)[0] == 0
    F.setup(fast, 64, 100, en=0)
    f = F.fast_frame(fast, tmo_ms=5)
    assert f['res'] == 1
    assert S.r16(fast, 0x0A00, 1)[0] == 0 and S.r16(fast, 0x0610, 1)[0] & 0x10


def test_bad_header_detected_by_app_and_scenario(fast):
    """Corrupted header byte 12: the app sets the bits checksum / ≠ row / event word; Ts-10 counts the frame as bad."""
    ctx = ctx_armed(fast)
    fast.set_fast_signal()
    F.setup(fast, 64, 100, en=0)
    fast.fast_fault(1)
    f = F.fast_frame(fast, mode=1)
    assert f['chk'] & (4 | 8 | 16) == 4 | 8 | 16
    r = S.ALL['f2_place'](fast, ctx, n=3)
    assert r.ok is False and r.data['lost'] == 3


def status(fn):
    try:
        fn()
    except L.DeviceError as e:
        return e.status
    return 0


def test_refusals(fast):
    """Refusals before arming: not admitted; arguments; S1 limits (L + 32 > segment, "auto" with pre + wait = 0); design not FAST."""
    assert status(lambda: F.fast_frame(fast)) == S.E_STATE                 # no FPGA_ARM yet
    ctx_armed(fast)
    assert status(lambda: fast.request(F.FAST_FRAME, struct.pack('<B3xIII', 4, 10, 0, 0))) == S.E_BAD_ARG
    assert status(lambda: F.fast_frame(fast, tmo_ms=0)) == S.E_BAD_ARG
    assert status(lambda: F.fast_frame(fast, tmo_ms=9000)) == S.E_BAD_ARG
    assert status(lambda: F.fast_frame(fast, off=32)) == S.E_BAD_ARG
    assert status(lambda: F.fast_frame(fast, fdel_us=10)) == S.E_BAD_ARG    # start delay without bit 1
    F.setup(fast, 1520, 1520)                                               # L = 3 041: 3 041 + 32 > 3 072
    assert status(lambda: F.fast_frame(fast)) == S.E_BAD_ARG
    F.setup(fast, 0, 100, en=0, auto_w=0)                                   # "auto": pre + wait = 0
    assert status(lambda: F.fast_frame(fast, mode=1)) == S.E_BAD_ARG
    n0 = fast.counters()['frames_emitted']
    assert n0 == 0
    base = M.ModelLink()
    try:
        c = ctx_armed(base)
        assert c.admitted
        assert status(lambda: F.fast_frame(base)) == S.E_BAD_ARG           # kind 1 "BASE"
    finally:
        base.close()


def test_request_before_frame_limit(fast):
    """F2-I (Ch-016, V-2): a request made before the frame is written waits for it no longer than the limit 0x0A2E/2F; when it expires the request is withdrawn (0x0A26 bit 2),
    a frame captured later with PE1 = 1 does not go to the bus (result 3, no frames emitted); after that — an ordinary frame, the limit is 1 000 again."""
    ctx = ctx_armed(fast)
    n0 = fast.counters()['frames_emitted']
    r = S.ALL['f2_req'](fast, ctx)
    assert r.ok, [t for ok, t in r.steps if not ok]
    assert fast.counters()['frames_emitted'] - n0 == 2        # on the waiting request and "after"; the withdrawn one — none
    assert fast.counters()['family_bad_writes'] == 0


def test_upload_flag_kept_across_arm(fast):
    """F2-K: 0x0A26 bit 1 "an upload happened" — since the design was loaded, a new arm does not clear it (S1 "sim.", scope9/blk/frm_csi.v:56;
    fst_frm.v `was`; reference ref_blk.py case was_sticky); "uploaded since arming" — 0x0A2C, reset by arming. Before F2-K the model cleared
    bit 1 on arming, and scenario f2_req checked "not uploaded" by it — on the device (0xF2E3) the check failed."""
    ctx_armed(fast)
    fast.set_fast_signal()
    F.setup(fast, 64, 100, en=0)
    f = F.fast_frame(fast, mode=1)
    assert f['res'] == 0 and S.r16(fast, 0x0A26, 1)[0] & 2
    F.setup(fast, 64, 100, en=0)
    S.w16(fast, 0x0600, [1])                                  # arm by command, no upload
    assert S.r16(fast, 0x0A26, 1)[0] & 2
    assert struct.unpack('<H', S.r16(fast, 0x0A2C, 2))[0] == 0


def test_series_and_hold_on_model(fast):
    """F2-R (Ch-017): Ts-mode 6 (0x0654 — remainder, N frames with re-arm and upload without a request, after the N-th — series ready and bit 4,
    no frame N + 1, arm by command — N again) and Ts-mode 7 (0x0430 — average event interval ⌈(H + 1)/P0⌉·P0) on the model; at the end
    re-arm, upload without a request, series counter and hold-off are off."""
    ctx = ctx_armed(fast)
    for name in ('f2_series', 'f2_hold'):
        r = S.ALL[name](fast, ctx)
        assert r.ok, (name, [t for ok, t in r.steps if not ok])
    assert [S.r16(fast, a, 1)[0] for a in (0x0601, 0x0A2B, 0x0654, 0x0430, 0x0400)] == [0, 0, 0, 0, 0]
    assert fast.counters()['family_bad_writes'] == 0


def test_lane_glitches_catch_fifo_fault_frame_and_not_good_frames():
    """F2-U: the f2_place data check on device frames — frame 0xF2E9 with an output FIFO read fault (run F2-R) is caught; frames 0xF2EA
    (sine, F2-R3/R4) — no false hits; a fault "sample 32 earlier in bits 4…7" (error 16) in a good frame is caught."""
    import os
    runs = os.path.join(os.path.dirname(__file__), '..', '..', '..', '..', 'runs')
    rd = lambda p: bytes.fromhex(open(os.path.join(runs, p)).read().strip())
    n, mx, _ = F.lane_glitches(rd('F2-R/f2/f2_lanes_frame.hex'))
    assert n > 100 and mx > 64
    for p in ('F2-R3/f2/f2_lanes_frame.hex', 'F2-R4/f2a/f2_lanes_frame.hex', 'F2-R4/f2b/f2_lanes_frame.hex'):
        assert F.lane_glitches(rd(p))[0] == 0, p
    g = bytearray(rd('F2-R4/f2a/f2_lanes_frame.hex'))
    k = max(range(1000, 2000), key=lambda i: abs((g[i] & 0xF0) - (g[i - 32] & 0xF0)))
    g[k] = (g[k] & 0x0F) | (g[k - 32] & 0xF0)
    n, _, pos = F.lane_glitches(g)
    assert n >= 1 and k in pos


def test_duty_scan_restores_0101_and_refuses_bad_codes(fast):
    """F2-U4: f2_duty writes only 0x0101 from {0, 1, 2}; at the end — the previous value (also after a frame refusal); code 3 — refusal without writing."""
    ctx = ctx_armed(fast)
    old = S.r16(fast, 0x0101, 1)[0]
    ctx.f2_amp = 55                                              # Sh4: data acceptance needs span ≥ 200 codes: finer V/div → 2·110 (model: span 2·amp at 100 mV/div)
    r = S.ALL["f2_duty"](fast, ctx, duties=(0, 1, 2), n=1, rate=1000000)
    assert r.ok, [t for ok, t in r.steps if not ok]
    assert [d['duty'] for d in r.data['duty']] == [0, 1, 2] and S.r16(fast, 0x0101, 1)[0] == old
    S.w16(fast, 0x0101, [1])
    r = S.ALL['f2_duty'](fast, ctx, duties=(3,), n=1)
    assert r.ok is False and S.r16(fast, 0x0101, 1)[0] == 1
    orig = F.fast_frame
    F.fast_frame = lambda *a, **k: dict(res=5, hdr=b'')            # frame not received at the second duty cycle
    try:
        r = S.ALL['f2_duty'](fast, ctx, duties=(2, 0), n=1)
    finally:
        F.fast_frame = orig
    assert r.ok is False and S.r16(fast, 0x0101, 1)[0] == 1
    assert fast.counters()['family_bad_writes'] == 0


def _shift_regs(link):
    return (S.r16(link, 0x0101, 1)[0], S.r16(link, 0x0102, 1)[0], [v & 0x7F for v in S.r16(link, 0x0118, 8)],
            [v & 0x7F for v in S.r16(link, 0x0110, 8)])


def test_clkshift_restores_registers_and_refuses_bad_args(fast):
    """F2-U6 (E1/E2): shift of all lane clocks and data in the opposite direction, pairs 0x0101/0x0102; at the end — everything as before (also after a frame refusal);
    5/3, |shift| > 64, 0x0102 > 7 — refusal without writing; a shift beyond 0…127 — skipped without writing."""
    ctx = ctx_armed(fast)
    base = _shift_regs(fast)
    seen = []
    orig_cs = F.code_stats

    def spy(frames, per, order):
        seen.append(_shift_regs(fast))
        return orig_cs(frames, per, order)
    F.code_stats = spy
    try:
        r = S.ALL['f2_clkshift'](fast, ctx, shifts=(5, -3, 200 // 4), combos=((2, 0), (0, 0), (2, 1)), n=1, rate=1000000)
    finally:
        F.code_stats = orig_cs
    assert r.ok, [t for ok, t in r.steps if not ok]
    assert _shift_regs(fast) == base
    c0, d0 = base[2], base[3]
    assert [(x[0], x[1]) for x in seen] == [(2, 0), (0, 0), (2, 1)] * 2
    assert seen[0][2] == [c + 5 for c in c0] and seen[0][3] == [d - 5 for d in d0]
    assert seen[3][2] == [c - 3 for c in c0] and seen[3][3] == [d + 3 for d in d0]
    pts = r.data['points']
    assert max(c0) + 50 > 127 and [p.get('skipped') for p in pts if p['shift'] == 50] == [True]   # model: lane 1 clock = 84
    assert all(set(p['bus']) == set(range(8)) and all('miss' in b for b in p['bus'].values()) for p in pts if not p.get('skipped'))
    for bad in (dict(combos=((1, 0),)), dict(shifts=(65,)), dict(combos=((2, 8),)), dict(n=0)):
        kw = dict(shifts=(5,), combos=((2, 0),), n=1)
        kw.update(bad)
        wr, ow = [], S.w16
        S.w16 = lambda link, a, d: (wr.append(a), ow(link, a, d))[1]
        try:
            r = S.ALL['f2_clkshift'](fast, ctx, **kw)
        finally:
            S.w16 = ow
        assert r.ok is False and _shift_regs(fast) == base and wr == [], (bad, wr)
    orig = F.fast_frame
    F.fast_frame = lambda *a, **k: dict(res=5, hdr=b'')
    try:
        r = S.ALL['f2_clkshift'](fast, ctx, shifts=(7,), combos=((0, 1),), n=1)
    finally:
        F.fast_frame = orig
    assert r.ok is False and _shift_regs(fast) == base
    assert fast.counters()['family_bad_writes'] == 0
