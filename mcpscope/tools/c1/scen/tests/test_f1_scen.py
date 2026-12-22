"""F1-B: the scenarios of steps (2)–(5) of the F1 plan on the model (the real fpga_bus.c, fpga_cmds.c, c1_cmds.c, proto.c of the app) —
directly and through the real PC client (`tools/l4/wifi_link.WifiLink` → `host/dposlib/client.Dpos`, finding No. 155), app
refusals (M-4, No. 133, safety rule items 10, 12, S1 A10) and the series "lane order after five loads"."""
import json
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S
from mcpscope.tools.c1.scen.tests.test_wifi_client_v2 import connect_to
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l4 import wifi_link as W


@pytest.fixture
def fam():
    m = M.ModelLink()
    yield m
    m.close()


def status(fn):
    try:
        fn()
    except L.DeviceError as x:
        return x.status
    return 0


def run(link, names, model=None, **kw):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, **kw)
    return {r.name: r for r in S.run(link, ctx, names)}, ctx


def arm(m):
    o = m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert struct.unpack_from('<I', o)[0] == 1


def test_f1_all_steps_pass_on_model(fam):
    res, ctx = run(fam, S.F1_ORDER + ('reboot_guard',))
    bad = {n: [t for ok, t in r.steps if not ok] for n, r in res.items() if r.ok is False}
    assert not bad, bad
    assert res['lane order after loads'].ok is None          # one load of five: the series is not finished
    c = fam.counters()
    assert c['family_bad_writes'] == 0 and c['lock'] == 0 and c['reboot'] == 0
    assert relay(fam)[1] == 0 and relay(fam)[2] == 0                              # CH1 relays — per safety rule item 11, the coarsest at the end
    assert c['clk_bad'] == 0 and c['fast_bad'] == 0 and c['fast_strobes'] > 0     # safety rule item 10; S1 A10
    assert c['w0003_01'] == 2 and c['power_off'] == 1                             # 0x01 (touch and the stock form), then 0xA5
    assert c['gen_on'] == 0 and c['gen_writes'] == 5                              # gen (2) + the step (4) sine: off, on, off (F1-S return 1); off at the end
    assert set(ctx.windows) == {850000, 950000, 1000000}


def test_f1_steps_through_real_wifi_client(fam):
    """No. 155: the same scenarios through the real Wi-Fi client (WifiLink → Dpos, switch to version 2), the ESP module — a transparent pipe."""
    pipes = []
    wl = W.WifiLink('dpos-esp', 5350, bytearray(b'x'), connect=connect_to(fam, pipes), sleep=lambda s: None)
    names = tuple(n for n in S.F1_ORDER if n != 'power_f1')         # "0x01 test" and "Power off" — screen touches (in the model — ctl)
    res, _ = run(wl, names)
    bad = {n: [t for ok, t in r.steps if not ok] for n, r in res.items() if r.ok is False}
    assert not bad, bad
    assert all(f['ver'] == 2 for p in pipes for f in p.frames[1:])
    assert wl.connects == 1
    e = status(lambda: wl.request(S.REBOOT))
    assert e == S.E_STATE and fam.counters()['reboot'] == 0                       # REBOOT with a family FPGA design — refusal (No. 133)


def test_lanes_five_loads(fam, tmp_path):
    f = str(tmp_path / 'lanes.json')
    res = None
    for i in range(5):
        if i:
            fam.reload_design()                                    # the same build loaded again: S1 A11, the app keeps running
        res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=f)
        r = res['lane order after loads']
        assert r.ok is (True if i == 4 else None), r.steps
    hist = json.load(open(f))
    assert len(hist) == 5 and len({h['lanes'] for h in hist}) == 1


def test_lanes_differ_fails(fam, tmp_path):
    f = tmp_path / 'lanes.json'
    f.write_text(json.dumps([dict(lanes='0001020304050607', starts=1)]))
    res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=str(f))
    assert res['lane order after loads'].ok is False


def test_clock_launch_never_rolls_back(fam):
    """S1 A10: clock start not done within 100 ms — refusal, the previous clock restored (safety rule item 10); fast write — refusal (A10)."""
    arm(fam)
    assert S.tb_set(fam, 950000)['verdict'] == 0
    fam.set_clk_never(1)
    n = fam.counters()['clk_sets']
    e = status(lambda: S.tb_set(fam, 850000))
    c = fam.counters()
    assert e == S.E_STATE and c['clk_sets'] == n + 2 and c['clk_hz'] == 95000000
    assert status(lambda: S.fast_w(fam, 0x0020, [1])) == S.E_STATE and fam.counters()['fast_strobes'] == 0
    o = fam.request(S.TB_GET)
    assert o[8] == 2                                                 # C1_TB_NOSTART
    fam.set_clk_never(0)


