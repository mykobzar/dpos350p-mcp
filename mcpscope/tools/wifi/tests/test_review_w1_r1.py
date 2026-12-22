"""W1 independent checks, return 1."""
import pytest

from mcpscope.tools.c1.firstload.tests import fakes as F0
from mcpscope.tools.wifi import cmds as K

from .fakes import FakeHttp, Rig
from .test_w1_return1 import l1_rig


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


# (b) loader-update without DPOS_ROLLOUT_OK: no write; does it contact the module/device before refusing?
def test_loader_update_without_rollout_writes_nothing(rig, monkeypatch, tmp_path):
    monkeypatch.delenv('DPOS_ROLLOUT_OK', raising=False)
    r, fake, st, args = l1_rig(rig, monkeypatch, tmp_path)
    rc = r.run(args)
    assert rc == K.ARGS, r.text()
    from mcpscope.tools.l1 import manifest as M
    assert st.data(M.LOADER_NEW) is None and fake.reboots == 0
    # record the fact for the report: were there contacts (JTAG through the module, TCP to the loader) before the refusal
    print('HTTP:', [(m, p) for m, p, _ in r.http.seen], 'TCP cmds:', r.relay.cmds())


# (b) loader-update: without DPOS_ROLLOUT_OK and without --yes — the option list: there is no --yes
def test_loader_update_has_no_yes_flag(rig):
    r = rig()
    assert r.run(['loader-update', '--new', '/x', '--rollback-dir', '/tmp/x', '--yes']) == K.ARGS


# (c) Standard: the module is busy (loading in progress, 409 busy) — refusal, APP_START not sent
def test_standard_refused_when_module_busy(rig):
    r = rig()
    h = r.http.handle
    r.http.handle = lambda m, p, q, b: (409, 'busy: FPGA load') if p == '/api/jtag/read' else h(m, p, q, b)
    assert r.run(['start', 'Standard']) == K.REFUSED and r.loader.started_cmds == []


# USB: start Standard and loader-update over USB — require_stock goes to HTTP "usb": must be a refusal, not a start
def test_standard_over_usb_fails_closed(rig, monkeypatch):
    from mcpscope.tools.l1 import link as L
    sent = []

    class Stub:
        def request(self, cmd, payload=b'', timeout=None):
            sent.append(cmd)
            raise L.LinkLost('no USB (test)')

        def reconnect(self, *a):
            raise L.LinkLost('no USB (test)')

        def close(self):
            pass
    monkeypatch.setattr(L, 'DposLink', lambda spec='auto', timeout=4.0: Stub())
    r = rig()
    rc = r.run(['start', 'Standard', '--port', 'usb'], host=False)
    assert rc != K.OK and 0x0511 not in sent
