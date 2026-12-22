"""L2-S: the PC ESP module firmware installer (`tools/l2/esp_installer.py`, logic unchanged) against the REAL loader built for
the PC (mcpscope/loader/host/intmodel.py: link src/ldr_esp.c, the screen question ldr_ask.c + ldr_espq.c + ldr_q.c — by the same path as
loader.c), and the REAL ESP module code 0.14.2 (upd_logic.c, cfg_logic.c) behind the reply-window model of L2-A. The operator at the screen is a model:
touches the screen according to the kind of question the loader builds (hold "UPDATE" 2 s / touch "CANCEL" / nothing).

What the PC build lacks and what is substituted here: the GET_INFO and BATTERY replies are built by loader.c proto_cmd,
which is not built for the PC — the adapter answers with the same layout (`loader.c:829-862`: MAX_REQ 4096, bits 0, 16, 17, 18, 19, 20,
version 2.2.0, "mcpscope-ldr2"; battery level, "fresh"). All other commands are the real loader code.
Also checked: the reply timeout (at least 7 s) and that BEGIN carries the version (finding no. 90)."""
import os
import struct
import sys

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2.tests.common import write_gate
from mcpscope.tools.m0 import fake_module as FM

HOST = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', 'loader', 'host'))
# In the same process tools/l1/ldr_link.py may already have loaded L1-A export modules under the same names (`ldrmodel`, `fsmodel`, `scenarios`,
# `mkplugin` from ~/dpos-data/scratch/mcpscope/L1/c-l1a-448ec25, where there is no patch/build) — we take ours and put the others back.
_NAMES = ('ldrmodel', 'espmodel', 'intmodel', 'fsmodel', 'scenarios', 'mkplugin', 'buildutil')
_saved = {k: sys.modules.pop(k) for k in _NAMES if k in sys.modules}
_path = list(sys.path)
sys.path.insert(0, HOST)
import intmodel as I  # noqa: E402
LM = I.LM
sys.path.insert(0, LM.L0)
import scenarios as SC  # noqa: E402
sys.path[:] = _path
for _k in _NAMES:
    sys.modules.pop(_k, None)
sys.modules.update(_saved)

CAPS = 1 | 1 << 16 | 1 << 17 | 1 << 18 | 1 << 19 | 1 << 20


@pytest.fixture(scope='module')
def base_image(tmp_path_factory):
    d = I.IntDisk()
    SC.make_disk(d, SC.CLEAN)
    p = tmp_path_factory.mktemp('img') / 'base.img'
    with open(p, 'wb') as f:
        f.write(d.raw(0, d.sectors()))
    return str(p)


class RealLoaderLink(L.Link):
    """PC link to the loader built for the PC; time — the loader time; the operator — by the loader screen."""

    def __init__(self, d, operator='confirm', batt=7):
        self.d, self.operator, self.batt = d, operator, batt
        self.calls = []                                   # (code, reply timeout, data)
        self.taps = 0

    def request(self, cmd, payload=b'', timeout=None):
        self.calls.append((cmd, timeout, bytes(payload)))
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0], o[1] = 1, 0
            struct.pack_into('<HII', o, 2, 4096, 2 << 20, CAPS)
            struct.pack_into('<I', o, 12, 0x02020000)
            o[16:29] = b'mcpscope-ldr2'
            return bytes(o)
        if cmd == L.BATTERY:
            self.d.set_batt(self.batt)
            return bytes([self.batt, 1, 0, 0]) + struct.pack('<I', 1)
        st, out, text, det = self.d.ucmd(cmd, bytes(payload))
        if st != 0:
            raise L.DeviceError(cmd, st, text, det)
        return out

    def reconnect(self, wait_s=30.0):
        return None

    def close(self):
        pass

    def now(self):
        return self.d.now() / 1000.0

    def _finger(self):
        n, lines = self.d.screen(0, 7, self.d.now())
        if not n:
            self.taps = 0
            return 0, (0, 0)
        work, phase, active = (int(x) for x in lines[0].split()[:3])
        if work or not phase or not active or self.operator == 'silent':
            return 0, (0, 0)
        if self.operator == 'confirm':
            return 1, LM.OK_XY
        self.taps += 1
        return (1, LM.NO_XY) if self.taps <= 6 else (0, (0, 0))

    def advance(self, s):
        end = self.d.now() + int(s * 1000)
        while (self.d.now() - end) & 0x80000000:
            down, xy = self._finger()
            self.d.etick(self.d.now() + 16, down, xy)


