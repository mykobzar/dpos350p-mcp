"""First-load scenario on the PC with a fake module: no checksum — refusal before the module; snapshot mismatch — refusal and
power off, the app is not started; plus refusals of the step 1 conditions and load failures."""
import json

import pytest

from mcpscope.tools.c1.firstload import firstload as FL
from mcpscope.tools.c1.firstload import module as M
from mcpscope.tools.c1.firstload import scenario as SC
from mcpscope.tools.c1.firstload.tests import fakes as F
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.l4 import wifi_link as W

DESIGN = F.make_design()


def gate_doc(sha, **over):
    import hashlib
    e = dict(kind='fpga', file='s.bin', sha256=sha, usercode='0x0000C300', pins_gate='pass', discrepancies=0,
             author=dict(discrepancies=0, tool_sha256='0' * 64), review=dict(discrepancies=0, tool_sha256='1' * 64),
             report='reports/test.md')
    e.update(over)
    return dict(gate='pins', entries=[e])


class Rig:
    def __init__(self, tmp_path, dev=None, loader_kw=None, gate=None, design=DESIGN):
        import hashlib
        self.dev = dev or F.Device()
        self.http = F.FakeModuleHTTP(self.dev).start()
        self.ldr = F.FakeLoaderLink(self.dev, design=design, **(loader_kw or {}))
        self.relay = FM.WifiRelay(self.ldr, password=F.PASSWORD.encode(), sleep=lambda dt: None).start()
        self.design = tmp_path / 's.bin'
        self.design.write_bytes(design)
        self.sha = hashlib.sha256(design).hexdigest()
        self.gate = tmp_path / 'gate.json'
        self.gate.write_text(json.dumps(gate if gate is not None else gate_doc(self.sha)))
        self.out = []
        self.mods = 0
        self.loaders = 0

    def module_factory(self):
        self.mods += 1
        return M.Module(self.http.host, F.PASSWORD, port=self.http.port, timeout=5)

    def loader_factory(self):
        self.loaders += 1
        return W.open_link('wifi:%s:%d' % (self.relay.host, self.relay.port), bytearray(F.PASSWORD.encode()), timeout=3.0,
                           connect_timeout=3.0, sleep=lambda dt: None)

    def run(self, env=None, extra=()):
        env = {'DPOS_WIFI_PASS': F.PASSWORD} if env is None else env
        argv = [str(self.design), '--gate', str(self.gate), '--app', 'TEST', '--kind', 'FAST', '--json', str(self.gate) + '.out'] + list(extra)
        mf, lf = self.module_factory, self.loader_factory
        if env.get('DPOS_WIFI_PASS') is None:          # without a password — the real firstload factories (must refuse before connecting)
            mf = lf = None
        clock = [0.0]

        def sleep(dt):
            clock[0] += dt
        return FL.main(argv, env=env, module_factory=mf, loader_factory=lf, sleep=sleep, now=lambda: clock[0], out=self.out.append)

    def text(self):
        return '\n'.join(self.out)

    def close(self):
        self.http.stop()
        self.relay.stop()


