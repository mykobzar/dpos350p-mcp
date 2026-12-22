"""F1.1-B: ADC clock change (TB_SET → the real c1_tb_set on the model) during a capture transient (F1 analysis).

Model: after the first start the capture drops and comes back N more times (each return is a start, 0x0041 + 1; on the device — three
starts per change); while there are no clocks the 0x0001/0x006C exchange is interrupted (A2.3, like `last_id` = 07 a5 a5 5a … on the device)."""
import re
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S
from mcpscope.tools.c1.scen.tests.test_wifi_client_v2 import connect_to
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l4 import wifi_link as W


@pytest.fixture
def fam():
    m = M.ModelLink()
    o = m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert struct.unpack_from('<I', o)[0] == 1
    yield m
    m.close()


def fail(fn):
    with pytest.raises(L.DeviceError) as x:
        fn()
    return x.value


def admitted(m):
    return m.counters()['admitted'] == 1


@pytest.mark.parametrize('drops, us', [(2, 20), (2, 100), (2, 200), (2, 300), (2, 1000), (4, 2000), (1, 8000)])   # (2, 200): the previous code — a refusal, as on the device (F1.1-B)
def test_jitter_after_clock_passes(fam, drops, us):
    """The capture flickers after the clock write (several starts) — TB_SET waits for stability and passes without a rollback."""
    S.tb_set(fam, 950000)
    fam.set_jitter(drops, us, garble=True)
    n0, l0 = fam.counters()['clk_sets'], fam.counters()['launches']
    v = S.tb_set(fam, 1000000)
    c = fam.counters()
    assert v['verdict'] == 0 and v['back'] == 0 and c['clk_hz'] == 100000000 and c['clk_sets'] == n0 + 1
    assert v['launches'] == drops + 1 == c['launches'] - l0                   # all starts seen
    assert v['tries'] == 1 and v['last_id'] == 'a5a55a5aa5a55a5a'               # identification — after stability, on the first try
    assert v['ms'] <= 100 and v['ms'] >= v['first_ms'] + 10                     # A10: 10 ms of stability, within 100 ms
    assert admitted(fam) and S.r16(fam, 0x0040, 1)[0] & 3 == 3
    assert c['clk_bad'] == 0 and c['family_bad_writes'] == 0


def test_cut_ids_retry_passes(fam):
    """Two identifications after the change are interrupted (A2.3) — the third passes; no rollback."""
    fam.cut_ids_after_clock(2)
    v = S.tb_set(fam, 1000000)
    assert v['verdict'] == 0 and v['tries'] == 3 and v['back'] == 0 and admitted(fam)
    assert fam.counters()['clk_hz'] == 100000000


def test_cut_all_ids_lost_with_data(fam):
    """Three identifications interrupted — "FPGA design lost": rollback, admission cleared; the answer has the result, fields and last_id (No. 178)."""
    S.tb_set(fam, 950000)
    fam.cut_ids_after_clock(3)
    e = fail(lambda: S.tb_set(fam, 1000000))
    c = fam.counters()
    assert e.status == S.E_STATE and e.detail == 3                             # detail = C1_TB_LOST
    assert c['clk_hz'] == 95000000 and not admitted(fam)
    assert len(e.text) <= 64 and re.fullmatch(r'lost, back, disarmed: w=\d+ n=\d+ st=[0-9a-f]{4} id=07[0-9a-f]{14}', e.text), e.text
    g = S.tb_get(fam)
    assert g['verdict'] == 3 and g['tries'] == 3 and g['back'] == 1 and g['last_id'].startswith('07') and g['launches'] == 1
    t = S.tb_fail_text(fam, e)
    assert 'FPGA design lost' in t and 'last_id 07' in t and 'identifications 3' in t


