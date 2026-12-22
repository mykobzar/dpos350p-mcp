"""L3-A: app folder and launch logic (src/ldr_apps.c) on the L0-B disk model — ctypes wrapper.

Build: mcpscope/tools/l0/l0fs.c (unmodified) + FatFs R0.13c, with -I host/l3a first: `#include "files.c"` picks up
host/l3a/files.c, and that one — host/files.c (ldr_files.c, ldr_upd.c) and src/ldr_apps.c. All LdrDisk (L1) methods work;
the l3a_* methods are added.
"""
import ctypes
import os
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.dirname(HERE)
sys.path.insert(0, HOST)
import ldrmodel as LM  # noqa: E402

SRC = LM.SRC
DEPENDS = LM.DEPENDS + [os.path.join(HERE, 'files.c'), os.path.join(SRC, 'ldr_apps.c'), os.path.join(SRC, 'ldr_apps.h'),
                        os.path.join(SRC, 'ldr_stockpatch.c'),
                        os.path.join(LM.ROOT, 'fw', 'core', 'bootinfo_abi.h')]
# each working copy has its own folder — like ldrmodel.DEFAULT_BUILD (L3-B): a shared one would put foreign code into tests
DEFAULT_BUILD = os.path.join(LM.DEFAULT_BUILD, 'l3a')

C_APP_LIST, C_APP_START = 0x0510, 0x0511
AS_OK, AS_NO_INF, AS_DAMAGED, AS_OTHER = 0, 1, 2, 3
DS_OK, DS_MISSING, DS_LEN, DS_CRC = 0, 1, 2, 3
AF_ICON, AF_CAL_REQ, AF_TMP, AF_DIR = 1, 2, 4, 8
AK_UNKNOWN, AK_STOCK, AK_S9 = 0, 1, 3
(E_OK, E_SILENT, E_SEND_SILENT, E_SEND_REFUSE, E_ARM_SILENT, E_LOAD_REFUSE, E_LOAD_FAILED, E_LOAD_BUSY, E_LOAD_SILENT,
 E_KEY_HELD, E_LOAD_HANG, E_FAIL_KEY, E_FAIL_KEY_NOSTOCK) = range(13)      # L4-B: 11, 12 — FAILED and key pressed
(AL_OK, AL_NO_APP, AL_NOT_WHOLE, AL_FW, AL_NO_KIND, AL_DESIGN_FILE, AL_BATT, AL_ESP, AL_LOCK, AL_IDENT, AL_CAL, AL_BUSY,
 AL_LOCK_PENDING, AL_KEY_HELD) = range(14)                                  # L4-B: 13 — key pressed (loader spec, key after failed boot)
LBI_ADDR, LBI_DATA = 0x43700000, 0x43701000


