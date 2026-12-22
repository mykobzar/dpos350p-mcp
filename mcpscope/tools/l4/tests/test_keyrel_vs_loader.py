"""L4-S: `keyrel.py` against the REAL code of the L4-B loader (mcpscope/loader/host/l4b/keymodel.py: start src/ldr_apps.c, record and question
src/ldr_key.c, link src/ldr_esp.c — ESP_KEY_RELEASE; ESP module — host/esp_mod.c with the real upd_logic.c, cfg_logic.c, frame 10 op 6 per
the 0.15.0 code). FPGA design load by frames 7/8 — host/l3a substitute with a given outcome (as in test_l4b_key.py).
Substituted by the adapter (loader.c proto_cmd is not built for the PC): GET_STATUS — status E_STATE, detail = l3a_status_detail (the same
expression as loader.c GET_STATUS: ldr_key_held() ? AL_KEY_HELD : apps_status_detail()); GET_INFO — bit 21. The rest is the real code."""
import os
import struct
import sys

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l4 import keyrel as K

HOST = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', 'loader', 'host'))
_NAMES = ('ldrmodel', 'espmodel', 'intmodel', 'fsmodel', 'scenarios', 'mkplugin', 'buildutil', 'appsmodel', 'keymodel')
_saved = {k: sys.modules.pop(k) for k in _NAMES if k in sys.modules}
_path = list(sys.path)
sys.path.insert(0, os.path.join(HOST, 'l4b'))
import keymodel as KM  # noqa: E402
sys.path[:] = _path
_mine = {k: sys.modules.pop(k) for k in _NAMES if k in sys.modules}
sys.modules.update(_saved)
A = KM.A

FW = A.make_fw(8192, load=0x43800000, entry=0x40)
D1 = A.make_design(0x0000C401, 4096)


class RealLoader(L.Link):
    def __init__(self, k):
        self.k = k

    def request(self, cmd, payload=b'', timeout=None):
        if cmd == L.GET_INFO:
            o = bytearray(64)
            o[0] = 1
            struct.pack_into('<I', o, 8, K.CAP_KEY_RELEASE)
            return bytes(o)
        if cmd == K.GET_STATUS:
            raise L.DeviceError(cmd, L.E_STATE, 'status', self.k.status_detail())
        st, out, text, det = self.k.acmd(cmd, payload)
        if st:
            raise L.DeviceError(cmd, st, text, det)
        return out


@pytest.fixture
def k():
    d = KM.KeyDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.reset()
    d.set_batt(7)
    d.set_now(1000)
    d.mod_reset()
    d.mod_cfg(KM.M_V0150, 1)
    base = '/apps/MCP'
    d.mkdir(base)
    d.put(base + '/APP.BIN', FW)
    d.mkdir(base + '/FPGA')
    d.put(base + '/FPGA/0000C401.FPG', D1)
    inf = ('format=1\nname=MCP SCOPE\ntext=x\nversion=1.0\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW) +
           'design.FAST=FPGA/0000C401.FPG\ndesign_default=FAST\n' + A.sumline('FPGA/0000C401.FPG', D1))
    d.put(base + '/APP.INF', inf.encode())
    return d


def pc_fail(k, link):
    k.esp(A.E_FAIL_KEY)
    assert K.app_start(link, 'MCP') == b''                   # the real APP_START: OK before the load
    assert k.run_pending() == A.AL_KEY_HELD


def test_key_held_seen_by_tool(k):
    link = RealLoader(k)
    assert not K.key_held(link)
    pc_fail(k, link)
    assert K.key_held(link) and K.app_list_status(link) == K.APP_LIST_KEY_HELD
    with pytest.raises(K.KeyHeld):                           # "Standard" while the key is held — 13 in the APP_START reply
        K.app_start(link)


def test_key_release_reply_layout_from_loader(k):
    link = RealLoader(k)
    pc_fail(k, link)
    rep = K.key_release(link)
    assert rep.had_record and rep.dsf_read and not rep.still_held and not rep.question_removed
    assert rep.dsu1[:4] == b'DSU1' and rep.dsf_word(11) == 0
    assert not K.key_held(link) and k.mod(KM.S_OP10 + 6) == 1 and k.c7() == 0


def test_key_release_old_module_from_loader(k):
    k.mod_cfg(KM.M_V0150, 0)
    link = RealLoader(k)
    pc_fail(k, link)
    with pytest.raises(K.ModuleTooOld) as e:
        K.key_release(link)
    assert (e.value.status, e.value.detail) == (K.E_UNSUPPORTED, K.KEY_UNSUPPORTED_DETAIL) and K.key_held(link)
