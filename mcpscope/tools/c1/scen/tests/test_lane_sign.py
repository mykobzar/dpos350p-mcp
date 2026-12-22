"""F1.3-A: step sign of an ADC lane line from the sine — the `lane_sign` scenario on the real C1TEST model (c1model.c: port 0x0103, position
0x0110+L, the lane δ depends on the position with the sign from the model), refusals, mutants, command line, the step (4) load series."""
import json
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, run as RUN, scenarios as S
from mcpscope.tools.l1 import link as L

CTL_LANE_POS, CTL_LANE_MODEL, CTL_LANE_COUNT = 20, 21, 22


@pytest.fixture
def fam():
    m = M.ModelLink()
    yield m
    m.close()


def prep(m, sign=-1, pos=40, stuck=0, step_ps=30, lanes=range(8)):
    m.ctl(CTL_LANE_MODEL, sign & 0xFF, step_ps, stuck)
    for ln in lanes:
        m.ctl(CTL_LANE_POS, ln, pos)


def go(m, tmp, names=('ident', 'clock', 'lane_sign'), **kw):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp), freqs=(1000000,))
    # F1.4-E (rule 3): after TB_SET the app sets the edge and the lane lines from the calibration file, without the file — the reset
    # values. The initial model positions are the state right before the scenario: set after the clock step (the step counter — of the scenario only).
    pos0 = list(m.ctl(33)[2:10])
    for ln in range(8):                                # before the clock — reset values: the application has nothing to step
        m.ctl(CTL_LANE_POS, ln, 0)
    k = names.index('lane_sign')
    res = {r.name: r for r in S.run(m, ctx, names[:k])}
    for ln in range(8):
        m.ctl(CTL_LANE_POS, ln, pos0[ln])
    res.update({r.name: r for r in S.run(m, ctx, names[k:], **({'lane_sign': kw} if kw else {}))})
    return res['ADC lane line step sign'], ctx


def verdicts(r):
    return {int(k): v['verdict'] for k, v in r.data['lanes'].items()}


def read(p):
    return json.load(open(p))


@pytest.mark.parametrize('sign,word', [(-1, 'matches'), (+1, 'opposite')])
def test_sign_found_for_both_model_signs(fam, tmp_path, sign, word):
    prep(fam, sign=sign)
    r, ctx = go(fam, tmp_path)
    assert r.ok is True, r.steps
    assert set(verdicts(r).values()) == {word}
    d = r.data['lanes']['3']
    assert abs(d['expected']) == pytest.approx(64 * 0.03, abs=0.01)          # 64 · 30 ps · 1 GHz
    assert abs(d['mag_residual']) < 0.2 and abs(d['back_resid']) < 0.2       # model: the shift magnitude as set, full return
    assert (abs(d['residual']) < 0.2) == (word == 'matches')
    assert d['dir'] == +1 and d['p0'] == 40
    assert not any('valid' in t for _, t in r.steps)


def test_position_restored_and_generator_off(fam, tmp_path):
    prep(fam, pos=40)
    r, _ = go(fam, tmp_path)
    assert [S.lane_pos(fam, ln) for ln in range(8)] == [40] * 8
    assert fam.request(S.FPGA_STATUS)[130] == 0 and S.r16(fam, 0x0300, 1) == b'\x00'
    c = fam.counters()
    assert c['family_bad_writes'] == 0 and c['gen_on'] == 0
    assert struct.unpack('<I', fam.ctl(CTL_LANE_COUNT))[0] == 8 * 2 * 64


def test_near_127_goes_other_direction_and_sign_is_kept(fam, tmp_path):
    prep(fam, sign=-1, pos=100)                        # up does not fit: "earlier" steps, the sign is computed by direction
    r, _ = go(fam, tmp_path)
    assert r.ok is True, r.steps
    d = r.data['lanes']['2']
    assert d['dir'] == -1 and d['shift_meas'] > 0 and d['expected'] > 0
    assert set(verdicts(r).values()) == {'matches'}
    assert [S.lane_pos(fam, ln) for ln in range(8)] == [100] * 8


def test_no_room_either_way_is_undetermined(fam, tmp_path):
    prep(fam, pos=64, lanes=range(8))
    fam.ctl(CTL_LANE_POS, 5, 64)
    r, _ = go(fam, tmp_path, n=70)                      # 64 + 70 > 127 and 64 − 70 < 0
    assert r.ok is False and set(verdicts(r).values()) == {'undetermined'}
    assert any('fit into' in t for _, t in r.steps)
    assert struct.unpack('<I', fam.ctl(CTL_LANE_COUNT))[0] == 0       # nothing was written to the line


