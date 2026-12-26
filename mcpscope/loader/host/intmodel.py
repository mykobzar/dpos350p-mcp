"""L2-S: end-to-end loader model — the real loader code as a whole along the same path as on the device (host/files.c: ldr_files.c,
ldr_upd.c, ldr_ask.c, ldr_espq.c, ldr_appdel.c, ldr_q.c, ldr_esp.c; channel port — host/esp_port.c) on the L0-B disk model, against
the REAL ESP module code 0.14.2 (mcpscope/esp/main/upd_logic.c, cfg_logic.c — unchanged) behind the L2-A reply window model
(host/esp_mod.c). The only difference from ldrmodel.LdrDisk is the ESP module: there it is a frame-level stub (host/esp_stubmod.c).

    d = IntDisk(); d.load_image(...); d.mount(); d.reset()
    d.mod_reset(b'0.14.2', 1234567, 0x0BADF00D)
    st, out, text, det = d.ucmd(C_ESP_STATE)        # like the loader's proto_cmd
    d.menu(1000)                                    # menu ticks: ESP module polling and the question tick
"""
import ctypes
import os
import subprocess

import ldrmodel as LM
import espmodel as EM

ESP = EM.ESP
SOURCES = LM.SOURCES[:-1] + [os.path.join(LM.HERE, 'esp_mod.c'), os.path.join(ESP, 'upd_logic.c'),
                             os.path.join(ESP, 'cfg_logic.c'), os.path.join(ESP, 'auth_logic.c')]   # T8: needed by cfg_logic.c of 0.16.0
DEPENDS = LM.DEPENDS + SOURCES + [os.path.join(ESP, f) for f in ('upd_logic.h', 'cfg_logic.h', 'auth_logic.h')]
(EP_C7, EP_C7_WHERE, EP_WIPES, EP_TX, EP_APPLY, EP_OPEN, EP_EQ_STATE, EP_EQ_FLAGS, EP_EQ_REASON, EP_DECL,
 EP_NOW, EP_LAST_FREE, EP_RST) = range(13)


def build_int(build_dir=None):
    build_dir = build_dir or LM.default_build()
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl2int.so')
    fl = [*LM.BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-I', LM.HERE, '-I', LM.SRC, '-I', os.path.join(LM.L0, 'fatfs_conf'), '-I', LM.FATFS, '-I', ESP]
    return LM.BU.ensure(so, DEPENDS + LM._hdrs(), fl, lambda out: subprocess.run(['gcc', *fl, *SOURCES, '-o', out], check=True,
                                                                                capture_output=True, text=True))


_lib = None


def lib_int(build_dir=None):
    """Like ldrmodel.lib, but its own library with the real ESP module; functions mod_* (esp_mod.c) and ep_* (files.c)."""
    global _lib
    if _lib is None:
        so = build_int(build_dir)
        saved = LM._lib, LM.build
        try:
            LM._lib = None
            LM.build = lambda build_dir=None: so
            L = LM.lib()
        finally:
            LM._lib, LM.build = saved
        i64, u32 = ctypes.c_int64, ctypes.c_uint32
        L.ep_get.restype = i64
        L.ep_menu.argtypes = [u32]
        L.ep_tick.argtypes = [u32, u32, u32, u32]
        L.ep_want_nor.argtypes = [u32]
        L.ep_scan.argtypes = [ctypes.c_char_p, u32]
        L.ep_scan.restype = u32
        L.mod_stat.restype = i64
        L.mod_now.restype = i64
        L.mod_advance.argtypes = [i64]
        L.mod_cfg.argtypes = [ctypes.c_int, i64]
        L.mod_delay.argtypes = [ctypes.c_int, ctypes.c_int, i64]
        L.mod_deaf_range.argtypes = [i64, i64]
        L.mod_reset.argtypes = [ctypes.c_char_p, u32, u32]
        L.mod_run_ver.restype = ctypes.c_char_p
        L.mod_run_len.restype = u32
        L.mod_run_crc.restype = u32
        L.mod_http_image.argtypes = [ctypes.c_char_p, u32, u32, ctypes.c_char_p]
        L.mod_nv_get.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
        L.mod_nv_set.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
        L.mod_nv_erase.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        L.mod_start.argtypes = [ctypes.c_int]
        _lib = L
    return _lib


class IntDisk(LM.LdrDisk):
    def __init__(self, build_dir=None):
        self.L = lib_int(build_dir)

    def counts_reset(self):
        self.L.ep_counts_reset()

    def ep(self, what):
        return self.L.ep_get(what)

    def now(self):
        return self.L.ep_get(EP_NOW) & 0xffffffff

    def menu(self, ms):
        self.L.ep_menu(int(ms))

    def etick(self, now, down=0, xy=(0, 0)):
        return self.L.ep_tick(now & 0xffffffff, 1 if down else 0, xy[0], xy[1])

    def want_nor(self, on):
        self.L.ep_want_nor(1 if on else 0)

    def scan(self, pat):
        return self.L.ep_scan(pat, len(pat))

    def nor_free(self):
        return self.L.ep_nor_free()

    # ---- ESP module (esp_mod.c of L2-A)
    def mod_reset(self, ver=EM.RUN_VER, length=EM.RUN_LEN, crc=EM.RUN_CRC):
        self.L.mod_reset(ver, length, crc)

    def mod_cfg(self, what, v):
        self.L.mod_cfg(what, int(v))

    def mod(self, what):
        return self.L.mod_stat(what)

    def mod_delay(self, kind, op, us):
        self.L.mod_delay(kind, op, int(us))

    def http_image(self, img, ver=b'0.14.3'):
        import zlib
        return self.L.mod_http_image(img, len(img), zlib.crc32(img), ver)

    def run_ver(self):
        return self.L.mod_run_ver()

    # ---- T8: the module as 0.16.0 (as espmodel.Esp)
    def nv(self, ns, key):
        b = ctypes.create_string_buffer(80)
        return b.value if self.L.mod_nv_get(ns, key, b, 80) else None

    module = EM.Esp.module
