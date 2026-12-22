"""F1.3-G: lane data line window — glitches by counter position (`lane_window`), down/up/down passes, return, sign.
C1TEST model: a lane at the latch boundary (ctl 23), the real line delay separate from the counter, the ldsign sign — a parameter
(−1 — the F1.2 FPGA design: "later" decreases the delay; +1 — "later" increases it, as per UG289)."""
import json
import os

import numpy as np
import pytest

from mcpscope.tools.c1.scen import lanes_sine as LS, model as M, scenarios as S

CTL_LANE_POS, CTL_LANE_BORDER, CTL_LINE_READ = 20, 23, 24


@pytest.fixture
def fam():
    m = M.ModelLink()
    yield m
    m.close()


VERIFIED_IMG = (444426, 0xD2AEE5BE)          # the F1.4 image (verified_signs.json)


def prep(m, pos=0, dsign=-1, border=(5,), width=40, pct=15, lanes=(3, 5), image=True):
    if image:
        m.set_image(True, *VERIFIED_IMG)
    for ln in lanes:
        m.ctl(CTL_LANE_POS, ln, pos)
        m.ctl(CTL_LANE_BORDER, ln, width if ln in border else 0, pct, dsign & 0xFF)


def vfile(m, tmp):
    """An additional list of verified builds for the model: the F1.4 image and the model USERCODE (the default list has 0xF101)."""
    p = os.path.join(str(tmp), 'verified_model.json')
    S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    uc = int(S.lw_regs(m)['USERCODE'], 16) & 0xFFFF
    json.dump(dict(designs=[dict(sha256='0' * 64, len=VERIFIED_IMG[0], crc32='%08x' % VERIFIED_IMG[1], usercode='0x%04X' % uc)]), open(p, 'w'))
    return p


def go(m, tmp, **kw):
    kw.setdefault('verified', vfile(m, tmp))
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp), freqs=(1000000,))
    # F1.4-E (rule 3): after TB_SET the app sets the edge and the lane lines from the calibration file, without the file — the reset
    # values. The initial model positions are the state right before the scenario: set after the clock step (the step counter — of the scenario only).
    pos0, e0 = list(m.ctl(33)[2:10]), m.ctl(33)[0]
    for ln in range(8):                                # before the clock — reset values: the application has nothing to step
        m.ctl(CTL_LANE_POS, ln, 0)
    res = {r.name: r for r in S.run(m, ctx, ('ident', 'clock'))}
    for ln in range(8):
        m.ctl(CTL_LANE_POS, ln, pos0[ln])
    if e0:                                             # the previous edge 0x0100 (set_0100) — also after the clock, as the PC would set it
        m.request(S.REGW16, b'\x00\x01' + bytes([e0]))
    m.lw_mark = len(m.writes())                        # the scenario writes to 0x0100 — after this mark (edge_writes)
    res.update({r.name: r for r in S.run(m, ctx, ('lane_window',), lane_window=dict(lanes=(3, 5), **kw))})
    return res['ADC lane data line window'], ctx


def line(m, ln):
    return m.ctl(CTL_LINE_READ, ln)[0]


def test_positions_plan():
    pl = dict(S.lw_positions(20, 8))
    assert pl['down'] == [20, 12, 4, 0] and pl['up'][0] == 0 and pl['up'][-1] == 127 and pl['down2'][-1] == 20
    assert dict(S.lw_positions(0, 8))['down'] == [0]            # from zero down — one point (end stop)


def test_trend_and_direction():
    assert S.lw_trend([(0, 1900), (8, 1800), (16, 100), (24, 10), (32, 10), (40, 10)])[0] == 'falling'
    assert S.lw_trend([(0, 10), (8, 10), (16, 100), (24, 1800), (32, 1900), (40, 1900)])[0] == 'rising'
    assert S.lw_trend([(0, 1900), (8, 1890), (16, 1910), (24, 1900)])[0] == 'flat'
    assert S.lw_trend([(0, 3), (8, 5), (16, 0)])[0] == 'flat'          # noise without a boundary
    assert 'up' in S.lw_direction({'down': 'flat', 'up': 'falling'})
    assert 'down' in S.lw_direction({'down': 'rising', 'up': 'flat', 'down2': 'rising'})
    assert 'disagree' in S.lw_direction({'up': 'falling', 'down2': 'rising'})
    assert 'do not change in any' in S.lw_direction({'down': 'flat', 'up': 'flat'})


