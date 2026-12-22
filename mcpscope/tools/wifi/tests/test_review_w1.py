"""W1 independent checks on top of the author's tests. The author's code is not changed."""
import hashlib
import json
import os

import pytest

from mcpscope.tools.c1.firstload import scenario as SC
from mcpscope.tools.c1.firstload.tests import fakes as F0
from mcpscope.tools.c1.firstload.tests.test_firstload import gate_doc
from mcpscope.tools.wifi import cmds as K

from .fakes import PW, FakeHttp, Rig, W1Loader

DESIGN = F0.make_design()


@pytest.fixture
def rig():
    made = []

    def mk(**kw):
        r = Rig(**kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


def _fl(rig, tmp_path, dev):
    ld = F0.FakeLoaderLink(dev, design=DESIGN)
    r = rig(loader=ld, http=FakeHttp(password=F0.PASSWORD, dev=dev), password=F0.PASSWORD)
    d = tmp_path / 's.bin'
    d.write_bytes(DESIGN)
    g = tmp_path / 'gate.json'
    g.write_text(json.dumps(gate_doc(hashlib.sha256(DESIGN).hexdigest())))
    out = tmp_path / 'res.json'
    return r, ['fpga-load', str(d), '--gate', str(g), '--app', 'TEST', '--kind', 'FAST', '--json', str(out)], out


# (2) readback mismatch through the wrapper — power-off, the app is not started, the password is not in the result JSON
def test_fpga_load_snapshot_mismatch_powers_off_via_wrapper(rig, tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    dev = F0.Device(flip=(56,))
    r, args, out = _fl(rig, tmp_path, dev)
    rc = r.run(args)
    assert rc == K.FAILED, r.text()                  # firstload 5 → 2 (R-3)
    assert not dev.on and dev.crystal == 'stock' and dev.events[-3:] == ['release', 'reload', 'press 400']
    assert r.loader.started == []
    assert F0.PASSWORD.encode() not in out.read_bytes() and F0.PASSWORD not in r.text()


# (2) battery < 50 % through the wrapper — the FPGA design is not loaded
def test_fpga_load_low_battery_via_wrapper(rig, tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    dev = F0.Device(battery=4)
    r, args, _ = _fl(rig, tmp_path, dev)
    assert r.run(args) == K.REFUSED                  # firstload 4 → 1 (R-3)
    assert 'load' not in dev.events and dev.crystal == 'stock'


# Finding R-1: firstload exit codes are passed on as tool codes, but their meanings differ
def test_fpga_load_exit_code_collides_with_tool_codes(rig, tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    dev = F0.Device(flip=(56,))
    r, args, _ = _fl(rig, tmp_path, dev)
    rc = r.run(args)
    # firstload E_OFF = 5 "device is off"; in cli.py/cmds.py 5 = "password not accepted"
    # after fix R-3: firstload code 5 → tool code 2 (FAILED), not 5 "password not accepted"
    assert SC.E_OFF == 5 and rc == K.FAILED != K.AUTH


# Finding R-2: `start Standard` with a non-stock FPGA design in the chip (last APP_START: AL_IDENT) — the tool sends APP_START ""
def test_standard_refused_when_last_start_left_our_design(rig):
    ld = W1Loader()
    ld.status_detail, ld.status_text = 9, 'design not recognised after the load (S9, map, build)'
    r = rig(loader=ld)
    r.run(['start', 'Standard'])
    assert ld.started_cmds == [], 'APP_START "" sent with an FPGA design not identified after loading'


# (4) password: a number parse error must not print the value (a password pasted in the wrong place)
def test_bad_value_echo(rig):
    r = rig()
    rc = r.run(['info', '--wait', PW])
    assert rc == K.ARGS
    assert PW not in r.text(), 'the value must not be printed (M-3)'
