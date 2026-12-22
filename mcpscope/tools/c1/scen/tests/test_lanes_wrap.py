"""F1.3-V (No. 245): the lane δ difference is wrapped by the period P = fs/f — both in the state and in the comparison of loads."""
import json
import os

import pytest

from mcpscope.tools.c1.scen import lanes_sine as LS

LANES = os.path.join(os.path.dirname(__file__), '..', '..', '..', '..', 'runs', 'F1.3', 'lanes.json')
EXPECT = {0: 0, 1: 0.06, 2: 7.98, 3: 0.12, 4: 8.08, 5: -1.15, 6: 0.12, 7: -0.15}


@pytest.mark.skipif(not os.path.exists(LANES), reason='no runs/F1.3/lanes.json in this tree')
def test_real_loads_1_and_2():
    h = json.load(open(LANES))[:2]          # the series may contain further loads too
    st = [LS.rec_state(x['sine']) for x in h]
    p = h[0]['sine']['fs'] / h[0]['sine']['f']
    d = LS.diffs(st, p)[1]
    for ln, v in EXPECT.items():
        assert d[ln] == pytest.approx(v, abs=0.02), ln
    eq, worst = LS.same(st, period=p)
    assert not eq and worst == pytest.approx(8.08, abs=0.02)
    assert [ln for ln, v in d.items() if abs(v) > LS.SAME_TOL] == [2, 4, 5]


def test_edge_synthetic_same():
    p = 890.4
    a = {0: 0.0, 1: 5.0, 2: p / 2 - 0.1}          # δ(0) at the edge: at the second load the same lane wrapped into −p/2+…
    b = {0: 0.0, 1: 5.0, 2: -p / 2 - 0.1 + p}
    b[2] = (p / 2 - 0.1) - p + 0.05                # = a[2] − p + 0.05 → difference 0.05 modulo p
    assert LS.same([a, b])[0] is False             # without the period — a false "DIFFERENT"
    assert LS.same([a, b], period=p) == (True, 0.05)


def test_analyse_state_wrapped():
    import math
    import numpy as np
    fo = 1 / 890.4
    for d0 in (445.0, -445.0, 444.0):
        fr = {}
        for ln in range(8):
            ts = 100
            dl = d0 if ln == 0 else d0 - 3.0     # the difference of the lane from the place-0 lane: −3, but without wrapping it could be ±P
            j = np.arange(128)
            tt = ts * 16.0 + 8.0 * j + ln
            fr[ln] = (ts, list(np.round(128 + 60 * np.sin(2 * math.pi * fo * (tt + dl)))))
        a = LS.analyse(fr, list(range(8)), fo)
        assert a['ok']
        assert all(abs(v) < 445.2 for v in a['state'].values())
        assert a['state'][1] == pytest.approx(-3.0, abs=0.3)


# ---- analysis G1: a random half of the input word at a stream frame (+8 samples), --lanes-reps
def _syn(rng_halves, fo=1 / 890.4):
    """frames {lane: [(ts, data)…]}: frame k of lane L, if the random half = 1, started half a word later (the first byte dropped —
    δ comes out +8 with the same mark)."""
    import math
    import numpy as np
    fr = {}
    for ln in range(8):
        fr[ln] = []
        for half in rng_halves[ln]:
            ts = 100
            tt = ts * 16.0 + 8.0 * np.arange(128) + ln
            y = np.round(128 + 60 * np.sin(2 * math.pi * fo * (tt + 2.0 * ln)))
            fr[ln].append((ts, list(y[half:127 + half])))
    return fr


def test_frame_stats_counts_jumps_of_8():
    fo = 1 / 890.4
    halves = {ln: [0, 0, 0, 0] for ln in range(8)}
    halves[3] = [0, 1, 0, 1]                    # two frames of four started half a word later
    halves[0] = [0, 0, 1, 0]                    # reference: one frame shifted → all other lanes "jump" the opposite way
    st = LS.frame_stats(_syn(halves), list(range(8)), fo)
    assert st['ref_jumps'] == 1
    assert st['lanes'][3]['jumps'] == 3         # against the reference: frames 1, 2 (reference shifted) and 3
    assert st['lanes'][5]['jumps'] == 1         # frame 2 — because of the reference
    assert max(abs(x) for x in st['lanes'][3]['fold8']) < 4.01
    assert st['lanes'][3]['spread8'] < 0.3      # after wrapping by 8 the spread is small (an analysis technique)
    d = st['lanes'][3]['delta']
    assert d[1] - d[0] == pytest.approx(-8.0, abs=0.3) or d[1] - d[0] == pytest.approx(8.0, abs=0.3)
    assert abs(d[1] - d[0]) > 7.5


