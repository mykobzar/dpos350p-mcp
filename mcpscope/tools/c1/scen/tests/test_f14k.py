"""F1.4-K: the RXCAL client and check/creation of CAL/ — on the app model and a fake loader; does not access the device."""
import json
import os
import struct

import pytest

from mcpscope.tools.c1.scen import calrx as CX, model as M, scenarios as S
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import fake_loader as FK
from test_f14e import BANDS, cal_file, disk, disk_set, boot, exe, m, sec  # noqa: F401


def ctx_for(m, tmp, sleeps=None):
    c = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp), sleep=(lambda dt: sleeps.append(dt)) if sleeps is not None else (lambda dt: None))
    c.admitted = True
    return c


def test_rxcal_refusals(m, tmp_path):
    """Without --rx-cal-absent "no write" does not start (nothing sent); a file written in "no write" mode — a scenario failure;
    a wrong answer length — a parse error; a run longer than the limit — stop op 2."""
    sent = []
    real = m.request
    m.request = lambda cmd, p=b'', t=None: (sent.append(cmd), real(cmd, p, t))[1]
    r = CX.s_rxcal(m, ctx_for(m, tmp_path), write=False, cal_absent=False)
    assert r.ok is False and CX.RXCAL not in sent
    for b in BANDS:
        m.ctl(36, *b)
    disk_set(m, None)
    r = CX.s_rxcal(m, ctx_for(m, tmp_path), write=False, cal_absent=True)
    assert r.ok is False and r.data['write'] == CX.RW_OK and any('write not expected' in t and not ok for ok, t in r.steps)
    with pytest.raises(ValueError):
        CX.parse_status(bytes(99))

    class Slow(L.Link):                                # always "running"; op 2 is remembered, then "stopped"
        def __init__(self):
            self.ops, self.stopped = [], False

        def request(self, cmd, payload=b'', timeout=None):
            if cmd == S.GET_CAPS:
                return b'{"rx_cal":{"job_why":"x"}}'
            self.ops.append(payload[0])
            self.stopped |= payload[0] == 2
            o = bytearray(100)
            o[0] = 4 if self.stopped else 1
            return bytes(o)
    t = [0.0]
    c = ctx_for(None, tmp_path, [])
    c.sleep, c.now = (lambda dt: t.__setitem__(0, t[0] + dt)), (lambda: t[0])
    s = Slow()
    r = CX.s_rxcal(s, c, write=True, max_wait=10, poll_s=2)
    assert 2 in s.ops and s.ops.count(1) == 1 and r.ok is False and r.data['state'] == 4 and r.data['stopped_by_client']


def test_cal_dir_check_create(tmp_path):
    """check — no writes at all; create — one MKDIR /apps/C1TEST/CAL, empty; repeat — nothing; without /apps/C1TEST — refused; without
    DPOS_ROLLOUT_OK — not started; low charge — refused without a write."""
    out = []
    lg = out.append
    fk = FK.FakeLoader()
    fk.disk.mkdirs('/apps/C1TEST')
    assert CX.cal_dir(fk, 'check', str(tmp_path), log=lg) == 0 and fk.writes == [] and 'NONE' in out[-1]
    assert CX.cal_dir(fk, 'create', str(tmp_path), yes=True, log=lg, env={}) == 4 and fk.writes == []
    assert CX.cal_dir(fk, 'create', str(tmp_path), yes=False, log=lg, env={}) == 0 and fk.writes == []
    assert CX.cal_dir(fk, 'create', str(tmp_path), yes=True, log=lg, env={'DPOS_ROLLOUT_OK': '1'}) == 0
    assert fk.writes == [('mkdir', '/apps/C1TEST/CAL')] and fk.disk.listdir('/apps/C1TEST/CAL') == []
    assert CX.cal_dir(fk, 'create', str(tmp_path), yes=True, log=lg, env={'DPOS_ROLLOUT_OK': '1'}) == 0 and len(fk.writes) == 1
    f2 = FK.FakeLoader()
    assert CX.cal_dir(f2, 'create', str(tmp_path), yes=True, log=lg, env={'DPOS_ROLLOUT_OK': '1'}) == 1 and f2.writes == []
    f3 = FK.FakeLoader(battery=3)
    f3.disk.mkdirs('/apps/C1TEST')
    assert CX.cal_dir(f3, 'create', str(tmp_path), yes=True, log=lg, env={'DPOS_ROLLOUT_OK': '1'}) == 1 and f3.writes == []