def test_bad_count_method():
    fo, n = 1 / 890.4, 6000
    j = np.arange(n)
    y = np.round(128 + 52 * np.sin(2 * np.pi * fo * (1600.0 + 8.0 * j + 3)))
    clean = LS.bad_count(list(y), 100, 3, fo)
    assert clean['bad'] == 0 and clean['resid'] < 1
    bad = y.copy()
    bad[::7] = bad[::7] + 16                                    # every seventh — a deviation of 16 codes (≈ 14 %)
    b = LS.bad_count(list(bad), 100, 3, fo)
    assert b['bad'] == len(bad[::7]) and b['resid'] < 1
    small = y.copy()
    small[::7] += 3                                             # 3 codes — not a glitch (threshold 4)
    assert LS.bad_count(list(small), 100, 3, fo)['bad'] == 0


def test_f12_sign_reversed_shows_stuck_up_pass(fam, tmp_path):
    """The F1.2 FPGA design (reversed sign): from 0 the "down" pass is one point, "up" — glitches do not change (the line is at the end stop), "down" from 127 — they decrease
    as the counter moves down. The table shows this, the result is "towards down"."""
    prep(fam, pos=0, dsign=-1)
    r, ctx = go(fam, tmp_path, step=8, reps=2)
    w = [(ok, t) for ok, t in r.steps if t.startswith('WARNING')]
    assert len(w) == 1 and w[0][0] is False and 'reload the FPGA design' in w[0][1] and 'reversed sign' in w[0][1]   # № 252
    # No. 266: on the F1.2 FPGA design model the "up" pass does not move the line (no band), "down2" does: the lane 5 result — the passes disagree
    assert r.ok is False and [t[:8] for ok, t in r.steps if not ok and not t.startswith('WARNING')] == ['lane 5: ']
    assert r.data['lanes']['5']['agree'] is False and r.data['lanes']['3']['agree'] is True
    assert json.load(open(os.path.join(str(tmp_path), 'lane_window_summary.json')))['line_state'].startswith('unknown')
    d = r.data['lanes']['5']
    assert d['trends'] == {'down': 'too few points', 'up': 'flat', 'down2': 'rising'}
    assert 'down' in d['direction'] and 'counter ↓' in d['direction']
    up = {x['pos']: x['mean'] for x in d['table']['up']}
    assert min(up.values()) > 1500                              # 15 % of 12 272 ≈ 1840 — going up the glitches did not go away
    dn = {x['pos']: x['mean'] for x in d['table']['down2']}
    assert dn[127] > 1500 and dn[0] < 50                        # while on the return down they did
    assert r.data['lanes']['3']['trends']['down2'] == 'flat'      # a lane without a boundary
    assert not any('valid' in t for _, t in r.steps)


def test_ug289_sign_up_pass_clears(fam, tmp_path):
    prep(fam, pos=0, dsign=+1)
    r, _ = go(fam, tmp_path, step=8, reps=2)
    assert any(t.startswith('WARNING') and ok for ok, t in r.steps)       # the warning is always there, not a "failure" with a correct sign
    d = r.data['lanes']['5']
    assert d['trends']['up'] == 'falling' and 'up' in d['direction'] and 'counter ↑' in d['direction']


def test_counter_and_generator_restored(fam, tmp_path):
    prep(fam, pos=40, dsign=-1)
    r, ctx = go(fam, tmp_path, step=16, reps=1)
    assert [S.lane_pos(fam, ln) for ln in (3, 5)] == [40, 40] and r.data['end'] == r.data['p0']
    assert fam.request(S.FPGA_STATUS)[130] == 0 and S.r16(fam, 0x0300, 1) == b'\x00'
    raw = json.load(open(os.path.join(str(tmp_path), 'lane_window_L5_raw.json')))        # raw frames — before evaluation
    assert raw['rows'] and 'data' in raw['rows'][0] and 'bad' not in raw['rows'][0]      # no evaluation in the file yet
    assert os.path.exists(os.path.join(str(tmp_path), 'lane_window_table.tsv'))


