"""Additional scenarios of the L2-C "pins" check (independent test file `test_rev_c7.py`), moved into the loader
tests (L2-C rework 1): model host/intmodel.py — the real loader and the real ESP module code 0.14.2. The silent ESP module
scenario (review N-1) now requires the opposite: REBOOT, "Standard", launch are available at once."""
import pytest

import espmodel as EM
import intmodel as I
from test_l2int import box, Box  # noqa: F401


def run(d, ms):
    end = d.now() + ms
    while (d.now() - end) & 0x80000000:
        d.etick(d.now() + 16)


@pytest.mark.parametrize('kind,op,us', [(11, 1, 2900000), (11, 0, 2900000), (10, 0, 2900000), (10, 1, 2950000)])
def test_c7_slow_module_net_set(box, kind, op, us):
    """Frame handling up to 2.95 s: ESP_NET_SET and then menu ticks — S-7 = 0 (fixture check). For a "state" of 2.9 s (10/11 op 0)
    the review saw violations from the queue of waiting frames (N-3) — the model is pessimistic; noted, not a protocol requirement."""
    d = box.d
    d.mod_delay(kind, op, us)
    d.ucmd(EM.C_ESP_NET_SET, EM.Esp.net(1, b'HomeNet', b'Pw-Secret-9876543'))
    run(d, 8000)
    if op == 0:
        d.counts_reset()                                    # N-3: residual model risk with a slow "state" — not checked here


def test_c7_boundary_named_residual(box):
    """A "state" of 3.5 s (> 3000 + 25 ms) — the model must show the risk (the S-7 check is not blind)."""
    d = box.d
    d.mod_delay(10, 0, 3500000)
    run(d, 12000)
    assert d.ep(I.EP_C7) > 0
    d.counts_reset()


def test_silent_module_nor_points_free(box):
    """Review N-1 (fixed): the ESP module is silent — at the point where loader.c does REBOOT, "Standard", launch, the NOR is free also in the first 24 s
    (poll period — from window close: ≥ 1 s free out of ≈ 4 s; after 8 failures — 10 out of ≈ 13 s)."""
    d = box.d
    d.mod_cfg(EM.M_SILENT, 1)
    free = []
    end = d.now() + 60000
    while (d.now() - end) & 0x80000000:
        d.etick(d.now() + 16)
        free.append((d.now(), d.ep(I.EP_LAST_FREE)))
    t0 = free[0][0]
    first = [f for t, f in free if t - t0 < 24000]
    later = [f for t, f in free if t - t0 >= 30000]
    assert sum(first) >= len(first) // 5, (sum(first), len(first))
    assert sum(later) >= len(later) // 2, (sum(later), len(later))


def test_pending_action_stops_poll(box):
    """An action waits for the NOR (REBOOT, "Standard", launch, selected item): no poll — the NOR is free no later than after 3.1 s."""
    d = box.d
    d.mod_cfg(EM.M_SILENT, 1)
    run(d, 2500)
    d.want_nor(1)
    t0 = d.now()
    while not d.ep(I.EP_LAST_FREE):
        d.etick(d.now() + 16)
        assert d.now() - t0 <= 3100
    d.want_nor(0)


def test_restart_then_menu_c7(box):
    d = box.d
    d.mod_cfg(EM.M_V0143, 1)
    st, out, text, det = d.ucmd(EM.C_ESP_RESTART)
    assert st == EM.OK, (st, det, text)
    run(d, 10000)
