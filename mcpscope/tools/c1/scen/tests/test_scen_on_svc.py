"""Cross-check of the C1 models (C1-S integration, findings No. 144 and No. 152): the C1-B scenarios on the C1-A model of the service part (`svc_bridge.SvcLink`
— the real app files, the read bytes on D come from `sim/svcmodel.Svc` + `ref/s1ref.BusState`; the C1-B model computes
in parallel, mismatches go to the log)."""
import collections

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S, svc_bridge as B

SVC_PART = ('ident', 'caps', 'power', 'regs', 'reboot_guard')    # what the C1-A model describes (A4, A5); REBOOT with a family
# FPGA design since F1 — a refusal (No. 133, Ch-009): instead of "return to the loader" — a refusal check
OUT_PART = ('window', 'counter', 'frame')                       # blocks A6, A8.3 and capture — the C1-A model does not have them
OUT_ADDRS = set(range(0x0100, 0x0140)) | set(range(0x0A00, 0x0A40))


@pytest.fixture
def svc():
    m = B.SvcLink()
    yield m
    m.close()


def run(link, names):
    ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None)
    return {r.name: r for r in S.run(link, ctx, names)}, ctx


def test_service_scenarios_pass_on_model_a(svc):
    """Identification, table, power, test registers and auto-increment, return to the loader — pass on the C1-A model, and not
    a single read disagreed with the C1-B model; the app does not violate the blank after a PE1 fall (a C1-A model rule)."""
    res, ctx = run(svc, SVC_PART)
    assert all(r.ok is True for r in res.values()), {n: r.steps for n, r in res.items() if r.ok is not True}
    n, mis = svc.mismatches()
    assert n > 500 and mis == []
    assert svc.events == []
    assert ctx.admitted
    c = svc.counters()
    assert c['family_bad_writes'] == 0 and c['power_off'] == 0 and not svc.svc.off


def test_output_scenarios_not_comparable(svc):
    """"Window", "counter", "frame" do not pass on the C1-A model — only because it has no output registers (A6, A8.3): all
    read mismatches are in these blocks (a limit of the cross-check, not a disagreement of the choice)."""
    res, _ = run(svc, ('ident',) + OUT_PART)
    assert res.pop('identification').ok is True
    assert [r.ok for r in res.values()] == [False] * 3, {n: r.steps for n, r in res.items()}
    n, mis = svc.mismatches()
    assert mis and all(a in OUT_ADDRS for a, _, _ in mis), mis


def _sweep(link):
    for a, n in [(0x0000, 1), (0x0001, 8), (0x0002, 1), (0x0010, 2), (0x0018, 4), (0x0020, 4), (0x0024, 1), (0x0025, 2),
                 (0x0030, 16), (0x0040, 2), (0x006C, 8), (0x0B00, 4), (0x0003, 1)]:
        S.r16(link, a, n)


def test_register_sweep_differences(svc):
    """Reading all service-part registers through the app without and with charging. In C1 with charging the models disagreed in
    three places (No. 152 items 1, 2: 0x0040 bit 6, 0x0B01 bit 4, 0x0B03 bit 0 were not modelled in C1-B). F1-B brought the C1-B model up to
    A4.3 and Pit-7 — no disagreements either without or with charging."""
    assert S.arm(svc, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))[0]
    _sweep(svc)
    assert svc.mismatches()[1] == []
    svc.set_charge(1)
    _sweep(svc)
    assert svc.mismatches()[1] == []
    for a, d in [(0x0024, [7]), (0x0024, [8]), (0x0025, [0]), (0x0024, [9])]:      # write count of port 0x0024 (A4)
        S.w16(svc, a, d)
        S.r16(svc, 0x0024, 1)
        S.r16(svc, 0x0025, 2)
    assert svc.mismatches()[1] == []
    for a, d in [(0x0104, [0x82, 0x82, 0x02, 0x86]), (0x0101, [1]), (0x0102, [3]), (0x0101, [2]), (0x0102, [0])]:   # F2-O: lane clocks
        S.w16(svc, a, d)
        S.r16(svc, 0x0118, 8)
        S.r16(svc, 0x0101, 2)
    assert svc.mismatches()[1] == []


def test_reset_values_out_block_both_zero(svc):
    """0x0A30/31 after loading: S1 A11 — 6 250 (`s1ref.RESET_VALUES`). F1-B: the C1-B model now has 6 250 (No. 152 item 6), the
    C1-A model has no output block — its answer on the bus is 0, the mismatch is recorded (a limit of the cross-check, like "window" and "counter")."""
    assert S.arm(svc, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))[0]
    v = S.r16(svc, 0x0A30, 2)
    assert v == b'\0\0' and svc.mismatches()[1] == [(0x0A30, 0x6A, 0x00), (0x0A31, 0x18, 0x00)]
    assert B.S.RESET_VALUES[0x0A30] | B.S.RESET_VALUES[0x0A31] << 8 == 6250


def test_bridge_refuses_other_designs(svc):
    with pytest.raises(ValueError):
        svc.set_design(M.D_STOCK)


def test_bridge_model_b_unchanged_without_env():
    """Without C1_EXT_SVC the C1-B model is unchanged: the cross-check log is empty."""
    m = M.ModelLink()
    try:
        S.r16(m, 0x0001, 8)
        b = m.ctl(B.CTL_EXT_LOG)
        assert b[:8] == b'\0' * 8
    finally:
        m.close()