def test_steps_not_acting_stops_and_returns(fam, tmp_path):
    prep(fam, pos=40)
    fam.ctl(21, 0xFF, 30, 2)                                    # lstuck = 2: steps have no effect
    r, _ = go(fam, tmp_path, step=16, reps=1)
    assert r.ok is False and any('steps have no effect' in t for ok, t in r.steps if not ok)
    assert [S.lane_pos(fam, ln) for ln in (3, 5)] == [40, 40]
    assert fam.request(S.FPGA_STATUS)[130] == 0


def test_cli_needs_out_dir_and_wifi():
    from mcpscope.tools.c1.scen import run as R
    with pytest.raises(SystemExit, match='out-dir'):
        R.main(['--lane-window', '--port', 'model'], env={})
    with pytest.raises(SystemExit, match='Wi-Fi'):
        R.main(['--lane-window', '--port', 'usb', '--out-dir', '/nonexistent/x'], env={})


def test_frame_failure_midway_returns_counter(fam, tmp_path, monkeypatch):
    """Frame not accepted in the middle of a pass (the counter far from the initial one): return to the initial position, generator off, CH1 = 0."""
    prep(fam, pos=40, dsign=-1)
    real, n = S.lane_frame, [0]

    def lf(link, ln, lines=1):
        n[0] += 1
        if n[0] > 5:                                            # after the CH1 range selection and several positions
            return None
        return real(link, ln, lines)
    monkeypatch.setattr(S, 'lane_frame', lf)
    r, _ = go(fam, tmp_path, step=8, reps=1)
    assert r.ok is False and any('frame not accepted' in t for ok, t in r.steps if not ok)
    assert [S.lane_pos(fam, ln) for ln in (3, 5)] == [40, 40]
    assert fam.request(S.FPGA_STATUS)[130] == 0 and S.r16(fam, 0x0300, 1) == b'\x00'


def test_sign_reversed_only_when_passes_asymmetric():
    """F1.4-D (F1.4b, 950 MS/s): lane 3 — "rising/rising" (result "down"), lane 5 — "falling/falling", lanes without a boundary — "flat":
    the sign is correct, the No. 252 warning is not a defect. The F1.2 FPGA design — "flat/rising" — a defect."""
    t = lambda a, b: {'down': 'too few points', 'up': a, 'down2': b}
    assert not S.lw_sign_reversed(t('rising', 'rising')) and not S.lw_sign_reversed(t('falling', 'falling'))
    assert not S.lw_sign_reversed(t('flat', 'flat')) and not S.lw_sign_reversed(t('rising', 'flat'))
    assert S.lw_sign_reversed(t('flat', 'rising')) and S.lw_sign_reversed(t('flat', 'falling'))


def set_0100(m, v):
    """The previous 0x0100 value "of the build": FPGA design admission (FPGA_ARM) → write."""
    ok, o = S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    assert ok, o
    m.request(S.REGW16, b'\x00\x01' + bytes([v]))


def edge_writes(m):
    """Writes to 0x0100 by the scenario itself (after the clock step in go: TB_SET writes 0x0100 itself per rule 3, F1.4-E)."""
    return [v for a, v in m.writes()[getattr(m, 'lw_mark', 0):] if a == 0x0100]


def test_lw_edge_written_logged_and_restored(fam, tmp_path):
    """F1.4-D: --lw-edge — the previous 0x0100 is read, the mask is written and read back, restored after the scenario; the log and JSON have the registers and USERCODE."""
    set_0100(fam, 0x55)                                           # the previous value of the build (to check the restore)
    prep(fam, pos=0, dsign=+1)
    r, _ = go(fam, tmp_path, step=8, reps=2, edge=0xFF)
    txt = '\n'.join(t for _, t in r.steps)
    assert S.r16(fam, 0x0100, 1)[0] == 0x55 and edge_writes(fam) == [0xFF, 0x55]
    assert 'was 0x55, written 0xFF, read 0xFF' in txt and '0x0100 restored: 0x55' in txt
    assert all(k in r.data['regs'] for k in ('0x0100', '0x0102', '0x0118', 'USERCODE')) and r.data['regs']['0x0100'] == '0xFF'
    js = json.load(open(os.path.join(str(tmp_path), 'lane_window_summary.json')))
    assert js['regs']['USERCODE'].startswith('0x') and js['edge'] == 255