def test_clock_refusals(fam):
    arm(fam)
    assert status(lambda: S.tb_set(fam, 799000)) == 13              # E_RANGE: below 800 000
    assert status(lambda: S.tb_set(fam, 1000001)) == 13
    S.w16(fam, 0x0A00, [1])                                          # output on — the clock does not change (safety rule item 10)
    assert status(lambda: S.tb_set(fam, 850000)) == S.E_STATE
    S.w16(fam, 0x0A00, [0])
    assert fam.counters()['clk_sets'] == 0
    m = M.ModelLink(caps=bytes([1, 1, 1, 95, 0x19, 0, 0, 0, 0, 0, 12, 1, 0, 0, 0]))   # 0x0033 = 95 MHz
    arm(m)
    assert status(lambda: S.tb_set(m, 1000000)) == 13 and m.counters()['clk_sets'] == 0
    assert S.tb_set(m, 950000)['verdict'] == 0
    m.close()
    assert status(lambda: fam.request(S.TB_SET, struct.pack('<IBBBBI', 850000, 1, 0, 0, 0, 0))) == S.E_BAD_ARG


def test_clock_needs_admission():
    m = M.ModelLink(design=M.D_STOCK)
    assert status(lambda: S.tb_set(m, 850000)) == S.E_STATE and m.counters()['clk_sets'] == 0
    m.close()


@pytest.mark.parametrize('common, a, v, ok', [
    (0x19, 0x0A07, 1, True), (0x11, 0x0A07, 1, False),             # M-4: 0x0A07 — only with 0x0034 bit 3 (header)
    (0x19, 0x0A00, 2, True), (0x09, 0x0A00, 2, False),             # bit 1 of 0x0A00 — only with bit 4 (counter)
    (0x19, 0x0A00, 4, False), (0x19, 0x0A00, 0x10, False),         # source "FAST frame" on kind 1; bits 4…7
    (0x19, 0x0900, 1, True), (0x18, 0x0900, 1, False),             # generator — only with bit 0
    (0x19, 0x0900, 2, False), (0x19, 0x0902, 1, False),            # waveform address reset, waveform length — no
    (0x19, 0x0020, 5, True), (0x00, 0x0025, 0, True),              # test registers — the common part (format 1, map 0x10)
])
def test_m4_writable_by_table(common, a, v, ok):
    m = M.ModelLink(caps=bytes([1, 1, 1, 100, common, 0, 0, 0, 0, 0, 12, 1, 0, 0, 0]))
    arm(m)
    w0 = m.counters()['writes']
    st = status(lambda: S.w16(m, a, [v]))
    assert (st == 0) == ok, st
    assert m.counters()['writes'] - w0 == (1 if ok else 0)
    m.close()


def test_capture_counter_needs_table_bit():
    m = M.ModelLink(caps=bytes([1, 1, 1, 100, 0x09, 0, 0, 0, 0, 0, 12, 1, 0, 0, 0]))   # without the counter
    arm(m)
    assert status(lambda: S.cap(m, 0x03, 2)) == S.E_BAD_ARG and m.counters()['frames_emitted'] == 0
    m.close()


def test_fast_write_limits(fam):
    arm(fam)
    assert S.tb_set(fam, 1000000)['verdict'] == 0
    assert status(lambda: S.fast_w(fam, 0x0100, [0])) == S.E_BAD_ARG           # only 0x0020…0x0025
    assert status(lambda: S.fast_w(fam, 0x0003, [0xA5])) == S.E_BAD_ARG
    assert status(lambda: S.fast_w(fam, 0x0023, [1, 2])) == S.E_BAD_ARG        # across port 0x0024
    o = S.fast_w(fam, 0x0024, bytes(range(10)))
    assert o[0] & 3 == 3 and struct.unpack_from('<I', o, 4)[0] == 10
    c = fam.counters()
    assert c['fast_bad'] == 0 and c['fast_strobes'] >= 12 and c['family_bad_writes'] == 0
    assert status(lambda: S.fast_w(M.ModelLink(design=M.D_STOCK), 0x0020, [1])) == S.E_STATE


def test_probe01_refused_on_stock_and_unlisted():
    m = M.ModelLink(design=M.D_STOCK)
    k, why = m.tap_probe01()
    assert k < 0 and 'stock' in why and m.counters()['stock_writes'] == 0 and m.counters()['power_off'] == 0
    m.close()
    m = M.ModelLink(build_no=0xC402)                               # "our" FPGA design, but not from the c1_family.h list
    k, why = m.tap_probe01()
    assert k < 0 and m.counters()['writes'] == 0
    m.close()