@pytest.fixture
def rig(tmp_path):
    made = []

    def mk(**kw):
        r = Rig(tmp_path, **kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


def untouched(r):
    assert r.http.seen == [] and r.relay.connections == 0 and r.ldr.seen == [] and r.mods == 0 and r.loaders == 0


# ---------------------------------------------------------------- 0: refusal before contacting the module
def test_no_sum_refused_before_module(rig):
    r = rig(gate=gate_doc('ab' * 32))
    assert r.run() == SC.E_GATE
    untouched(r)
    assert 'is not among the passed "pins" gate records' in r.text()


def test_gate_file_garbage(rig, tmp_path):
    r = rig()
    r.gate.write_text('{not json')
    assert r.run() == SC.E_GATE
    untouched(r)


@pytest.mark.parametrize('over, word', [
    (dict(pins_gate='fail'), 'pins_gate'),
    (dict(discrepancies=1), 'discrepancies'),
    (dict(review=dict(discrepancies=2)), 'review'),
    (dict(author=None), 'author'),
    (dict(kind=None), '"fpga"'),
    (dict(usercode=None), 'USERCODE'),
])
def test_gate_entry_not_pass(rig, over, word):
    r = rig()
    r.gate.write_text(json.dumps(gate_doc(r.sha, **over)))
    assert r.run() == SC.E_GATE
    untouched(r)
    assert word in r.text()


def test_no_password_refused_before_module(rig):
    r = rig()
    assert r.run(env={}) == SC.E_GATE
    untouched(r)
    assert 'DPOS_WIFI_PASS' in r.text() and 'empty value' in r.text()


def test_empty_password_is_not_a_missing_one(rig):
    """DPOS_WIFI_PASS set and empty — the explicit "module without a password": the gate before the module does not refuse it."""
    r = rig()
    assert r.run(env={'DPOS_WIFI_PASS': ''}) == 0, r.text()
    assert r.mods and r.loaders


# ---------------------------------------------------------------- success
def test_match_starts_app(rig):
    r = rig()
    assert r.run() == SC.OK, r.text()
    assert r.ldr.started == [b'TEST\0FAST\0']
    p = r.http.paths()
    assert p == ['/api/status', '/api/jtag/read', '/api/jtag/read', '/api/fpga/upload', '/api/fpga/arm', '/api/button',
                 '/api/fpga/load', '/api/jtag/read', '/api/jtag/read']
    ops = [q['op'] for _m, path, q in r.http.seen if path == '/api/jtag/read']
    assert ops == ['0x11', '0x13', '0x13', '0x1']
    assert r.dev.on and r.dev.crystal == 'new' and not r.dev.key_hold and r.dev.presses == []
    assert 'discrepancies: 0' in r.text()
    assert F.PASSWORD not in r.text() and F.PASSWORD not in open(str(r.gate) + '.out').read()


# ---------------------------------------------------------------- snapshot mismatch → power off, the app is not started
@pytest.mark.parametrize('flip, why', [
    ((56,), 'ADC data became an output'),
    ((35,), 'an output became an input'),
    ((8,), 'undescribed pin 8 — output'),
    ((172,), 'MODE1 (grounded) — output'),
    ((169,), 'PE0 — output while PE1 = 0'),
    ((168,), 'PE1 — output'),
])
def test_snapshot_mismatch_powers_off(rig, flip, why):
    r = rig(dev=F.Device(flip=flip))
    assert r.run() == SC.E_OFF, r.text()
    assert r.ldr.started == []                                   # the app was not started
    assert not r.dev.on and r.dev.crystal == 'stock'
    assert r.dev.events[-3:] == ['release', 'reload', 'press 400']
    assert 'MISMATCH: pin %d' % flip[0] in r.text() and 'the device is off' in r.text()


def test_port_e_condition_uses_snapshot_levels(rig):
    # a write was in progress: PE1 = 0, PE2 = 1 — D must be inputs; the design drives them (as with PE2 = 0) → mismatch
    dev = F.Device(snap_pe=(0, 1, 0))
    r = rig(dev=dev)
    orig = dev.bits

    def bits():
        b = orig()
        for n in (165,):
            b[F.PL.PINS[n].ctl] = 0
        return b
    dev.bits = bits
    assert r.run() == SC.E_OFF
    assert 'pin 165' in r.text() and 'PE2=1' in r.text() and r.ldr.started == []


# ---------------------------------------------------------------- load failures
def test_load_failed_key_held_powers_off(rig):
    r = rig(dev=F.Device(load_result='not done'))
    assert r.run() == SC.E_OFF
    assert r.ldr.started == [] and not r.dev.on
    assert '/api/button/release' in r.http.paths() and r.dev.presses == [400]


def test_scheme_does_not_hold_power(rig):
    r = rig(dev=F.Device(holds_power=False))
    assert r.run() == SC.E_OFF
    assert 'key remained pressed' in r.text()
    assert not r.dev.on and r.dev.presses == []                  # went off on "release the key"; no press on a switched-off device
    assert r.ldr.started == []


def test_power_off_not_confirmed(rig):
    dev = F.Device(flip=(56,))
    r = rig(dev=dev)
    h = r.http.handle

    def handle(method, path, q, body):                           # the press "has no effect"
        if path == '/api/button' and q.get('ms') == '400':
            dev.presses.append(400)
            return 200, dict(ms=400, hold=0)
        return h(method, path, q, body)
    r.http.handle = handle
    assert r.run() == SC.E_OFF_UNSURE
    assert 'POWER-OFF NOT CONFIRMED' in r.text() and r.ldr.started == []


# ---------------------------------------------------------------- step 1 refusals: device untouched
def assert_no_load(r):
    assert '/api/fpga/upload' not in r.http.paths() and '/api/button' not in r.http.paths()
    assert r.dev.on and r.dev.crystal == 'stock' and r.ldr.started == []


def test_loader_not_in_menu(rig):
    r = rig(loader_kw=dict(menu_status=1))
    assert r.run() == SC.E_PRE
    assert r.http.seen == [] and r.mods == 0                     # the module was not touched over HTTP
    assert_no_load(r)


def test_not_our_loader(rig):
    r = rig(loader_kw=dict(build='launcher8'))
    assert r.run() == SC.E_PRE and r.http.seen == []


def test_low_battery(rig):
    r = rig(dev=F.Device(battery=4))
    assert r.run() == SC.E_PRE and '50 %' in r.text()
    assert_no_load(r)


def test_app_inf_names_other_file(rig):
    r = rig(loader_kw=dict(inf_design=F.make_design(seed=2)))
    assert r.run() == SC.E_PRE and 'APP.INF' in r.text()
    assert_no_load(r)


def test_crystal_not_stock(rig):
    r = rig(dev=F.Device(stock_usercode=0x0000C300))
    assert r.run() == SC.E_PRE and 'not hold the stock FPGA design' in r.text()
    assert_no_load(r)


def test_module_too_old(rig):
    r = rig(dev=F.Device(version='0.14.3'))
    assert r.run() == SC.E_PRE
    assert_no_load(r)


def test_instrument_off(rig):
    r = rig()
    r.dev.on = False
    assert r.run() == SC.E_PRE
    assert r.dev.presses == [] and '/api/button' not in r.http.paths()


def test_app_built_for_other_build(rig):
    """F1-B: APP.INF names the design file not by the gate record USERCODE — the app was built for another build: step 1 refusal,
    module untouched (the key was not pressed, there was no load)."""
    r = rig(gate=None)
    r.gate.write_text(json.dumps(gate_doc(r.sha, usercode='0x0000C301')))
    assert r.run() == SC.E_PRE, r.text()
    assert 'C301.FPG' in r.text() and r.http.seen == [] and r.dev.presses == [] and not r.dev.key_hold


def test_reload_powers_off_by_itself_no_press(rig):
    """F1-S return 1 (F1 review M-2): restoring the stock design removed the power hold — the device went off by itself; no press (on a switched-off
    device a 400 ms press would switch it on)."""
    r = rig(dev=F.Device(flip=(56,), reload_powers_off=True))
    assert r.run() == SC.E_OFF, r.text()
    assert not r.dev.on and r.dev.presses == [] and r.ldr.started == []
    assert 'went off by itself' in r.text()