def test_lw_edge_absent_does_not_touch_0100(fam, tmp_path):
    prep(fam, pos=0, dsign=+1)
    r, _ = go(fam, tmp_path, step=8, reps=2)
    assert len(edge_writes(fam)) == 0 and r.data['regs']['0x0100']


def test_lw_edge_invalid_refused_without_write(fam, tmp_path):
    for bad in (0x100, -1, '3'):
        r, _ = go(fam, tmp_path, step=8, reps=2, edge=bad)
        assert r.ok is False and '0x0100 not touched' in r.steps[0][1]
        assert len(edge_writes(fam)) == 0


def test_lw_edge_restored_on_failure(fam, tmp_path, monkeypatch):
    """A failure in the middle of a measurement (frame not accepted / link exception): 0x0100 is restored anyway."""
    set_0100(fam, 0x33)
    prep(fam, pos=0, dsign=+1)
    monkeypatch.setattr(S, 'lane_frame', lambda *a, **k: None)
    r, _ = go(fam, tmp_path, step=8, reps=2, edge=0xAA)
    assert r.ok is False and S.r16(fam, 0x0100, 1)[0] == 0x33
    assert any('restored: 0x33' in t for _, t in r.steps)

    def boom(*a, **k):
        raise RuntimeError('link drop')
    monkeypatch.setattr(S, 'lane_frame', boom)
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp_path), freqs=(1000000,))
    try:
        S.s_lane_window(fam, ctx, lanes=(3,), edge=0xAA)
    except RuntimeError:
        pass
    assert S.r16(fam, 0x0100, 1)[0] == 0x33


@pytest.mark.parametrize('pos,width,pct', [(40, 10, 15), (64, 40, 15), (40, 40, 3), (20, 20, 15), (100, 40, 15)])
def test_f12_reversed_sign_nonzero_p0_not_passed(pos, width, pct, tmp_path):
    """F1.4-D review: the F1.2 FPGA design (reversed sign) with p0 > 0 — glitches rise in both passes; the result is not "passed" (band edges / the same positions).
    Not distinguishable by the table: a mirror around p0 with p0 ≈ 64 and after the end stop (the passes are the same)."""
    m = M.ModelLink()
    try:
        prep(m, pos=pos, dsign=-1, width=width, pct=pct)
        r, _ = go(m, tmp_path, step=8, reps=1)
        assert r.ok is False and r.data['lanes']['5']['agree'] is False
    finally:
        m.close()


def test_edges_must_match_not_just_intersect():
    """The bands overlap near 127, but the lower edges differ by 40 positions — they disagree; an edge clipped by the pass edge is not compared."""
    ps = lambda lo: [(p, 3000.0 if p >= lo else 5.0) for p in range(0, 128, 8)]      # 80 → 6 points of 16 — background 5
    v = S.lw_lane_verdict({'up': ps(80), 'down2': ps(120)}, 8)
    assert not v['agree']
    dn = [(p, 3000.0 if p >= 80 else 5.0) for p in range(127, 0, -8)]        # "down2" ends at p0 = 7; the edge 80→87 is not clipped (tolerance step)
    assert S.lw_lane_verdict({'up': ps(80), 'down2': dn}, 8)['agree']


def test_down_vs_up_same_counters():
    up = [(p, 5.0) for p in range(0, 128, 8)]
    dn = [(p, 3000.0 if p in (40, 32) else 5.0) for p in range(64, -1, -8)]
    v = S.lw_lane_verdict({'down': dn, 'up': up, 'down2': up}, 8)
    assert not v['agree'] and 'at the same counter positions' in v['why']