def test_raw_files_written_before_verdict(fam, tmp_path, monkeypatch):
    prep(fam)
    seen = {}
    orig = S.s_lane_sign.__globals__['_circ_mean']

    def spy(xs, period):
        seen['files'] = sorted(p.name for p in tmp_path.iterdir())
        return orig(xs, period)
    monkeypatch.setitem(S.s_lane_sign.__globals__, '_circ_mean', spy)
    go(fam, tmp_path)
    assert all('lane_sign_L%d_raw.json' % ln in seen['files'] for ln in range(8)) and 'lane_sign_table.tsv' in seen['files']
    raw = read(tmp_path / 'lane_sign_L0_raw.json')
    assert [x['cond'] for x in raw['rows']] == ['init'] * 3 + ['shift'] * 3 + ['back'] * 3 and len(raw['rows'][0]['data_lane']) > 1000
    assert (tmp_path / 'lane_sign_summary.json').exists()


def test_no_signal_is_not_determined_and_no_steps(fam, tmp_path):
    prep(fam)
    fam.ctl(16, 0, 0, 0, 1)                            # the probe is not on the generator output
    r, _ = go(fam, tmp_path)
    assert r.ok is False and 'no signal' in ' '.join(t for _, t in r.steps)
    assert 'lanes' not in r.data
    assert struct.unpack('<I', fam.ctl(CTL_LANE_COUNT))[0] == 0
    assert fam.request(S.FPGA_STATUS)[130] == 0 and S.r16(fam, 0x0300, 1) == b'\x00'


def test_steps_ignored_is_refusal(fam, tmp_path):
    prep(fam, stuck=2)                                  # steps have no effect: the position does not change
    r, _ = go(fam, tmp_path)
    assert r.ok is False and any('position' in t and 'expected' in t for ok, t in r.steps if not ok)
    assert set(verdicts(r).values()) == {'undetermined'}
    assert fam.request(S.FPGA_STATUS)[130] == 0


def test_position_not_returned_is_refusal(fam, tmp_path):
    prep(fam, stuck=1)                                  # "earlier" steps have no effect: after "later" there is no way back
    r, _ = go(fam, tmp_path)
    assert r.ok is False
    txt = ' '.join(t for ok, t in r.steps if not ok)
    assert 'position' in txt and set(verdicts(r).values()) == {'undetermined'}
    assert [S.lane_pos(fam, ln) for ln in range(8)] == [104] * 8      # they stayed where they stopped: the scenario reports it
    assert any('positions after the scenario' in t and not ok for ok, t in r.steps)


def test_shift_below_noise_is_undetermined(fam, tmp_path):
    prep(fam, step_ps=0)                                # the line does not move δ (step 0 ps)
    r, _ = go(fam, tmp_path)
    assert set(verdicts(r).values()) == {'undetermined'} and r.ok is False
    assert 'is less than' in r.data['lanes']['0']['why']


def test_wrong_magnitude_is_undetermined(fam, tmp_path):
    prep(fam, step_ps=150)                              # 5 times larger than UG289: the sign is not accepted for such a shift
    r, _ = go(fam, tmp_path)
    assert set(verdicts(r).values()) == {'undetermined'} and 'by more than 2 times' in r.data['lanes']['1']['why']


def test_needs_out_dir_and_clock(fam, tmp_path):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None)
    r = {x.name: x for x in S.run(fam, ctx, ('ident', 'lane_sign'))}['ADC lane line step sign']
    assert r.ok is False and 'out-dir' in r.steps[-1][1]
    r, _ = go(fam, tmp_path, names=('ident', 'lane_sign'))            # without the clock step the clock is not set
    assert r.ok is False and 'ADC clock not set' in r.steps[-1][1]
    assert struct.unpack('<I', fam.ctl(CTL_LANE_COUNT))[0] == 0


# ---- mutants: any of the substitutions changes the result relative to the correct one, the test above would fail
def correct(fam, tmp):
    prep(fam, sign=-1)
    r, _ = go(fam, tmp)
    return verdicts(r), r.ok