def test_probe01_family(fam):
    k, why = fam.tap_probe01()
    c = fam.counters()
    assert k == 1 and c['w0003_01'] == 1 and c['power_off'] == 0
    st = fam.request(S.FPGA_STATUS)
    assert len(st) == 152 and struct.unpack_from('<I', st, 132)[0] == 1 and st[131] == 1


def test_pc_never_writes_power(fam):
    arm(fam)
    for a, v in ((0x0003, 0x01), (0x0003, 0xA5), (0x006C, 1), (0x0B02, 0xA5)):
        assert status(lambda: S.w16(fam, a, [v])) in (S.E_BAD_ARG, S.E_STATE)
    assert fam.counters()['w0003_01'] == 0 and fam.counters()['power_off'] == 0


def test_reboot_guard_family_and_stock(fam):
    assert status(lambda: fam.request(S.REBOOT)) == S.E_STATE and fam.counters()['reboot'] == 0 and fam.stock_now() == 0
    m = M.ModelLink(design=M.D_NONE)                               # no ID — not stock either: refusal
    assert status(lambda: m.request(S.REBOOT)) == S.E_STATE and m.counters()['reboot'] == 0
    m.close()


def test_header_matches_reference(fam):
    res, _ = run(fam, ('ident', 'header'))
    assert res['frame header'].ok is True


def test_counter_frames_rule_both_choices(fam):
    """No. 144: S1 does not define the reset of 0x0A32 — the scenario accepts both "1 after enabling" and "1 more than before the capture"."""
    res, _ = run(fam, ('ident', 'window', 'counter', 'counter'))
    assert res['counter'].ok is True


# ---- F1-S return 1 (Ch-010): the sine from the table, a frame per 8 lanes, δ computation; generator off at the end
def test_gen_sine_order_and_off(fam):
    run(fam, ('ident',))
    n0 = fam.counters()['gen_writes']
    o = fam.request(S.GEN_SINE, bytes([1]))
    assert o[0] == 3 and struct.unpack_from('<I', o, 1)[0] == 100000000 and struct.unpack_from('<I', o, 9)[0] == 3000
    w = fam.writes()
    i09 = [k for k, (a, v) in enumerate(w) if a == 0x0900]
    assert [w[k][1] for k in i09][-2:] == [0, 1]                       # output: off before the waveform, on after
    assert any(a == 0x0903 for a, v in w)
    assert fam.request(S.FPGA_STATUS)[130] == 1
    fam.request(S.GEN_OFF)
    assert fam.request(S.FPGA_STATUS)[130] == 0 and fam.counters()['gen_writes'] >= n0 + 3
    assert status(lambda: fam.request(S.GEN_SINE, bytes([3]))) != 0        # F2-O: 2 — the K3 waveform (below), 3 and above — no
    o = fam.request(S.GEN_SINE, bytes([2]))                                 # F2-O: the K3 waveform — K2 449, K1 23, the same DEV
    assert o[0] == 3 and struct.unpack_from('<III', o, 5) == (449, 3000, 23)
    fam.request(S.GEN_OFF)
    assert status(lambda: S.w16(fam, 0x1000, [0, 0])) == S.E_BAD_ARG    # waveform from the PC — no


def test_lanes_sine_five_loads_same_and_differ(fam, tmp_path):
    f = str(tmp_path / 'l.json')
    for k in range(5):
        if k:
            fam.reload_design()
        res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=f)
        r = res['lane order after loads']
    assert r.ok is True, r.steps
    h = json.load(open(f))
    assert len(h) == 5 and all(x['sine']['ok'] for x in h)
    assert all(abs(v) < 0.05 for v in h[0]['sine']['state'].values())      # model: the lanes are in their places
    fam.ctl(16, 6, 13, 0)                                                   # lane 6 shifted by 1.3 samples (like r8, k = 0)
    fam.reload_design()
    res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=f)
    r = res['lane order after loads']
    assert r.ok is False and 'DIFFERENT' in ' '.join(t for _, t in r.steps)
    assert fam.request(S.FPGA_STATUS)[130] == 0                            # generator off


def relay(fam):
    b = fam.ctl(17)
    return struct.unpack_from('<II', b) + (b[8],)


