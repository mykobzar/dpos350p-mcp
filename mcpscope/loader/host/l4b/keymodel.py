"""L4-B: key pressed after a boot failure (loader spec, key after failed boot) — the real loader code: app start src/ldr_apps.c (as in host/l3a:
ESP module during FPGA design load, identification and block — a substitute with given outcomes), the record and question of src/ldr_key.c, questions
src/ldr_ask.c, src/ldr_q.c, the channel src/ldr_esp.c (ESP_KEY_RELEASE, ESP_STATE) — against the ESP module model host/esp_mod.c
(the REAL upd_logic.c, cfg_logic.c of the ESP module behind the reply window model; frame 10 op 6 — a model per code 0.15.0 upd_esp.c:274-283,
enabled by M_V0150). The substitute passes the boot outcome to the ESP module (mod_key_set): key, word 10, pin 6.

    k = KeyDisk(); k.new(65536); k.mkfs(); k.mount(); k.reset()
    k.mod_reset(b'0.15.0', 1234567, 0x0BADF00D); k.mod_cfg(M_V0150, 1)
"""
import ctypes
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.dirname(HERE)
sys.path.insert(0, HOST)
sys.path.insert(0, os.path.join(HOST, 'l3a'))
import ldrmodel as LM  # noqa: E402
import appsmodel as A  # noqa: E402
import espmodel as EM  # noqa: E402

ESP = EM.ESP
SOURCES = LM.SOURCES[:-1] + [os.path.join(HOST, 'esp_mod.c'), os.path.join(ESP, 'upd_logic.c'),
                             os.path.join(ESP, 'cfg_logic.c')]
DEPENDS = A.DEPENDS + SOURCES + [os.path.join(ESP, f) for f in ('upd_logic.h', 'cfg_logic.h')]

C_ESP_STATE, C_ESP_KEY_RELEASE, C_GET_INFO = 0x0530, 0x053A, 0x0002
(M_V0150, M_KEY, M_PIN6, M_FSTATE, M_FRESULT, M_FSTOCK) = range(16, 22)
S_OP10, S_TX, S_KEY, S_POWER_OFF, S_KEY_CMD_REL = 16, 0, 33, 34, 35
KO_NONE, KO_PC, KO_MENU = 0, 1, 2
KQ_NONE, KQ_ASK, KQ_RETRY, KQ_OFF = 0, 1, 2, 3
KR_OK, KR_UNSUPPORTED, KR_NO_ANSWER, KR_REFUSED = 0, 1, 2, 3
EP_C7 = 0


def build(build_dir=None):
    build_dir = build_dir or os.path.join(LM.default_build(), 'l4b')
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl4b.so')
    fl = [*LM.BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-I', os.path.join(HOST, 'l3a'), '-I', HOST, '-I', LM.SRC, '-I', os.path.join(LM.L0, 'fatfs_conf'), '-I', LM.FATFS,
          '-I', ESP]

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
        saved = A._lib, A.build
        try:
            A._lib = None
            A.build = lambda build_dir=None: so
            L = A.lib()
        finally:
            A._lib, A.build = saved
        i64, u32, cp = ctypes.c_int64, ctypes.c_uint32, ctypes.c_char_p
        L.mod_stat.restype = i64
        L.mod_now.restype = i64
        L.mod_advance.argtypes = [i64]
        L.mod_cfg.argtypes = [ctypes.c_int, i64]
        L.mod_delay.argtypes = [ctypes.c_int, ctypes.c_int, i64]
        L.mod_reset.argtypes = [cp, u32, u32]
        L.ep_get.restype = i64
        L.l4b_key.argtypes = [ctypes.POINTER(u32)]
        L.l4b_key_line.restype = cp
        L.l4b_no_label.argtypes = [u32, u32]
        L.l4b_no_label.restype = cp
        L.l4b_key_set.argtypes = [u32, cp, cp, cp, u32]
        _lib = L
    return _lib


class KeyDisk(A.AppsDisk):
    def __init__(self, build_dir=None):
        self.L = lib(build_dir)

    def mod_reset(self, ver=b'0.15.0', length=EM.RUN_LEN, crc=EM.RUN_CRC):
        self.L.mod_reset(ver, length, crc)

    def mod_cfg(self, what, v):
        self.L.mod_cfg(what, int(v))

    def mod_delay(self, kind, op, us):
        self.L.mod_delay(kind, op, int(us))

    def mod(self, what):
        return self.L.mod_stat(what)

    def c7(self):
        return self.L.ep_get(EP_C7)

    def key(self):
        o = (ctypes.c_uint32 * 5)()
        self.L.l4b_key(o)
        return dict(on=o[0], origin=o[1], q=o[2], off_res=o[3], stock=o[4])

    def key_line(self):
        return self.L.l4b_key_line().decode()

    def no_label(self, now, batt=7):
        return self.L.l4b_no_label(batt, now & 0xffffffff).decode()

    def key_ms(self):
        return self.L.l3a_key_ms()

    def status_detail(self):
        return self.L.l3a_status_detail()

    def list_status(self):
        return self.L.l3a_list_status()

    def key_retry(self):
        return self.L.l3a_key_retry()