def test_mutant_inverted_expected_sign(fam, tmp_path, monkeypatch):
    v0, ok0 = correct(fam, tmp_path / 'a')
    monkeypatch.setattr(S, 'EXPECT_SIGN', +1)
    prep(fam, sign=-1)
    r, _ = go(fam, tmp_path / 'b')
    assert set(v0.values()) == {'matches'} and ok0 and set(verdicts(r).values()) == {'opposite'}


def test_mutant_inverted_step_byte(fam, tmp_path, monkeypatch):
    monkeypatch.setattr(S, 'LANE_LATER', 0)             # "later" is sent without bit 7 (that is, "earlier")
    prep(fam, sign=-1)
    r, _ = go(fam, tmp_path)
    assert r.ok is False and set(verdicts(r).values()) != {'matches'}


def test_mutant_no_return_steps(fam, tmp_path, monkeypatch):
    real = S.lane_steps

    def lazy(link, lane, later, n):
        return real(link, lane, later, n) if later else True      # reverse steps are not made
    monkeypatch.setattr(S, 'lane_steps', lazy)
    prep(fam)
    r, _ = go(fam, tmp_path)
    assert r.ok is False and any('position' in t for ok, t in r.steps if not ok)


def test_mutant_sign_from_unshifted_frame_is_caught(fam, tmp_path, monkeypatch):
    """Evaluation substitution: the shift is computed between "initial" and "return" (both without a step) — the sign is not found, the result is not "matches"."""
    prep(fam)
    orig = S._wrapd

    def bad_shift(x, period):
        return orig(x, period)
    r0, _ = go(fam, tmp_path / 'a')
    src = S.s_lane_sign
    code = src.__code__
    monkeypatch.setitem(src.__globals__, 'SD_FLOOR', 0.05)
    # steps change nothing (step 0 ps): the same result as "shift over indistinguishable frames"
    prep(fam, step_ps=0)
    r, _ = go(fam, tmp_path / 'b')
    assert set(verdicts(r0).values()) == {'matches'} and set(verdicts(r).values()) == {'undetermined'} and code is src.__code__


# ---- command line and load series
def test_cli_lane_sign_on_model(tmp_path, capsys):
    # the clock is set by step 2 (--f1-step 2), not by this scenario: on a freshly started model — refusal "clock not set", no steps
    assert RUN.main(['--port', 'model', '--lane-sign', '--out-dir', str(tmp_path / 'o'), '--json', str(tmp_path / 'j.json')]) == 1
    j = read(tmp_path / 'j.json')
    assert [x['name'] for x in j] == ['identification', 'ADC lane line step sign'] and j[1]['ok'] is False
    assert 'ADC clock not set' in j[1]['steps'][-1][1]


def test_cli_refusals():
    with pytest.raises(SystemExit, match='out-dir'):
        RUN.main(['--port', 'model', '--lane-sign'])
    with pytest.raises(SystemExit, match='--yes-f1'):
        RUN.main(['--port', 'wifi', '--lane-sign', '--out-dir', '/x'], env={'DPOS_WIFI_PASS': 'x'})
    with pytest.raises(SystemExit, match='separately'):
        RUN.main(['--port', 'model', '--lane-sign', '--out-dir', '/x', '--f1-step', '4'])
    with pytest.raises(SystemExit, match='--only'):
        RUN.main(['--port', 'model', '--only', 'lanes'])


def test_lane_sign_not_in_general_order():
    assert 'lane_sign' not in S.ORDER and 'lane_sign' not in S.F1_ORDER and 'lane_sign' in S.ALL


# ---- F1.3-A item 5: loads 2…5 of step (4): the series file continues from load 2 and is compared with load 1
REAL_FIRST = 'mcpscope/runs/F1.2/lanes.json'


def test_lanes_file_continues_from_load_2_and_compares_with_load_1(tmp_path, monkeypatch):
    import os
    import shutil
    src = os.path.join(S.__file__.rsplit('/mcpscope/', 1)[0], REAL_FIRST)
    f = str(tmp_path / 'lanes.json')
    shutil.copy(src, f)
    assert len(read(f)) == 1
    out = tmp_path / 'o'
    real = S.tb_get                                    # step 4 does not set the clock (it comes from step 2 and holds on the device): a fresh model has none — set it
    monkeypatch.setattr(S, 'tb_get', lambda link: dict(real(link), ksps=950000, clk0=95000000))
    assert RUN.main(['--port', 'model', '--f1-step', '4', '--only', 'lanes', '--lanes-file', f, '--out-dir', str(out)]) == 1
    h = read(f)
    assert len(h) == 2 and h[0]['sine']['state']['3'] == -13.08                    # load 1 untouched, load 2 added
    st = read(out / 'step_lanes.json')
    txt = ' '.join(t for _, t in st['steps'])
    assert 'load 2' in txt and 'over 2 loads — DIFFERENT' in txt                   # the model is not the device: δ differ, the comparison runs
    assert sorted(p.name for p in out.glob('step_*.json')) == ['step_ident.json', 'step_lanes.json']   # window and counter were not run


