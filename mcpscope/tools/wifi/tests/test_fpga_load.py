"""fpga-load: wrapper over tools/c1/firstload (the same gates), channel readiness — after the gate record check; DPOS_ROLLOUT_OK."""
import hashlib
import json

import pytest

from mcpscope.tools.c1.firstload.tests import fakes as F0
from mcpscope.tools.c1.firstload.tests.test_firstload import gate_doc
from mcpscope.tools.wifi import cmds as K

from .fakes import FakeHttp, Rig, AppAfterStart

DESIGN = F0.make_design()
PW0 = F0.PASSWORD


@pytest.fixture
def stand(tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    made = []

    def mk(ready_after=0, gate=None, dev=None, loader_kw=None, pw=PW0):
        dev = dev or F0.Device()
        ld = AppAfterStart(dev, design=DESIGN, **(loader_kw or {}))
        r = Rig(loader=ld, http=FakeHttp(password=pw, dev=dev, ready_after=ready_after), password=pw)
        made.append(r)
        d = tmp_path / 's.bin'
        d.write_bytes(DESIGN)
        g = tmp_path / 'gate.json'
        g.write_text(json.dumps(gate if gate is not None else gate_doc(hashlib.sha256(DESIGN).hexdigest())))
        r.args = ['fpga-load', str(d), '--gate', str(g), '--app', 'TEST', '--kind', 'FAST']
        r.dev = dev
        return r
    yield mk
    for r in made:
        r.close()


def test_fpga_load_over_wifi_ok(stand):
    r = stand()
    assert r.run(r.args) == 0, r.text()
    assert r.dev.crystal == 'new' and 'load' in r.dev.events
    assert PW0 not in r.text()


def test_fpga_load_on_a_module_without_a_password(stand):
    """Module 0.16.0+ set up without a password, said by an empty DPOS_WIFI_PASS: the whole path — module state, FPGA load over HTTP,
    loader channel on port 5350 — sends no login: no Authorization header, the DPOSAUTH word alone."""
    r = stand(pw='')
    assert r.run(r.args) == 0, r.text()
    assert r.dev.crystal == 'new' and 'load' in r.dev.events
    assert r.http.auth_seen and not any(r.http.auth_seen)
    assert r.relay.open_lines and set(r.relay.open_lines) == {b'DPOSAUTH'}


def test_fpga_load_waits_for_channel_then_loads(stand):
    r = stand(ready_after=3)
    assert r.run(r.args) == 0, r.text()
    assert 'module channel not up yet' in r.text() and r.dev.crystal == 'new'


def test_fpga_load_bad_gate_refused_before_module(stand):
    r = stand(gate=gate_doc('ab' * 32))
    assert r.run(r.args) != 0
    assert r.http.seen == [] and r.relay.connections == 0 and r.dev.events == []


def test_fpga_load_needs_rollout_ok(stand, monkeypatch):
    monkeypatch.delenv('DPOS_ROLLOUT_OK')
    r = stand()
    assert r.run(r.args, env={}) == K.ARGS
    assert 'DPOS_ROLLOUT_OK' in r.text() and r.http.seen == [] and r.relay.connections == 0


def test_fpga_load_channel_never_ready_nothing_loaded(stand):
    r = stand(ready_after=10 ** 6)
    assert r.run(r.args + ['--wait', '6']) != 0
    assert r.dev.events == [] and r.dev.crystal == 'stock'


def test_fpga_load_not_over_usb(stand):
    r = stand()
    assert r.run(r.args + ['--port', 'usb'], host=False) == K.NOT_OVER_WIFI
    assert r.http.seen == []