@pytest.fixture
def rig(base_image, tmp_path):
    d = I.IntDisk()
    d.load_image(base_image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    d.mod_reset(b'0.14.2', 900000, 0x12345678)
    d.set_now(1000)
    d.counts_reset()
    data = FM.make_image('0.14.3', size=20000)
    img = tmp_path / 'dposesp.bin'
    img.write_bytes(data)
    gate = tmp_path / 'gate.json'
    write_gate(str(gate), data)
    return d, data, ['--image', str(img), '--gate-record', str(gate), '--rollback-dir', str(tmp_path / 'rb'), '--go']


def run_installer(d, argv, operator):
    link = RealLoaderLink(d, operator)
    out = []
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    try:
        rc = EI.main(argv, link_factory=lambda: link, out=out.append, err=out.append, sleep=link.advance, now=link.now)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK', None)
    assert d.ep(I.EP_C7) == 0, 'S-7 at point %d' % d.ep(I.EP_C7_WHERE)
    return rc, link, '\n'.join(out)


def test_installer_confirm_real_loader(rig):
    d, data, argv = rig
    rc, link, text = run_installer(d, argv, 'confirm')
    assert rc == 0, text
    assert d.run_ver() == b'0.14.3' and d.ep(I.EP_APPLY) == 1
    assert d.mod(6) == 0                                  # S_PENDING (esp_mod.c): not on trial — confirmed
    # (a) timeout: every ESP_* request waits at least 7 s
    esp = [(c, t) for c, t, _ in link.calls if c in P.ESP_CMDS]
    assert esp and all(t is not None and t >= 7.0 and t == EL.ESP_TIMEOUT_S for c, t in esp), esp
    # (c) BEGIN without the probe flag carries the image version (non-empty, equal to the header — finding no. 90); probe — flag 1 (head_check is not done)
    begins = [pl for c, _, pl in link.calls if c == P.ESP_FW_BEGIN]
    main = [pl for pl in begins if not struct.unpack_from('<I', pl, 8)[0] & 1]
    assert main and all(pl[12:44].rstrip(b'\0') == b'0.14.3' and pl[12:44].rstrip(b'\0') == data[48:80].rstrip(b'\0') for pl in main)
    assert any(struct.unpack_from('<I', pl, 8)[0] & 1 for pl in begins)


@pytest.mark.parametrize('operator', ['decline', 'silent'])
def test_installer_refused_real_loader(rig, operator):
    d, data, argv = rig
    rc, link, text = run_installer(d, argv, operator)
    assert rc == 3, text
    assert d.run_ver() == b'0.14.2' and d.ep(I.EP_APPLY) == 0
    assert d.mod(4) == 0                                  # S_STATE: the ESP module discarded the image (IDLE)


# ---------------------------------------------------------------- L2-G: esp_ctl probe against the real loader and the real ESP module
from mcpscope.tools.l2 import esp_ctl as EC  # noqa: E402

EM = I.EM


class DropLink(RealLoaderLink):
    """Link drop on request no. k: 'before' — before execution, 'after' — after it (reply lost)."""

    def __init__(self, d, drop=None, die=False, **kw):
        super().__init__(d, **kw)
        self.n, self.drop, self.die, self.down = 0, drop, die, False

    def request(self, cmd, payload=b'', timeout=None):
        if self.down:
            raise L.LinkLost('no link')
        self.n += 1
        if self.drop and self.drop[0] == self.n:
            if self.drop[1] == 'before':
                self.down = True
            raise L.LinkLost('drop before execution')
            try:
                super().request(cmd, payload, timeout)
            except L.DeviceError:
                pass
            self.down = True
            raise L.LinkLost('drop after execution')
        return super().request(cmd, payload, timeout)

    def reconnect(self, wait_s=30.0):
        if self.die:
            raise L.LinkLost('no link')
        self.down = False


def run_ctl(d, tmp_path, cmd, link=None, go=True):
    link = link or RealLoaderLink(d)
    out = []
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    try:
        rc = EC.main([cmd, '--rollback-dir', str(tmp_path / 'rb')] + (['--go'] if go else []), link_factory=lambda: link, out=out.append, err=out.append,
                     sleep=link.advance, now=link.now)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK', None)
    assert d.ep(I.EP_C7) == 0, 'S-7 at point %d' % d.ep(I.EP_C7_WHERE)
    return rc, link, '\n'.join(out)


@pytest.fixture
def mrig(base_image):
    d = I.IntDisk()
    d.load_image(base_image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    d.mod_reset(b'0.14.2', 900000, 0x12345678)
    d.set_now(1000)
    d.counts_reset()
    return d


def untouched(d):
    """Neither "apply" (op 2) nor "confirm" (op 3); no restarts; the same firmware; did not go on trial."""
    return (d.mod(EM.S_OP10 + 2) == 0 and d.mod(EM.S_OP10 + 3) == 0 and d.ep(I.EP_APPLY) == 0 and d.mod(EM.S_RESTARTS) == 0
            and d.run_ver() == b'0.14.2' and d.mod(EM.S_PENDING) == 0)


def test_probe_real_loader_ok(mrig, tmp_path):
    d = mrig
    rc, link, text = run_ctl(d, tmp_path, 'probe')
    assert rc == 0, text
    assert d.mod(EM.S_STATE) == EM.MS_IDLE and untouched(d)
    assert d.mod(EM.S_K9) >= 3 and d.mod(EM.S_OP10 + 1) == 1 and d.mod(EM.S_OP10 + 4) >= 1          # chunks of kind 9, one "begin", "cancel"
    begins = [pl for c, _, pl in link.calls if c == P.ESP_FW_BEGIN]
    assert begins and all(struct.unpack_from('<I', pl, 8)[0] == 1 for pl in begins)                  # the "probe" flag everywhere
    assert not {c for c, _, _ in link.calls} & {P.ESP_FW_APPLY, P.ESP_FW_CONFIRM, P.ESP_NET_SET, P.ESP_RESTART, L.FILE_WRITE}


def test_probe_real_loader_dry_run_and_preconditions(mrig, tmp_path):
    d = mrig
    rc, link, text = run_ctl(d, tmp_path, 'probe', go=False)
    assert rc == 0 and link.calls == []
    d.mod_cfg(EM.M_FPGA, 1)
    rc, link, text = run_ctl(d, tmp_path, 'probe')
    assert rc == 1 and d.mod(EM.S_K9) == 0 and untouched(d)
    d.mod_cfg(EM.M_FPGA, 0)
    rc, link, text = run_ctl(d, tmp_path, 'probe', link=RealLoaderLink(d, batt=3))
    assert rc == 1 and 'batter' in text.lower() and d.mod(EM.S_K9) == 0


def test_probe_real_loader_module_pending_still_allowed(mrig, tmp_path):
    d = mrig
    d.mod_cfg(EM.M_PENDING, 1)
    rc, link, text = run_ctl(d, tmp_path, 'probe')
    assert rc == 0, text
    assert d.mod(EM.S_PENDING) == 1 and d.mod(EM.S_OP10 + 2) == 0 and d.mod(EM.S_OP10 + 3) == 0


def settle_idle(d, tmp_path):
    """After a probe failure: the ESP module hears again, we reset reception (fw-cancel) — idle."""
    d.mod_cfg(EM.M_SILENT_FROM_TX, -1)
    d.mod_cfg(EM.M_SILENT, 0)
    rc, link, text = run_ctl(d, tmp_path / 'fix', 'fw-cancel')
    assert d.mod(EM.S_STATE) == EM.MS_IDLE, text


def test_probe_real_loader_module_silent_from_every_transmission(mrig, base_image, tmp_path):
    d = mrig
    t0 = d.mod(EM.S_TX)
    run_ctl(d, tmp_path / 'z', 'probe')
    total = d.mod(EM.S_TX) - t0                           # transfers to the ESP module during a clean probe
    assert total >= 8
    bad = 0
    for k in range(0, total + 2):
        d.mod_reset(b'0.14.2', 900000, 0x12345678)
        d.counts_reset()
        tx0 = d.mod(EM.S_TX)
        d.mod_cfg(EM.M_SILENT_FROM_TX, tx0 + k)
        rc, link, text = run_ctl(d, tmp_path / ('k%d' % k), 'probe')
        assert rc in (0, 1, 2), (k, text)
        bad = bad + (rc != 0)
        assert untouched(d), k
        settle_idle(d, tmp_path / ('k%d' % k))
        assert untouched(d), k
    assert bad >= total // 2                                  # silence of the ESP module at the start and in the middle of the probe breaks the probe (late transfers — menu polling)


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_probe_real_loader_link_drop_every_request(mrig, tmp_path, mode, die):
    d = mrig
    l0 = DropLink(d)
    rc, _, _ = run_ctl(d, tmp_path / 'z', 'probe', link=l0)
    assert rc == 0
    total = l0.n
    assert total >= 8
    for k in range(1, total + 1):
        d.mod_reset(b'0.14.2', 900000, 0x12345678)
        d.counts_reset()
        link = DropLink(d, (k, mode), die)
        rc, link, text = run_ctl(d, tmp_path / ('k%d' % k), 'probe', link=link)
        assert rc in (0, 1, 2), (k, text)
        assert not (die and rc == 0), k
        assert untouched(d), (k, mode, die)
        assert not {c for c, _, _ in link.calls} & {P.ESP_FW_APPLY, P.ESP_FW_CONFIRM}
        settle_idle(d, tmp_path / ('k%d' % k))