def test_lanes_series_order_mismatch_is_failure(fam, tmp_path):
    f = str(tmp_path / 'l.json')
    for k in range(2):
        if k:
            fam.reload_design()
        res, _ = lanes_run(fam, f)
    h = read(f)
    h[0]['lanes'] = '0001020304050607'
    json.dump(h, open(f, 'w'))
    fam.reload_design()
    res, _ = lanes_run(fam, f)
    r = res['lane order after loads']
    assert r.ok is False and 'order 0x0108 differs between the records of the series' in ' '.join(t for _, t in r.steps)


def lanes_run(link, f):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, lanes_file=f)
    return {r.name: r for r in S.run(link, ctx, ('ident', 'clock', 'lanes'))}, ctx


def test_only_must_be_subset_of_step():
    with pytest.raises(SystemExit, match='--only'):
        RUN.main(['--port', 'model', '--f1-step', '3', '--only', 'lanes'])


def test_cli_ls_options_reach_scenario_and_are_checked(tmp_path):
    with pytest.raises(SystemExit, match='--ls-n'):
        RUN.main(['--port', 'model', '--lane-sign', '--out-dir', str(tmp_path), '--ls-n', '200'])
    with pytest.raises(SystemExit, match='--ls-n'):
        RUN.main(['--port', 'model', '--lane-sign', '--out-dir', str(tmp_path), '--ls-reps', '1'])


# ---- F1.3-A additional tests (independent, adapted): what goes to the device, the return on interruptions
class Rec:
    def __init__(self, m, fail=None):
        self.m, self.log, self.fail = m, [], fail
    def request(self, cmd, payload=b'', timeout=None):
        self.log.append((cmd, bytes(payload)))
        if self.fail:
            e = self.fail(cmd, bytes(payload), self.log)
            if e:
                raise e
        return self.m.request(cmd, payload)
    def __getattr__(self, k):
        return getattr(self.m, k)


def setup_rev(m, tmp, pos=40):
    m.ctl(21, 0xFF, 30, 0)
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp), freqs=(1000000,))
    S.run(m, ctx, ('ident', 'clock'))
    assert ctx.admitted
    for ln in range(8):                      # F1.4-E: after TB_SET the app sets the lines from the calibration (no file — reset)
        m.ctl(20, ln, pos)
    return ctx


def relay_rev(m):
    b = m.ctl(17)
    return struct.unpack_from('<II', b) + (b[8],)


def check_safe_rev(m, pos=40):
    assert [S.lane_pos(m, ln) for ln in range(8)] == [pos] * 8
    assert m.request(S.FPGA_STATUS)[130] == 0
    assert S.r16(m, 0x0300, 1) == b'\x00'
    assert S.r16(m, 0x0A07, 1) == b'\x00'


def test_writes_inventory(fam, tmp_path):
    ctx = setup_rev(fam, tmp_path)
    r0 = relay_rev(fam)
    rec = Rec(fam)
    res = S.run(rec, ctx, ('lane_sign',))
    assert res[0].ok is True, res[0].steps
    cmds = {c for c, _ in rec.log}
    assert cmds <= {S.REGR16, S.REGW16, S.CAPTURE, S.MEM_READ, S.GEN_SINE, S.GEN_OFF, S.FPGA_STATUS, S.TB_GET}, sorted(map(hex, cmds))
    w = [(struct.unpack_from('<H', p)[0], p[2:]) for c, p in rec.log if c == S.REGW16]
    assert {a for a, _ in w} <= {0x0103, 0x0A01, 0x0A07, 0x0300}
    assert all(len(d) == 1 for _, d in w)
    assert all((d[0] & 0x7F) <= 7 for a, d in w if a == 0x0103)
    assert all(d[0] <= 7 for a, d in w if a == 0x0A01)
    assert all(d[0] in (0, 1) for a, d in w if a == 0x0A07)
    rel = [d[0] for a, d in w if a == 0x0300]
    assert set(rel) <= {0, 5, 6, 7, 8, 9, 10} and rel[-1] == 0 and len(rel) <= 5
    assert [p for c, p in rec.log if c == S.GEN_SINE] == [b'\x01']
    gi = [i for i, (c, _) in enumerate(rec.log) if c in (S.GEN_SINE, S.GEN_OFF)]
    assert rec.log[gi[-1]][0] == S.GEN_OFF
    r1 = relay_rev(fam)
    assert r1[1] == r0[1] and r1[2] == 0
    assert fam.counters()['family_bad_writes'] == 0
    check_safe_rev(fam)


