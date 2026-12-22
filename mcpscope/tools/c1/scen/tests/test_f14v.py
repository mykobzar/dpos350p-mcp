"""F1.4-V: C-18 by the set of glitching positions (No. 265), the per-lane result for --lane-window (No. 266), --lw-rate. Device data of 2026-12-02
(`mcpscope/runs/F1.4/`) are read from the repository when present (not part of the public copy: those tests are skipped)."""
import os

import pytest

from mcpscope.tools.c1.scen import scenarios as S

RUNS = os.path.join(os.path.dirname(__file__), '..', '..', '..', '..', 'runs', 'F1.4')
need = pytest.mark.skipif(not os.path.isdir(RUNS), reason='no runs/F1.4')


def sweep(f, d):
    rows = []
    for ln in open(os.path.join(RUNS, 'load1', 'sweep_%d_%s.tsv' % (f, d))).read().splitlines()[1:]:
        k, pos, e, _ = ln.split('\t')
        rows.append(dict(k=int(k), err=int(e)))
    return rows


@need
@pytest.mark.parametrize('f,win', [(850000, (0, 124)), (950000, (0, 108)), (1000000, (0, 96))])
def test_c18_window_from_device_tables(f, win):
    up, down = sweep(f, 'up'), sweep(f, 'down')
    eu, ed = {r['k']: r['err'] for r in up}, {r['k']: r['err'] for r in down}
    assert [k for k in eu if (eu[k] > 0) != (ed[k] > 0)] == []                   # the same glitching positions
    best = S.clean_ranges([dict(k=k, err=max(eu[k], ed[k])) for k in eu])
    assert best == win and S.window_accepts(best, 4)


def test_c18_accept_rule():
    assert S.window_accepts((0, 96), 4) and not S.window_accepts((0, 64), 4) and not S.window_accepts((70, 124), 4)
    assert not S.window_accepts(None, 4)


def lw_passes():
    out = {}
    for ln in open(os.path.join(RUNS, 'lane_window', 'lane_window_table.tsv')).read().splitlines()[1:]:
        c = ln.split('\t')
        out.setdefault(int(c[0]), {}).setdefault(c[1], {}).setdefault(int(c[2]), []).append(int(c[5]))
    return {ln: {p: [(pos, sum(v) / len(v)) for pos, v in d.items()] for p, d in ps.items()} for ln, ps in out.items()}


@need
def test_lane_window_bands_from_device_table():
    got = {ln: S.lw_lane_verdict(ps, 8) for ln, ps in lw_passes().items()}
    assert all(v['agree'] for v in got.values()), {ln: v['why'] for ln, v in got.items() if not v['agree']}
    up = {ln: v['passes']['up']['runs'] for ln, v in got.items()}
    assert up == {0: [], 1: [], 2: [(32, 56)], 3: [(96, 104)], 4: [], 5: [(0, 16)], 6: [(8, 32)], 7: [(104, 127)]}
    for ln in (0, 1, 4):
        assert got[ln]['band'] == [] and got[ln]['suggest'] == 63
    assert {ln: (got[ln]['band'], got[ln]['suggest']) for ln in (2, 3, 5, 6, 7)} == {
        2: ([(31, 56)], 92), 3: ([(95, 104)], 47), 5: ([(0, 16)], 72), 6: ([(7, 32)], 80), 7: ([(103, 127)], 51)}


def test_lane_window_disagree_and_edges():
    up = [(p, 5.0) for p in range(0, 128, 8)]
    dn = list(up)
    assert S.lw_lane_verdict({'up': up, 'down2': dn}, 8)['agree']
    up2 = [(p, 3000.0 if 40 <= p <= 56 else 5.0) for p in range(0, 128, 8)]
    v = S.lw_lane_verdict({'up': up2, 'down2': dn}, 8)
    assert not v['agree'] and 'do not match' in v['why']
    assert S.lw_lane_verdict({'up': up2}, 8)['agree'] is False
    edge = [(p, 3000.0 if p >= 104 else 5.0) for p in range(0, 128, 8)]
    v = S.lw_lane_verdict({'up': edge, 'down2': edge}, 8)
    assert v['agree'] and v['band'] == [(104, 120)] and v['clean'] == [(0, 103), (121, 127)] and v['suggest'] == 51


def test_lw_rate_sets_clock_and_validates(tmp_path):
    from mcpscope.tools.c1.scen import model as M
    m = M.ModelLink()
    try:
        ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp_path), freqs=(1000000,))
        res = {r.name: r for r in S.run(m, ctx, ('ident', 'lane_window'), lane_window=dict(lanes=(3,), rate=850000))}
        r = res['ADC lane data line window']
        txt = '\n'.join(t for _, t in r.steps)
        assert 'clock 850000' in txt and 'clock 850000 kS/s' in txt and 'proposed data line positions' in txt
        bad = {x.name: x for x in S.run(m, ctx, ('lane_window',), lane_window=dict(lanes=(3,), rate=777))}
        assert not bad['ADC lane data line window'].ok
    finally:
        m.close()


def test_lane_window_high_background_refused():
    """Review: glitches everywhere (900 at each position) and clean only at 88…104 with glitches around — not "no band, 63", but a refusal without a proposal."""
    allbad = [(p, 900.0) for p in range(0, 128, 8)]
    v = S.lw_lane_verdict({'up': allbad, 'down2': allbad}, 8)
    assert v['agree'] is False and v['suggest'] is None and 'no proposal' in v['why']
    part = [(p, 5.0 if 88 <= p <= 104 else 900.0) for p in range(0, 128, 8)]
    v = S.lw_lane_verdict({'up': part, 'down2': part}, 8)
    assert v['agree'] is False and v['suggest'] is None


@need
def test_lane_window_threshold_vs_device_data():
    bg = {ln: max(x['bg'] for x in S.lw_lane_verdict(ps, 8)['passes'].values()) for ln, ps in lw_passes().items()}
    assert max(bg.values()) < S.LW_BG_MAX and bg[7] > 70          # lane 7 background ≈ 82…89 — below the threshold, but close


def test_lane_window_edge_single_point_confirmed():
    """F1.4-D, F1.4b data 850 MS/s lane 4: position 0 — "up" 83, "down2" 56 at background ≈ 3 (threshold 67) — the passes agree (relaxed threshold 35)."""
    up = [(p, 83.0 if p == 0 else 3.0) for p in range(0, 128, 8)]
    dn = [(p, 56.0 if p == 0 else 3.0) for p in range(0, 128, 8)]
    assert S.lw_lane_verdict({'up': up, 'down2': dn}, 8)['agree']
    # no false "passed": a weak spike (below the relaxed threshold) at position 0 does not confirm
    weak = [(p, 20.0 if p == 0 else 3.0) for p in range(0, 128, 8)]
    v = S.lw_lane_verdict({'up': up, 'down2': weak}, 8)
    assert not v['agree'] and 'do not match' in v['why']
    # a spike far from the band of the first pass does not confirm
    far = [(p, 56.0 if p == 64 else 3.0) for p in range(0, 128, 8)]
    assert not S.lw_lane_verdict({'up': up, 'down2': far}, 8)['agree']
