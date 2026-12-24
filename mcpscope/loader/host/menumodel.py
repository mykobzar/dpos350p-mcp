"""Return 1 of L4-S (L4 review S-3, S-2, M-1, M-3, M-4, M-5): model of the loader menu tick on the REAL gates of src/ldr_menu.c.

Build = the L4-B model (host/l4b/keymodel.py: src/ldr_apps.c with frames 7/8 substituted by host/l3a, ldr_key.c, ldr_esp.c against the
ESP module model host/esp_mod.c — real upd_logic.c, cfg_logic.c) + the L4-A Wi-Fi channel (src/ldr_wifi.c via host/wifi_host.c, both
parsers host/proto2_host.c, TCP 5350 bridge host/esp_tcp.c) + host/menu_host.c (menu tick: the same ldr_menu.c functions that
loader.c run_menu calls). PC side — wifimodel.Pc (protocol frames over TCP and USB, 16 ms ticks).

    d = MenuDisk(); d.new(65536); d.mkfs(); d.mount(); d.restart(); d.mod_reset(); d.tcp_connect()
    pc = W.Pc(d); pc.tick(10)
"""
import ctypes
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'l3a'))
sys.path.insert(0, os.path.join(HERE, 'l4b'))
import ldrmodel as LM  # noqa: E402
import keymodel as K  # noqa: E402
import wifimodel as W  # noqa: E402

A = K.A
KIT = os.path.join(LM.SRC, 'fnui')
SOURCES = K.SOURCES + [os.path.join(HERE, 'proto2_host.c')]
KIT_FLAGS = ['-DFN_LEVEL=3'] + [a for d in ('include', 'fonts', 'src') for a in ('-I', os.path.join(KIT, d))]
DEPENDS = sorted(set(K.DEPENDS + W.DEPENDS + [os.path.join(HERE, 'menu_host.c'), os.path.join(LM.SRC, 'ldr_menu.c'),
                                                   os.path.join(HERE, 'mdraw_host.c'), os.path.join(LM.SRC, 'ldr_mdraw.c')] + SOURCES
                                 + glob.glob(os.path.join(KIT, '*', '*.h'))))
(MH_STD, MH_PEND, MH_RETRY, MH_GO, MH_REBOOTS, MH_T_STD, MH_T_RETRY, MH_T_GO, MH_TX_OPEN, MH_LOCK_S_OPEN, MH_POLLS_WAITING,
 MH_OPEN, MH_LAST_TX, MH_LOCK_S, MH_DSF_DUE) = range(15)
LBD_WAIT, LBD_OFF, LBD_KEY = 0, 1, 2
KO_UNKNOWN = 3


def build(build_dir=None):
    build_dir = build_dir or os.path.join(LM.default_build(), 'menu')
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl4menu.so')
    fl = [*LM.BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-DLDR_WIFI_HOST', '-DLDR_MENU_HOST', '-I', os.path.join(HERE, 'l3a'), '-I', HERE, '-I', LM.SRC,
          '-I', os.path.join(LM.L0, 'fatfs_conf'), '-I', LM.FATFS, '-I', K.ESP, *KIT_FLAGS]

    def make(out):
        r = subprocess.run(['gcc', *fl, *SOURCES, '-o', out], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(r.stderr[-4000:])
    return LM.BU.ensure(so, DEPENDS + LM._hdrs(), fl, make)


_lib = None


def lib(build_dir=None):
    global _lib
    if _lib is None:
        so = build(build_dir)
        saved = K._lib, K.build
        try:
            K._lib = None
            K.build = lambda build_dir=None: so
            L = K.lib()
        finally:
            K._lib, K.build = saved
        i64, u32, cp = ctypes.c_int64, ctypes.c_uint32, ctypes.c_char_p
        L.mh_tick.argtypes = [u32, u32, u32, u32]
        L.mh_get.restype = i64
        L.mh_get.argtypes = [ctypes.c_int]
        L.mh_set_go.argtypes = [ctypes.c_int]
        L.mh_retry_arm.argtypes = [cp]
        L.mh_lock_pending.argtypes = [u32]
        L.mh_key_status_text.restype = cp
        L.mh_key_unv.restype = u32
        L.mh_get_status_detail.restype = u32
        L.mh_lb_decide.argtypes = [u32] * 12
        L.wh_get.restype = i64
        L.wh_get.argtypes = [ctypes.c_int]
        L.tcp_send.argtypes = [cp, u32]
        L.tcp_send.restype = u32
        L.tcp_recv.argtypes = [cp, u32]
        L.tcp_recv.restype = u32
        L.tcp_stat.restype = i64
        L.tcp_stat.argtypes = [ctypes.c_int]
        L.tcp_hold.argtypes = [ctypes.c_int]
        L.usb_pc_send.argtypes = [cp, u32]
        L.usb_pc_send.restype = u32
        L.usb_pc_recv.argtypes = [cp, u32]
        L.usb_pc_recv.restype = u32
        L.hu_set_delay.argtypes = [u32]
        L.wh_wlin_has.argtypes = [cp, u32]
        L.wh_wlin_has.restype = u32
        L.ep_get.restype = i64
        L.ep_get.argtypes = [ctypes.c_int]
        L.mod_stat.restype = i64
        L.mod_stat.argtypes = [ctypes.c_int]
        L.mod_deaf_range.argtypes = [i64, i64]
        L.mu_tick.argtypes = [u32, u32, u32, u32]
        L.mu_get.restype = i64
        L.mu_get.argtypes = [ctypes.c_int]
        L.mu_add.argtypes = [cp, cp, cp, cp, u32, u32, cp, u32, cp, u32, cp, cp, u32, u32]
        L.mu_env.argtypes = [u32] * 4
        L.mu_start_shown.argtypes = [cp]
        L.mu_prog.argtypes = [u32] * 3
        L.mu_msg.restype = L.mu_launched.restype = cp
        L.mu_hit.restype = L.mu_progress.restype = u32
        L.mu_dir_index.argtypes = [cp]
        L.ui_unit_frame.restype = ctypes.c_void_p
        L.mu_held.restype = L.mu_held_key.restype = cp
        _lib = L
    return _lib


class MenuDisk(K.KeyDisk):
    def __init__(self, build_dir=None):
        self.L = lib(build_dir)

    def restart(self):
        """Loader restarted (power-on, REBOOT, watchdog): memory — fresh, entry into the menu (DSF1 first)."""
        self.L.mh_restart()

    def now(self):
        return self.L.ep_get(10) & 0xffffffff

    def wtick(self, now, down=0, xy=(0, 0)):
        return self.L.mh_tick(now & 0xffffffff, 1 if down else 0, xy[0], xy[1])

    def counts_reset(self):
        self.L.ep_counts_reset()

    def ep(self, what):
        return self.L.ep_get(what)

    def m(self, what):
        return self.L.mh_get(what)

    def w(self, what):
        return self.L.wh_get(what)

    def tcp_connect(self):
        self.L.tcp_connect()

    def tcp_close(self):
        self.L.tcp_close()

    def tcp(self, what):
        return self.L.tcp_stat(what)