def test_lock_never_returns_honest_failure(fam):
    """The capture does not return and the exchange is interrupted — an honest "FPGA design lost" refusal after three tries, clock rollback."""
    S.tb_set(fam, 950000)
    fam.set_clk_never(1)
    fam.cut_ids_after_clock(255)                                                # the exchange after the change is interrupted all the time
    n0 = fam.counters()['clk_sets']
    e = fail(lambda: S.tb_set(fam, 1000000))
    c = fam.counters()
    assert e.detail == 3 and c['clk_sets'] == n0 + 2 and c['clk_hz'] == 95000000 and not admitted(fam)
    g = S.tb_get(fam)
    assert g['tries'] == 3 and g['ms'] == 0xFFFF and g['first_ms'] == 0xFFFF and g['launches'] == 0 and g['st'][:1] != '3'
    assert 'w=100' in e.text and 'id=07' in e.text
    assert status_arm(fam) == 0                                                 # after the rollback the exchange is intact (model): admission — anew, explicitly from the PC


def status_arm(m):
    try:
        m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    except L.DeviceError as x:
        return x.status
    return 0


def test_unsteady_rolls_back(fam):
    """The capture flickers longer than 100 ms — result 6 "did not settle", rollback; after the rollback — the same wait (field back_settled)."""
    S.tb_set(fam, 950000)
    fam.set_jitter(40, 2000, garble=False)
    e = fail(lambda: S.tb_set(fam, 1000000))
    assert e.status == S.E_STATE and e.detail == 6 and len(e.text) <= 64 and e.text.startswith('not steady in 100 ms, back:')
    g = S.tb_get(fam)
    assert g['verdict'] == 6 and g['back'] == 1 and g['back_settled'] in (1, 2) and g['launches'] > 3 and g['drops'] > 3
    assert fam.counters()['clk_hz'] == 95000000


def test_nostart_text_fits(fam):
    """Start not done (like the previous A10 test): text ≤ 64 characters in full, detail = 2; after the rollback stability was awaited."""
    S.tb_set(fam, 950000)
    fam.set_clk_never(1)
    e = fail(lambda: S.tb_set(fam, 850000))
    assert e.detail == 2 and len(e.text) <= 64 and re.fullmatch(
        r'no launch in 100 ms, back: f=100 n=0 d=\d+ st=[0-9a-f]{4}>[0-9a-f]{4}', e.text), e.text
    assert S.tb_get(fam)['back_settled'] == 1                                   # the clocks did not come at the previous clock either
    fam.set_clk_never(0)


def test_failure_fields_through_real_wifi_client():
    """Over Wi-Fi (the real WifiLink → Dpos client, the ESP module — a transparent pipe): the detail and the refusal text arrive in full."""
    m = M.ModelLink()
    pipes = []
    wl = W.WifiLink('dpos-esp', 5350, bytearray(b'x'), connect=connect_to(m, pipes), sleep=lambda s: None)
    wl.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    m.cut_ids_after_clock(3)
    e = fail(lambda: S.tb_set(wl, 1000000))
    assert e.detail == 3 and re.fullmatch(r'lost, back, disarmed: w=\d+ n=\d+ st=[0-9a-f]{4} id=07[0-9a-f]{14}', e.text), e.text
    t = S.tb_fail_text(wl, e)
    assert 'last_id 07' in t and 'identifications 3' in t
    m.close()


def test_clock_step_prints_failure_data(fam):
    """The step (2b) scenario prints the result and the TB_GET fields on failure (data for analysis)."""
    fam.cut_ids_after_clock(3)
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, freqs=(1000000,))
    res = {r.name: r for r in S.run(fam, ctx, ('ident', 'clock'))}
    r = res['ADC clock and clock start']
    assert r.ok is False
    txt = ' '.join(t for _, t in r.steps)
    assert 'FPGA design lost' in txt and 'last_id 07' in txt and 'id=07' in txt


def test_ident_prints_sent_build():
    """F1 analysis: without --build the scenario prints the sent number (0x84D0), not 0x0000."""
    m = M.ModelLink()
    ctx = S.Ctx(writes=False, build=0, log=lambda s: None)
    res = {r.name: r for r in S.run(m, ctx, ('ident',))}
    txt = ' '.join(t for _, t in res['identification'].steps)
    assert 'FPGA_ARM 0x84D0 (build number not set: --build 0xNNNN)' in txt and '0x0000' not in txt
    m.close()