def test_lanes_sine_ch1_range_and_back(fam, tmp_path):
    """F1-S return 2 (No. 193): 1X probe — CH1 at 100 mV/div (≈ 105 codes), δ determined; 10X probe — finer steps down to 10 mV/div;
    after the step CH1 = 0; relays not more often than 5 times/s (the model counts violations), CH2 and other relays are not written."""
    res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=str(tmp_path / 'a.json'))
    h = json.load(open(tmp_path / 'a.json'))[-1]['sine']
    assert h['ok'] and h['ch1'] == [7, 0], h
    n, bad, cur = relay(fam)
    assert n == 2 and bad == 0 and cur == 0
    fam.ctl(16, 0, 0, 5)                                                    # 10X probe: 10 times smaller
    res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=str(tmp_path / 'b.json'))
    h = json.load(open(tmp_path / 'b.json'))[-1]['sine']
    assert h['ok'] and h['ch1'][0] == 7 and h['ch1'][-2] in (9, 10) and h['ch1'][-1] == 0, h
    assert relay(fam)[1] == 0 and relay(fam)[2] == 0
    assert not any(a in (0x0301, 0x0302, 0x0304, 0x0305, 0x0306, 0x0308) for a, v in fam.writes())
    assert status(lambda: S.w16(fam, 0x0300, [12])) == S.E_BAD_ARG      # outside 0…11 (S1 A7; P-8 B1 — the C1TEST list removed)
    assert status(lambda: S.w16(fam, 0x0304, [7])) == S.E_BAD_ARG       # CH2 — no


def test_ch1_position_pwm_filter(fam):
    """P-7 Z1b: CH1 position — REGW16 0x0310 exactly 2 bytes, 200…3900; anything else in 0x0300..0x03FF — refusal; the written value reads back."""
    run(fam, ('ident',))
    ok = lambda v: S.w16(fam, 0x0310, struct.pack('<H', v))                # noqa: E731
    for v in (200, 1400, 3900):
        ok(v)
        assert struct.unpack('<H', S.r16(fam, 0x0310, 2))[0] == v
    for v in (199, 3901, 0, 4095):
        assert status(lambda: ok(v)) == S.E_BAD_ARG, v
    assert status(lambda: S.w16(fam, 0x0311, [5])) == S.E_BAD_ARG          # the high byte alone
    assert status(lambda: S.w16(fam, 0x0310, [0x78])) == S.E_BAD_ARG       # one byte
    assert status(lambda: S.w16(fam, 0x0310, struct.pack('<HH', 1400, 1400))) == S.E_BAD_ARG   # length 4
    assert status(lambda: S.w16(fam, 0x0312, struct.pack('<H', 1400))) == S.E_BAD_ARG          # CH2 position
    assert status(lambda: S.w16(fam, 0x030F, b'\x00\x78\x05')) == S.E_BAD_ARG                 # a range across 0x0310
    assert struct.unpack('<H', S.r16(fam, 0x0310, 2))[0] == 3900
    assert fam.counters()['family_bad_writes'] == 0


def test_lanes_sine_clipped_goes_coarser(fam, tmp_path):
    fam.ctl(16, 0, 0, 250)                                                  # clipping at 0/255 at 100 mV/div
    run(fam, ('ident', 'clock', 'lanes'), lanes_file=str(tmp_path / 'c.json'))
    h = json.load(open(tmp_path / 'c.json'))[-1]['sine']
    assert h['ch1'][:2] == [7, 6] and h['ch1'][-1] == 0 and h['ok'], h


def test_frame_pause_only_without_output(fam):
    run(fam, ('ident',))
    S.w16(fam, 0x0A30, [0x10, 0x00])                                        # output off — allowed (M-7)


def test_lanes_sine_no_signal(fam, tmp_path):
    fam.ctl(16, 0, 0, 0, 1)                                                 # the probe is not on the generator output: no signal
    res, _ = run(fam, ('ident', 'clock', 'lanes'), lanes_file=str(tmp_path / 'l.json'))
    r = res['lane order after loads']
    assert r.ok is False and 'undetermined' in ' '.join(t for _, t in r.steps)
    assert fam.request(S.FPGA_STATUS)[130] == 0


def test_gen_sine_refused_with_output_on(fam):
    """M-10 of the F1 app review (safety rule item 10): CLK1 and the waveform — only without output/stream; with 0x0A00 bit 0 = 1 — refusal, nothing is written."""
    run(fam, ('ident',))
    S.w16(fam, 0x0A00, [1])
    n0 = len(fam.writes())
    assert status(lambda: fam.request(S.GEN_SINE, bytes([1]))) == S.E_STATE
    assert not any(a in (0x0900, 0x0902, 0x0903) for a, v in fam.writes()[n0:]) and fam.request(S.FPGA_STATUS)[130] == 0
    S.w16(fam, 0x0A00, [0])
    assert fam.request(S.GEN_SINE, bytes([1]))[0] == 3
    fam.request(S.GEN_OFF)