def test_sign_not_verified_refuses_but_writes_data(fam, tmp_path):
    """F1.4-D: the build is not in the verified list (No. 252) — data are written, the result is "failed", no position proposals."""
    for img in ((False, 0, 0), (True, 444426, 0x12345678), (True, 100, 0xD2AEE5BE), (False, 444426, 0xD2AEE5BE)):
        prep(fam, pos=0, dsign=+1, image=False)
        fam.set_image(*img)
        r, ctx = go(fam, tmp_path, step=8, reps=2)
        assert r.ok is False and r.data['sign_verified'] is False and set(r.data['suggest'].values()) == {None}
        assert any('line sign not verified (No. 252)' in t and not ok for ok, t in r.steps)
        js = json.load(open(os.path.join(str(tmp_path), 'lane_window_summary.json')))
        assert js['sign_verified'] is False and os.path.exists(os.path.join(str(tmp_path), 'lane_window_L5_raw.json'))
        assert js['lanes']['5']['suggest_unverified'] is not None or js['lanes']['5']['band'] is not None


def test_sign_verified_passes_and_extra_list(fam, tmp_path):
    prep(fam, pos=0, dsign=+1)
    r, _ = go(fam, tmp_path, step=8, reps=2)
    assert r.data['sign_verified'] is True and r.data['suggest']['3'] is not None
    assert r.data['image'] == dict(loaded_now=True, len=444426, crc=0xD2AEE5BE)
    # the default list: the image is the same, but the model USERCODE is not 0xF101 — not verified (USERCODE check)
    r, _ = go(fam, tmp_path, step=8, reps=2, verified=None)
    assert r.data['sign_verified'] is False and r.ok is False
    assert S.lw_verified_designs()[0]['crc32'] == 0xD2AEE5BE and S.lw_verified_designs()[0]['usercode'] == 0xF101


def test_match_design_usercode_and_block_checks(fam):
    d = S.lw_verified_designs()
    img = dict(loaded_now=True, len=444426, crc=0xD2AEE5BE)
    assert S.lw_match_design(img, 0xF101, d) and S.lw_match_design(img, 0x0000F101, d) and S.lw_match_design(img, 0x01F1, d)
    assert S.lw_match_design(img, 0xC401, d) == [] and S.lw_match_design(dict(img, loaded_now=False), 0xF101, d) == []
    assert S.lw_match_design(None, 0xF101, d) == []
    # boot block: a wrong block CRC, a short answer → "not read", no exception
    fam.set_image(True, *VERIFIED_IMG, valid=False)
    assert S.lw_design_ident(fam) is None
    fam.set_image(True, *VERIFIED_IMG)
    assert S.lw_design_ident(fam) == dict(loaded_now=True, len=444426, crc=0xD2AEE5BE)
    real = S.mem
    S.mem = lambda link, a, n: b'\0' * 100
    try:
        assert S.lw_design_ident(fam) is None
    finally:
        S.mem = real


@pytest.mark.parametrize('pos', [20, 64, 100])
def test_correct_sign_nonzero_p0_passes(pos, tmp_path):
    """Review: correct sign, p0 ≥ 20: "down2" ends at p0 and does not see the band below — comparison in the common range, no defect."""
    m = M.ModelLink()
    try:
        prep(m, pos=pos, dsign=+1)
        r, _ = go(m, tmp_path, step=8, reps=2)
        assert r.data['lanes']['5']['agree'] is True and r.ok is True, [t for ok, t in r.steps if not ok]
    finally:
        m.close()


def test_common_range_clips_bands():
    up = [(p, 3000.0 if 8 <= p <= 24 else 5.0) for p in range(0, 128, 8)]
    dn = [(p, 5.0) for p in range(127, 39, -8)]                       # p0 = 47: the band 8…24 is below the "down2" range — not compared
    assert S.lw_lane_verdict({'up': up, 'down2': dn}, 8)['agree']
    up2 = [(p, 3000.0 if 64 <= p <= 80 else 5.0) for p in range(0, 128, 8)]
    assert not S.lw_lane_verdict({'up': up2, 'down2': dn}, 8)['agree']   # in the common range only one pass has a band
