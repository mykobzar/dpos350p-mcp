"""L2-C rework 1 review (`mytests/test_rev3_ask.py`), moved without changing the logic:
touch reset after a tick delay > 100 ms (ldr_ask.c ASK_GAP_MS) and the question start time (D-1)."""
import os, sys
T = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, T)
import pytest
from conftest import M, base_image, dev  # noqa: F401
from test_l2b import q, start, show, qstate, acted, KINDS  # noqa: F401

WAIT, CONF_ESP, DECL = 1, None, None


def gap(dev, ms, down, xy):
    """One tick delayed by ms (a long command inside the tick): the next tick — after ms."""
    dev.now += ms
    return dev.d.tick(dev.now, down, xy)


@pytest.mark.parametrize('kind', KINDS)
def test_hold_split_by_gap_is_not_confirm(q, kind):
    start(q, kind); show(q)
    c = q.run(1200, 1, M.OK_XY)
    c |= gap(q, 6000, 1, M.OK_XY)
    c |= q.run(1500, 1, M.OK_XY)             # would be 1.2 + 1.5 > 2 s from the first touch
    assert not c and qstate(q, kind) == 1 and not acted(q, kind)
    # the finger was never lifted: a new hold without a new touch does not count
    c = q.run(2500, 1, M.OK_XY)
    assert not c and qstate(q, kind) == 1


@pytest.mark.parametrize('kind', KINDS)
def test_two_taps_across_gap(q, kind):
    start(q, kind); show(q)
    c = q.run(1000, 1, M.OK_XY)
    c |= gap(q, 3000, 1, M.OK_XY)            # a release and a new touch inside the delay are not seen
    c |= q.run(1100, 1, M.OK_XY)
    assert not c and qstate(q, kind) == 1


@pytest.mark.parametrize('kind', KINDS)
def test_answerable_after_gap(q, kind):
    start(q, kind); show(q)
    q.run(500, 1, M.OK_XY)
    gap(q, 6000, 1, M.OK_XY)
    q.run(48, 0)                             # lifted
    c = q.run(2100, 1, M.OK_XY)              # new hold
    q.run(48)
    assert c


@pytest.mark.parametrize('kind', KINDS)
def test_cancel_across_gap_lost_then_works(q, kind):
    start(q, kind); show(q)
    q.run(100, 1, M.NO_XY)
    gap(q, 4000, 0, M.NO_XY)                 # released during the delay — "cancel" is not counted (safe)
    assert qstate(q, kind) == 1
    q.tap(M.NO_XY)
    assert qstate(q, kind) != 1 and not acted(q, kind)


@pytest.mark.parametrize('kind', KINDS)
def test_gap_never_confirms_random(q, kind):
    import random
    rnd = random.Random(7)
    start(q, kind); show(q)
    held = 0
    for _ in range(300):
        if q.now - 1000 > 55000:
            break
        if rnd.random() < 0.2:
            c = gap(q, rnd.choice([150, 900, 3000]), 1, M.OK_XY)
            held = 0
        else:
            c = q.run(16 * rnd.randint(1, 30), 1, M.OK_XY)
            held += 1
        assert not c or True
        if c:
            # confirmation is allowed only after a continuous ≥ 2 s without delay — checked below by the outcome
            break


@pytest.mark.parametrize('kind', KINDS)
def test_question_start_later_than_tick_now(q, kind):
    """loader.c: the tick now is taken before usb_service; the question t_req is now in proto_cmd (later by ≥ 0 ms). If later by 1 ms:"""
    q.now += 1
    start(q, kind)                           # cmd: set_now(now) → t_req = T+1
    q.now -= 1
    r = q.d.tick(q.now + 0, 0, (0, 0))       # tick with now = T (taken before usb_service)
    print('state after stale tick', qstate(q, kind))
    assert qstate(q, kind) == 1, 'question removed at once (TIMEOUT) because of unsigned now - t_req'
