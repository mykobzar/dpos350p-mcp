"""W1 return 1: R-1 (FPGA design in the chip before leaving), R-3 (fpga-load codes), minor review remarks."""
import hashlib
import json

import pytest

from mcpscope.tools.c1.firstload import scenario as SC
from mcpscope.tools.c1.firstload.tests import fakes as F0
from mcpscope.tools.c1.firstload.tests.test_firstload import gate_doc
from mcpscope.tools.l1 import fake_loader as F1
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.wifi import cmds as K

from .fakes import PW, FakeHttp, Rig, W1Loader, AppAfterStart
from .test_read_cmds import with_app

STOCK, OURS = 0x000084D0, 0x0000F101
NO_STOCK = 'the chip does not hold the stock FPGA design: switch the device off with the button'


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


# ---- R-1
def test_standard_started_when_stock(rig):
    r = rig()
    assert r.run(['start', 'Standard']) == K.OK and r.loader.started_cmds == [b'\0']
    assert any(p == '/api/jtag/read' for _, p, _ in r.http.seen)               # USERCODE was read (read only)
    assert not [1 for m, p, _ in r.http.seen if m == 'POST' and p != '/api/jtag/read']


def test_standard_refused_when_our_design_in_chip(rig):
    dev = F0.Device()
    dev.crystal, dev.usercode = 'new', OURS
    r = rig(http=FakeHttp(dev=dev))
    assert r.run(['start', 'Standard']) == K.REFUSED
    assert NO_STOCK in r.text() and r.loader.started_cmds == []


def test_standard_refused_when_usercode_unreadable(rig):
    r = rig(http=FakeHttp(on=False))                                           # device "off": JTAG refuses with 409 / not readable
    r.http.dev.on = True
    h = r.http.handle
    r.http.handle = lambda m, p, q, b: (409, 'x') if p == '/api/jtag/read' else h(m, p, q, b)
    assert r.run(['start', 'Standard']) == K.REFUSED
    assert 'not read' in r.text() and NO_STOCK in r.text() and r.loader.started_cmds == []


@pytest.mark.parametrize('detail,text', [(9, 'design not recognised after the load'), (8, 'lock 0x6C not read back'), (12, 'power-button lock 0x6C still on')])
def test_standard_refused_after_al_ident_lock(rig, detail, text):
    ld = W1Loader()
    ld.status_detail, ld.status_text = detail, text
    r = rig(loader=ld)
    assert r.run(['start', 'Standard']) == K.REFUSED
    assert NO_STOCK in r.text() and ld.started_cmds == []


def l1_rig(rig, monkeypatch, tmp_path, http=None):
    clock = F1.Clock()
    st = F1.MemStorage({M.LOADER: F1.make_image('1.0.0-old', 6000, 1)})
    fake = F1.FakeLoader(st, clock, F1.Operator('confirm', 0.0))
    monkeypatch.setattr('time.sleep', lambda dt: clock.sleep(dt))
    monkeypatch.setattr('time.monotonic', lambda: clock())
    r = rig(loader=fake, http=http)
    f = tmp_path / 'new.bin'
    f.write_bytes(F1.make_image('2.0.0-new', 9000, 2))
    return r, fake, st, ['loader-update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')]


def test_loader_update_refused_when_our_design(rig, monkeypatch, tmp_path):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    dev = F0.Device()
    dev.crystal, dev.usercode = 'new', OURS
    r, fake, st, args = l1_rig(rig, monkeypatch, tmp_path, FakeHttp(dev=dev))
    assert r.run(args) == K.REFUSED
    assert NO_STOCK in r.text() and st.data(M.LOADER) != st.data(M.LOADER_NEW) and st.data(M.LOADER_NEW) is None and fake.reboots == 0
    assert r.relay.cmds() == [] or 0x0520 not in r.relay.cmds()


def test_loader_update_stock_still_works(rig, monkeypatch, tmp_path):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    r, fake, st, args = l1_rig(rig, monkeypatch, tmp_path)
    assert r.run(args) == K.OK, r.text()


# ---- R-3: each firstload code → tool code
DESIGN = F0.make_design()


def fl_rig(rig, tmp_path, dev=None, gate=None, design_file=True, loader_kw=None):
    dev = dev or F0.Device()
    r = rig(loader=AppAfterStart(dev, design=DESIGN, **(loader_kw or {})), http=FakeHttp(dev=dev, password=F0.PASSWORD), password=F0.PASSWORD)
    d = tmp_path / 's.bin'
    if design_file:
        d.write_bytes(DESIGN)
    g = tmp_path / 'gate.json'
    g.write_text(json.dumps(gate if gate is not None else gate_doc(hashlib.sha256(DESIGN).hexdigest())))
    return r, ['fpga-load', str(d), '--gate', str(g), '--app', 'TEST', '--kind', 'FAST'], dev


@pytest.fixture(autouse=True)
def _rollout(monkeypatch):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')


def test_code_0(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path)
    assert r.run(a) == K.OK == SC.OK


def test_code_2_input_files(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path, design_file=False)
    assert r.run(a) == K.ARGS and SC.E_INPUT == 2 and dev.events == []


def test_code_3_gate(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path, gate=gate_doc('ab' * 32))
    assert r.run(a) == K.REFUSED and SC.E_GATE == 3 and dev.events == []