def build(build_dir=None):
    build_dir = build_dir or os.path.join(LM.default_build(), 'l3a')
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl3a.so')
    fl = [*LM.BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-I', HERE, '-I', HOST, '-I', SRC, '-I', os.path.join(LM.L0, 'fatfs_conf'), '-I', LM.FATFS]

    def make(out):
        r = subprocess.run(['gcc', *fl, *LM.SOURCES, '-o', out], capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(r.stderr[-4000:])
    return LM.BU.ensure(so, DEPENDS + LM._hdrs() + [os.path.join(HERE, f) for f in os.listdir(HERE) if f.endswith('.c')], fl, make)


_lib = None


def lib(build_dir=None):
    global _lib
    if _lib is None:
        so = build(build_dir)
        saved = LM._lib, LM.build
        try:
            LM._lib = None
            LM.build = lambda build_dir=None: so
            L = LM.lib()
        finally:
            LM._lib, LM.build = saved
        u32, cp, i32 = ctypes.c_uint32, ctypes.c_char_p, ctypes.c_int
        P = ctypes.POINTER
        L.l3a_esp.argtypes = [u32]
        L.l3a_design.argtypes = [u32, u32, i32, i32, u32]
        L.l3a_log.restype = cp
        L.l3a_msg.restype = cp
        L.l3a_code.restype = u32
        L.l3a_lock_pending.restype = u32
        L.l3a_lock_on.restype = u32
        L.l3a_jumped.argtypes = [P(u32)]
        L.l3a_jumped.restype = u32
        L.l3a_scans.restype = u32
        L.l3a_other_busy.restype = u32
        L.l3a_ram.argtypes = [u32, u32, cp]
        L.l3a_cmd.argtypes = [ctypes.c_uint16, cp, u32, P(P(ctypes.c_uint8)), P(u32), P(cp), P(u32)]
        L.l3a_launch.argtypes = [cp, cp, u32]
        L.l3a_lock_poll.argtypes = [u32]
        L.l3a_parse.argtypes = [cp, u32, cp, P(u32)]
        L.l3a_get.argtypes = [cp, cp, cp, P(u32)]
        L.l3a_menu.argtypes = [cp, u32]
        L.l3a_menu.restype = u32
        L.l3a_icon.argtypes = [cp, cp]
        L.l3a_probe.argtypes = [u32]
        L.l3a_menu_need.argtypes = [u32, u32, i32]
        L.l3a_probe_st.restype = u32
        L.l3a_key_ms.restype = u32                     # L4-B
        L.l3a_status_detail.restype = u32
        L.l3a_list_status.restype = u32
        L.l3a_key_retry.restype = i32
        L.l3a_esp_up_at.argtypes = [u32]               # L4.1
        L.l3a_tick.restype = u32
        L.l3a_set_tick.argtypes = [u32]
        L.l3a_wait_info.argtypes = [P(u32)]
        L.l3a_wait_info.restype = u32
        L.l3a_wait_probe.argtypes = [P(ctypes.c_uint16), u32]
        L.l3a_wait_probe_res.argtypes = [u32, P(u32), cp]
        L.l3a_wait_probe_res.restype = i32
        L.l3a_nor_put.argtypes = [u32, cp, u32]        # 2.5.0 stock-patch
        L.l3a_live_put.argtypes = [u32, cp, u32]
        L.l3a_sp_set.argtypes = [u32, u32]
        L.l3a_root_readdir_fail.argtypes = [u32]
        L.l3a_sp_restarted.argtypes = [P(u32)]
        L.l3a_sp_restarted.restype = u32
        _lib = L
    return _lib


class AppsDisk(LM.LdrDisk):
    def __init__(self, build_dir=None):
        self.L = lib(build_dir)

    def reset(self):
        self.L.l3a_reset()

    def esp(self, mode):
        self.L.l3a_esp(mode)

    def design(self, kind=AK_STOCK, running=0, lock_set=0, lock_clear=0, after_load=0xFFFFFFFF):
        self.L.l3a_design(kind, running, lock_set, lock_clear, after_load)

    def log(self):
        return self.L.l3a_log().decode().split()

    def msg(self):
        return self.L.l3a_msg().decode()

    def code(self):
        return self.L.l3a_code()

    def lock_pending(self):
        return self.L.l3a_lock_pending()

    def lock_on(self):
        return self.L.l3a_lock_on()

    def jumped(self):
        e = ctypes.c_uint32()
        j = self.L.l3a_jumped(ctypes.byref(e))
        return (e.value if j else None)

    def ram(self, addr, n):
        b = ctypes.create_string_buffer(n)
        self.L.l3a_ram(addr, n, b)
        return b.raw

    def acmd(self, code, payload=b''):
        out = ctypes.POINTER(ctypes.c_uint8)()
        n, text, det = ctypes.c_uint32(), ctypes.c_char_p(), ctypes.c_uint32()
        buf = ctypes.create_string_buffer(bytes(payload), max(len(payload), 1))   # own copy of the request (rework 3 of L2-S, R-1)
        st = self.L.l3a_cmd(code, buf, len(payload), ctypes.byref(out), ctypes.byref(n), ctypes.byref(text),
                            ctypes.byref(det))
        return st, ctypes.string_at(out, n.value), (text.value or b'').decode(), det.value

    def run_pending(self):
        return self.L.l3a_run_pending()

    def launch(self, folder, kind='', reason=1):
        return self.L.l3a_launch(folder.encode(), kind.encode(), reason)

    def lock_poll(self, now):
        return self.L.l3a_lock_poll(now)

    def parse(self, text):
        b = text.encode('latin-1') if isinstance(text, str) else text
        why = ctypes.create_string_buffer(64)
        nd = ctypes.c_uint32()
        r = self.L.l3a_parse(b, len(b), why, ctypes.byref(nd))
        return r, why.value.decode(), nd.value

    def get(self, folder):
        why, name = ctypes.create_string_buffer(64), ctypes.create_string_buffer(64)
        o = (ctypes.c_uint32 * 12)()
        if self.L.l3a_get(folder.encode(), why, name, o):
            return None
        return dict(state=o[0], flags=o[1], n_designs=o[2], dflt=o[3], ds=list(o[4:4 + o[2]]),
                    reason=why.value.decode(), name=name.value.decode())

    def menu(self):
        b = ctypes.create_string_buffer(2048)
        self.L.l3a_menu(b, 2048)
        return [x for x in b.value.decode().split('\n') if x]

    def icon(self, folder):
        b = ctypes.create_string_buffer(4608)
        return b.raw if self.L.l3a_icon(folder.encode(), b) == 0 else None

    # ---- L4.1: waiting for the ESP module after power-on
    def esp_up_at(self, t_ms):
        self.L.l3a_esp_up_at(t_ms)

    def now_ms(self):
        return self.L.l3a_tick()

    def wait_info(self):
        o = (ctypes.c_uint32 * 5)()
        n = self.L.l3a_wait_info(o)
        return dict(notes=o[0], left_s=o[1], first=o[2], last=o[3], starting=o[4], status_frames=n)

    def wait_probe(self, cmds):
        a = (ctypes.c_uint16 * len(cmds))(*cmds)
        self.L.l3a_wait_probe(a, len(cmds))
        self._wp = len(cmds)

    def wait_probe_res(self):
        res = []
        for i in range(self._wp):
            det, t = ctypes.c_uint32(), ctypes.create_string_buffer(96)
            st = self.L.l3a_wait_probe_res(i, ctypes.byref(det), t)
            res.append((st, det.value, t.value.decode()))
        return res

    def app_list(self):
        st, out, text, _ = self.acmd(C_APP_LIST)
        assert st == 0, text
        return parse_app_list(out)


def parse_app_list(raw):
    """APP_LIST layout (ldr_apps.c apps_list = mcpscope/tools/l3/applist.py of L3-V). → (status, [dict])."""
    n, status, k, items = raw[0], raw[1], 2, []

    def rd():
        nonlocal k
        ln = raw[k]
        s = raw[k + 1:k + 1 + ln]
        assert len(s) == ln
        k += 1 + ln
        return s.decode('ascii')
    for _ in range(n):
        flags = raw[k]
        k += 1
        name, path = rd(), rd()
        state, reason, icon = raw[k], raw[k + 1], raw[k + 2]
        k += 3
        text, version = rd(), rd()
        nd = raw[k]
        k += 1
        designs = [rd() for _ in range(nd)]
        default = rd()
        items.append(dict(flags=flags, name=name, path=path, state=state, reason=reason, icon=icon, text=text,
                          version=version, designs=designs, default=default))
    assert k == len(raw), 'extra bytes'
    return status, items


# ------------------------------------------------------------------ images for checks
def crc(b):
    return zlib.crc32(b) & 0xffffffff


def make_fw(n=4096, load=0x43800000, entry=0, name='TESTAPP', seed=1):
    import random
    rnd = random.Random(seed)
    body = bytes(rnd.getrandbits(8) for _ in range(n - n % 4))
    s = sum(struct.unpack('<%dI' % (len(body) // 4), body)) & 0xffffffff
    hdr = struct.pack('<8I', 0x50434D44, 2, load, len(body), entry, s, 0x20250619, 1)
    return hdr + name.encode().ljust(32, b'\0') + body


def make_design(build, n=2048, seed=2):
    import random
    rnd = random.Random(seed + build)
    return bytes(rnd.getrandbits(8) for _ in range(n))


def sumline(path, data):
    return 'sum.%s=%d,%08X\n' % (path, len(data), crc(data))
