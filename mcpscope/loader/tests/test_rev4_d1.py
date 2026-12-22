"""L2-C rework 2 review (`mytests/test_rev4_d1.py`), moved without changing the logic.
D-1: signed question time — u32 overflow, start later/earlier than the tick, 60 s, the first second.
Three questions: upd (loader update), esp (ESP module), del (deletion). Run: LDR_LOADER_TESTS=<.../loader/tests> pytest ..."""
import os, sys
T = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, T)
import pytest
from conftest import M, base_image, dev  # noqa: F401
from test_l2b import q, show, ask_esp, ask_del, fw, dstat  # noqa: F401

KINDS3 = ['upd', 'esp', 'del']
NEW = M.make_image(26000, version=0x02000001, build='mcpscope-ldr1b')
W = 1 << 32


def prep(dev, kind):
    if kind == 'upd':
        for st, *_ in dev.write_file(M.LDR_NEW, NEW):
            assert st == M.OK


def begin(dev, kind):
    r = dev.update() if kind == 'upd' else ask_esp(dev) if kind == 'esp' else ask_del(dev)
    assert r[0] == M.OK, r
    return r


def state(dev, kind):
    if kind == 'upd':
        return dev.stat()['state']
    return dev.d.eq_state() if kind == 'esp' else dev.d.dq_state()


def left(dev, kind):
    if kind == 'upd':
        return dev.stat()['left']
    return fw(dev)['left'] if kind == 'esp' else dstat(dev)['left']


def acted(dev, kind):
    if kind == 'upd':
        return dev.loader() == NEW
    if kind == 'esp':
        return dev.d.esp_counts()['apply'] > 0
    return dev.d.listdir('/apps/MCP') is None


def setnow(dev, t):
    dev.now = t
    dev.d.set_now(t & 0xffffffff)


# t_req relative to the overflow: 1 ms before, 16 before, 30 s before, 59.99 s before, exactly at 0, after
STARTS = [W - 1, W - 16, W - 30000, W - 59990, W - 60000, W + 5]


@pytest.mark.parametrize('kind', KINDS3)
@pytest.mark.parametrize('t0', STARTS)
def test_wrap_timeout_exact(q, kind, t0):
    prep(q, kind)
    setnow(q, t0)
    begin(q, kind)
    assert left(q, kind) == 60
    # 16 ms ticks up to t0+59984 — the question holds
    q.run(59984)
    assert state(q, kind) == 1 and not acted(q, kind), (q.now - t0)
    assert left(q, kind) >= 1
    q.run(16)                    # now = t0 + 60000 — removed as "no answer"
    assert state(q, kind) == 3 and not acted(q, kind)


@pytest.mark.parametrize('kind', KINDS3)
@pytest.mark.parametrize('t0', [W - 1, W - 500, W - 1500, W - 2500])
def test_wrap_confirm_and_first_second(q, kind, t0):
    prep(q, kind)
    setnow(q, t0)
    begin(q, kind)
    q.run(48)
    q.run(500)
    assert q.run(3000, 1, q and M.OK_XY) == 0        # started in the first second — not accepted
    q.run(48)
    assert state(q, kind) == 1 and not acted(q, kind)
    c = q.run(2100, 1, M.OK_XY)
    q.run(48)
    assert c == 1 and acted(q, kind)


@pytest.mark.parametrize('kind', KINDS3)
@pytest.mark.parametrize('late', [1, 2, 16, 99, 101, 5000])
@pytest.mark.parametrize('base', [100000, W - 3])
def test_start_later_than_tick(q, kind, late, base):
    """t_req (command now) is later than the tick now by late ms; base W-3 — t_req already after the overflow, the tick before it."""
    prep(q, kind)
    setnow(q, base + late)
    begin(q, kind)
    setnow(q, base)
    q.d.tick(base & 0xffffffff, 0, (0, 0))
    assert state(q, kind) == 1, 'removed in the first tick'
    assert left(q, kind) == 60
    # the first second from display: an immediate touch is not accepted
    q.run(48)
    assert q.run(2500, 1, M.OK_XY) == 0
    q.run(48)
    assert state(q, kind) == 1
    # the deadline is 60 s from t_req (not from the tick)
    target = base + late + 60000
    q.run(target - 16 - q.now - ((target - 16 - q.now) % 16))
    assert state(q, kind) == 1, (q.now - base - late)
    while q.now < target:
        q.run(16)
    assert state(q, kind) == 3 and not acted(q, kind)
    assert q.now - (base + late) < 60016


@pytest.mark.parametrize('kind', KINDS3)
@pytest.mark.parametrize('early', [1, 50, 101, 3000])
def test_start_earlier_than_tick(q, kind, early):
    """The command is earlier than the tick (the usual case / a long command): the first tick is later by early ms; deadline 60 s from t_req."""
    prep(q, kind)
    setnow(q, 200000)
    begin(q, kind)
    setnow(q, 200000 + early)
    q.d.tick(q.now, 0, (0, 0))
    assert state(q, kind) == 1
    q.run(48); q.run(1100)
    c = q.run(2100, 1, M.OK_XY); q.run(48)
    assert c == 1 and acted(q, kind)


@pytest.mark.parametrize('kind', KINDS3)
def test_stuck_tick_never_confirms_on_wrap(q, kind):
    """A tick delay > 100 ms across the overflow resets the hold (signed ASK_GAP_MS)."""
    prep(q, kind)
    setnow(q, W - 2000)
    begin(q, kind)
    show(q)
    c = q.run(1500, 1, M.OK_XY)
    q.now += 3000
    c |= q.d.tick(q.now & 0xffffffff, 1, M.OK_XY)
    c |= q.run(1000, 1, M.OK_XY)
    q.run(48)
    assert not c and state(q, kind) == 1
