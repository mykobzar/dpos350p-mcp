"""Loader 2.5.0: a stock-patch variant starts on an UNMODIFIED device — no ESP module at all.
Menu tick model on the real gates of src/ldr_menu.c (host/menumodel.py: ldr_apps.c + ldr_stockpatch.c, ldr_esp.c polling a
silent module, ldr_wifi.c with no TCP client). Shown: the folder is listed; a start confirmed on the screen (MA_GO) and a start
from the PC over USB (MA_PEND) run within the 3.025 s window of the last unanswered poll; the start sends no frame to the module.
The refusals of the start path without a module are in test_stockpatch.py (its fixture runs with a silent module)."""
import os
import struct
import sys

from conftest import M  # noqa: F401  (sets up the build folder)

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import menumodel as MM  # noqa: E402
import wifimodel as W  # noqa: E402
import espmodel as EM  # noqa: E402
import test_stockpatch as T  # noqa: E402

A, K = MM.A, MM.K


class Box:
    def __init__(self, d):
        self.d = d
        self.pc = W.Pc(d)

    def run(self, ms):
        return self.pc.tick(max(1, ms // 16), 0, (0, 0))


def make():
    base, stock = T.SY.iso_pair()
    d = MM.MenuDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.set_now(1000)
    d.mod_reset()
    d.mod_cfg(EM.M_SILENT, 1)                       # no module: nothing answers on SPI0
    d.restart()
    d.set_batt(7)
    d.counts_reset()
    d.L.tcp_close()                                 # no module, no Wi-Fi client
    T.load_nor(d, base)
    T.install(d, T.SY.folder(base, stock))
    return Box(d)


def test_listed_and_started_from_screen_without_module():
    b = make()
    d = b.d
    b.run(500)
    st, out, text, _ = d.acmd(A.C_APP_LIST)
    assert st == 0, text
    _, items = A.parse_app_list(out)
    assert [(i['name'], i['flags'], i['state']) for i in items[1:]] == [('Factory 2025619', 0x10, 0)]
    d.L.mh_set_go_sel(1, -1)                        # item confirmed by a second tap (run_menu m_go)
    t0, g0 = d.now(), d.m(MM.MH_GO)
    while d.m(MM.MH_GO) == g0 and d.now() - t0 < 10000:
        b.run(16)
    assert d.m(MM.MH_GO) == g0 + 1 and d.now() - t0 <= 3100, d.now() - t0
    tx = d.mod(K.S_TX)
    d.launch('STOCK', '', 1)                        # what menu_start does for the item (apps_launch, LBI_REASON_SCREEN)
    assert T.restarted(d)[0] == 1, d.msg()
    assert d.mod(K.S_TX) == tx                      # the start itself sent nothing to the module
    assert T.esp_frames(d) == []


def test_started_from_pc_over_usb_without_module():
    b = make()
    d = b.d
    b.run(500)
    st, _, text, _ = d.acmd(A.C_APP_START, b'STOCK\0')
    assert st == 0, text
    t0, p0 = d.now(), d.m(MM.MH_PEND)
    while d.m(MM.MH_PEND) == p0 and d.now() - t0 < 10000:
        b.run(16)
    assert d.m(MM.MH_PEND) == p0 + 1 and d.now() - t0 <= 3100, d.now() - t0
    assert T.restarted(d)[0] == 1, d.msg()
    assert struct.unpack('<I', d.ram(0x43FF9000, 4))[0] == 1