def test_lanes_reps_model_half_word(tmp_path, monkeypatch):
    from mcpscope.tools.c1.scen import model as M, scenarios as S
    from mcpscope.tools.c1.scen.tests.test_f1_scen import run
    real = S.lane_frame
    rnd = __import__('random').Random(7)
    seen = []

    def lf(link, ln, lines=1):
        f = real(link, ln, lines)
        if f is None or isinstance(f, S.LaneFault):
            return f
        h = rnd.randint(0, 1)
        seen.append(h)
        ts, d = f
        return (ts, d[h:] + d[:h][:0]) if h else (ts, d)           # half a word: the first byte skipped
    monkeypatch.setattr(S, 'lane_frame', lf)
    m = M.ModelLink()
    try:
        out = str(tmp_path / 'o')
        res, _ = run(m, ('ident', 'clock', 'lanes'), lanes_file=str(tmp_path / 'l.json'), out_dir=out, lanes_reps=4)
    finally:
        m.close()
    r = res['lane order after loads']
    fs = r.data['frame_stats']
    assert r.data['records'][0]['raw']['0'] and len(r.data['records'][0]['raw']['3']) == 4
    assert any(f.startswith('lanes_raw_') for f in os.listdir(out))
    assert sum(v['jumps'] for v in fs['lanes'].values()) + fs['ref_jumps'] > 0     # jumps are visible
    assert any('with a jump by 8' in t for _, t in r.steps)


def test_frame_5_samples_is_not_a_jump_of_8():
    import math
    import numpy as np
    fo = 1 / 890.4
    fr = {}
    for ln in range(8):
        fr[ln] = []
        for extra in ((0, 5.0) if ln == 3 else (0, 0)):         # lane 3 frame shifted by 5 samples — not half a word
            tt = 1600.0 + 8.0 * np.arange(128) + ln
            fr[ln].append((100, list(np.round(128 + 60 * np.sin(2 * math.pi * fo * (tt + extra))))))
    st = LS.frame_stats(fr, list(range(8)), fo)
    assert st['lanes'][3]['jumps'] == 0 and st['ref_jumps'] == 0


def test_circ_spread_near_edge():
    assert LS._circ_spread([3.9, -3.9, 4.0, -4.0], 8.0) < 0.3      # around ±4 modulo 8 — the spread is small, not ≈ 8
    assert LS._circ_spread([0.0, 1.0, 2.0], 8.0) == 2.0


def test_s_lanes_period_fold_in_comparison(tmp_path, monkeypatch):
    """Lane 3: in the series record δ = P/2 − 0.1, in the new load −P/2 + 0.1 (the same modulo P): result "the same";
    `same` without period gives DIFFERENT (difference ≈ P)."""
    from mcpscope.tools.c1.scen import model as M
    from mcpscope.tools.c1.scen.tests.test_f1_scen import run
    f = str(tmp_path / 'l.json')
    m = M.ModelLink()
    try:
        run(m, ('ident', 'clock', 'lanes'), lanes_file=f)
        h = json.load(open(f))
        p = h[0]['sine']['fs'] / h[0]['sine']['f']
        h[0]['sine']['state']['3'] = p / 2 - 0.1
        json.dump(h, open(f, 'w'))
        m.reload_design()
        real = LS.analyse

        def an(*a, **k):
            r = real(*a, **k)
            r['state'][3] = round(-p / 2 + 0.1, 2)
            return r
        monkeypatch.setattr(LS, 'analyse', an)
        res, _ = run(m, ('ident', 'clock', 'lanes'), lanes_file=f)
    finally:
        m.close()
    t = ' '.join(x for _, x in res['lane order after loads'].steps)
    assert 'the same' in t and 'DIFFERENT' not in t


def test_s_lanes_refuses_without_clock():
    """TB_GET = 0 (step 2 was not done): the scenario refuses, does not substitute a frequency and does not switch the generator on."""
    from mcpscope.tools.c1.scen.tests.test_f1_scen import run
    from mcpscope.tools.c1.scen import model as M
    fam = M.ModelLink()
    try:
        res, _ = run(fam, ('ident', 'lanes'))
        gw = fam.counters()['gen_writes']
    finally:
        fam.close()
    r = res['lane order after loads']
    t = ' '.join(x for _, x in r.steps)
    assert r.ok is False and 'clock not set — first --f1-step 2' in t and 'CH1' not in t
    assert gw == 0