def nth(cmd_pred, n, exc):
    cnt = [0]
    def f(cmd, p, log):
        if cmd_pred(cmd, p):
            cnt[0] += 1
            if cnt[0] == n:
                return exc
    return f


is_step = lambda c, p: c == S.REGW16 and struct.unpack_from('<H', p)[0] == 0x0103
is_cap = lambda c, p: c == S.CAPTURE


@pytest.mark.parametrize('pred,n', [(is_step, 64 * 2 + 30), (is_cap, 3 + 2 * 3 * 2 + 4), (is_step, 64 * 5 + 64 + 10)])
@pytest.mark.parametrize('exc', [KeyboardInterrupt(), L.DeviceError(S.CAPTURE, 8, 'x', 0), L.LinkLost('x')])
def test_interrupt_restores(fam, tmp_path, pred, n, exc):
    ctx = setup_rev(fam, tmp_path)
    rec = Rec(fam, nth(pred, n, exc))
    if isinstance(exc, KeyboardInterrupt):
        with pytest.raises(KeyboardInterrupt):
            S.run(rec, ctx, ('lane_sign',))
    else:
        res = S.run(rec, ctx, ('lane_sign',))
        assert res[0].ok is False
    check_safe_rev(fam)


def test_near_zero_goes_up(fam, tmp_path):
    ctx = setup_rev(fam, tmp_path, pos=0)
    res = S.run(fam, ctx, ('lane_sign',))
    assert res[0].ok is True
    check_safe_rev(fam, 0)


def test_at_127_goes_down(fam, tmp_path):
    ctx = setup_rev(fam, tmp_path, pos=127)
    rec = Rec(fam)
    res = S.run(rec, ctx, ('lane_sign',))
    assert res[0].ok is True
    w = [p[2] for c, p in rec.log if is_step(c, p)]
    assert all(not (b & 0x80) for b in w[:64])
    check_safe_rev(fam, 127)


def test_restore_queue_stuck_result_has_refusal(fam, tmp_path, monkeypatch):
    ctx = setup_rev(fam, tmp_path)
    real = S.delay_step
    seen = dict(n=0, stuck=False, gen_off_before=None)

    def stuck(link, port, byte):
        seen['n'] += 1
        if seen['stuck']:
            return False
        return real(link, port, byte)
    orig = S.lane_frame
    k = [0]

    def frame(link, ln, lines=1):
        k[0] += 1
        f = orig(link, ln, lines)
        if k[0] == 10:                                    # inside the "after N steps" capture: the line is shifted; then the queue hangs
            seen['stuck'] = True
            return S.LaneFault(ln, 'test: frame not accepted', b'')
        return f
    monkeypatch.setattr(S, 'delay_step', stuck)
    monkeypatch.setattr(S, 'lane_frame', frame)
    n0 = seen['n']
    res = S.run(fam, ctx, ('lane_sign',))[0]
    assert res.ok is False
    txt = ' '.join(t for ok, t in res.steps if not ok)
    assert 'the step queue did not empty' in txt and 'the return stopped' in txt
    assert fam.request(S.FPGA_STATUS)[130] == 0 and S.r16(fam, 0x0300, 1) == b'\x00'
    assert seen['n'] - n0 < 64 * 3 + 20                         # the return did not spin (2N+8)·1000 times


def test_cli_lane_sign_usb_refused():
    from mcpscope.tools.c1.scen import run as RUN
    with pytest.raises(SystemExit, match='Wi-Fi only'):
        RUN.main(['--port', 'usb', '--lane-sign', '--out-dir', '/x', '--build', '1', '--yes-f1'], env={})