def test_code_4_conditions(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path, dev=F0.Device(battery=4))
    assert r.run(a) == K.REFUSED and SC.E_PRE == 4 and 'load' not in dev.events


def test_code_5_powered_off(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path, dev=F0.Device(flip=(56,)))
    assert r.run(a) == K.FAILED and SC.E_OFF == 5 and not dev.on
    assert 'device is SWITCHED OFF' in r.text()


def test_code_6_needs_human(rig, tmp_path):
    dev = F0.Device(flip=(56,))
    r, a, _ = fl_rig(rig, tmp_path, dev=dev)
    h = r.http.handle

    def handle(method, path, q, body):                           # the press "has no effect"
        if path == '/api/button' and q.get('ms') == '400':
            dev.presses.append(400)
            return 200, dict(ms=400, hold=0)
        return h(method, path, q, body)
    r.http.handle = handle
    assert r.run(a) == K.HUMAN and SC.E_OFF_UNSURE == 6 and K.HUMAN != K.NOTREADY
    assert 'a person is needed' in r.text() and 'not "module not ready"' in r.text()


# ---- minor review remarks
class StrictHttp(FakeHttp):
    """Records how many TCP connections to the loader existed at each "channel not up" poll."""
    rig = None

    def handle(self, method, path, q, body):
        if path == '/api/spi/stat' and self.rig is not None and self.polls < self.ready_after:
            self.conns_when_not_ready.append(self.rig.relay.connections)
        return super().handle(method, path, q, body)

    conns_when_not_ready = None


def test_fpga_load_no_tcp_before_channel_ready(rig, tmp_path):
    dev = F0.Device()
    http = StrictHttp(dev=dev, password=F0.PASSWORD, ready_after=4)
    http.conns_when_not_ready = []
    r = rig(loader=AppAfterStart(dev, design=DESIGN), http=http, password=F0.PASSWORD)
    http.rig = r
    d = tmp_path / 's.bin'
    d.write_bytes(DESIGN)
    g = tmp_path / 'gate.json'
    g.write_text(json.dumps(gate_doc(hashlib.sha256(DESIGN).hexdigest())))
    assert r.run(['fpga-load', str(d), '--gate', str(g), '--app', 'TEST', '--kind', 'FAST']) == K.OK
    assert http.conns_when_not_ready and set(http.conns_when_not_ready) == {0}
    assert r.relay.connections >= 1


def test_start_refuses_app_not_whole(rig, tmp_path):
    ld = with_app(tmp_path)
    ld.disk.delete('/apps/MCP/APP.BIN')                         # the firmware is gone: the app is damaged
    r = rig(loader=ld)
    assert r.run(['start', 'MCP']) == K.REFUSED
    assert ld.started_cmds == [] and ('damaged' in r.text() or 'not fully installed' in r.text())


@pytest.mark.parametrize('argv', [['info', '--wait', PW], ['mem', PW, '4'], ['info', '--tcp-port', PW], ['info', '--port', PW]])
def test_parse_error_does_not_print_value(rig, argv):
    r = rig()
    assert r.run(argv) == K.ARGS
    assert PW not in r.text()


# ---- return 2
def test_loader_update_without_rollout_touches_nothing(rig, monkeypatch, tmp_path):
    monkeypatch.delenv('DPOS_ROLLOUT_OK', raising=False)
    r, fake, st, args = l1_rig(rig, monkeypatch, tmp_path)
    assert r.run(args) == K.ARGS
    assert 'the device was not contacted' in r.text() and r.http.seen == [] and r.relay.connections == 0
    assert 'LOADER UPDATE' not in r.text()


def test_fpga_load_ok_confirms_app(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path)
    assert r.run(a) == K.OK and 'the app answers' in r.text()


def test_fpga_load_loader_still_answers_needs_human(rig, tmp_path):
    r, a, dev = fl_rig(rig, tmp_path)
    r.loader.request = lambda cmd, payload=b'', timeout=None, _o=r.loader.request: (_ for _ in ()).throw(AssertionError) if False else (
        _o(cmd, payload, timeout) if cmd != 0x0002 or not r.loader.seen.count(0x0511) else _loader_info(r.loader))
    assert r.run(a) == K.HUMAN
    t = r.text()
    assert 'switch the device off with the button' in t and 'the loader answers' in t


def _loader_info(ld):
    import struct
    o = bytearray(64)
    o[0] = 1
    struct.pack_into('<HIII', o, 2, 4096, 65536, 0, 0x02030200)
    o[16:32] = b'mcpscope-ldr4'.ljust(16, b'\0')
    return bytes(o)


def test_usb_refuses_standard_and_loader_update(rig, monkeypatch, tmp_path):
    from mcpscope.tools.l1 import link as L
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')

    class Fake(L.Link):
        def request(self, cmd, payload=b'', timeout=None):
            raise L.LinkLost('no USB (test)')

        def reconnect(self, wait_s=30.0):
            raise L.LinkLost('no USB (test)')
    monkeypatch.setattr('mcpscope.tools.l1.link.DposLink', lambda spec='auto', timeout=4.0: Fake())
    r = rig()
    f = tmp_path / 'n.bin'
    f.write_bytes(F1.make_image('2.0.0-new', 9000, 2))
    assert r.run(['start', 'Standard', '--port', 'usb'], host=False) != K.OK
    assert r.run(['loader-update', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb'), '--port', 'usb'], host=False) != K.OK
