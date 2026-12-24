"""mcpscope loader logic (stage L1) on the L0-B disk model — ctypes wrapper.

Build: mcpscope/tools/l0/l0fs.c (the L0-B model, unmodified) + FatFs R0.13c from mcpscope/tools/l0/third_party, but with
-I mcpscope/loader/host first: `#include "files.c"` in l0fs.c picks up the adapter host/files.c, and that one picks up the real sources
of the new loader (src/ldr_files.c, src/ldr_upd.c). All methods of the disk model (fsmodel.Disk: image, write journal,
power-cut snapshots, fsck, l0_files_cmd commands) work as in L0-B, but over the new loader code.

    d = LdrDisk()                    # own library; the L0-B fsmodel.Disk in the same process is not affected
    d.new(sectors); d.mkfs(); d.mount()
    d.reset(); d.set_batt(7); d.set_now(0)
    st, out, text, detail = d.ucmd(C_LOADER_UPDATE)      # like the loader's proto_cmd (ldr_gate → …)
    d.tick(now, down, x, y)                               # menu tick with touch
    d.replace()                                           # steps 6–7 on their own (for the journal and power-cut snapshots)
"""
import ctypes
import glob
import os
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.abspath(os.path.join(HERE, '..'))
ROOT = os.path.abspath(os.path.join(LOADER, '..', '..'))
L0 = os.path.join(ROOT, 'mcpscope', 'tools', 'l0')
FATFS = os.path.join(L0, 'third_party', 'fatfs-r0.13c')
SRC = os.path.join(LOADER, 'src')
sys.path.insert(0, L0)
sys.path.insert(0, os.path.join(ROOT, 'tools'))

import fsmodel  # noqa: E402
import buildutil as BU  # noqa: E402
import mkplugin  # noqa: E402

# L2-S: the ESP module is a separate compilation unit with mod_* functions: a frame-level stub (host/esp_stubmod.c) behind
# the real channel src/ldr_esp.c (port — host/esp_port.c); the L2-S end-to-end tests use build_int() with the real ESP module.
SOURCES = [os.path.join(L0, 'l0fs.c'), os.path.join(FATFS, 'ff.c'), os.path.join(FATFS, 'ffunicode.c'),
           # the screens (src/ldr_ui.c in host/ui_unit.c) with the style kit; its include paths are in buildutil.cflags()
           os.path.join(HERE, 'ui_unit.c'), *sorted(glob.glob(os.path.join(BU.KIT, 'src', '*.c')) + glob.glob(os.path.join(BU.KIT, 'fonts', '*.c'))),
           os.path.join(HERE, 'esp_stubmod.c')]                    # stays last: the models with the real ESP module drop it
DEPENDS = SOURCES + [os.path.join(HERE, 'files.c'), os.path.join(HERE, 'esp_port.c')] + [os.path.join(SRC, f) for f in
                                                      ('ldr.h', 'ldr_files.c', 'ldr_upd.c', 'proto.h', 'ldr_ask.c',
                                                       'ldr_espq.c', 'ldr_esp.h', 'ldr_esp.c', 'ldr_appdel.c',
                                                       'ldr_q.c')]
# Each working copy has its own build folder (L3: three copies in parallel — a shared folder would put foreign code into tests).
DEFAULT_BUILD = os.environ.get('LDR_BUILD') or os.path.expanduser(
    '~/dpos-data/scratch/mcpscope/ldr-build-' + __import__('hashlib').sha1(ROOT.encode()).hexdigest()[:10])


def _hdrs():
    """All headers and included files of src/ and host/ (files.c includes them in a chain) — into the build tag."""
    out = glob.glob(os.path.join(BU.KIT, '*', '*.h'))
    for d in (SRC, HERE):
        out += [os.path.join(d, f) for f in os.listdir(d) if f.endswith(('.c', '.h'))]
    return out


def default_build():
    """Model build folder: LDR_BUILD (tests set it inside --basetemp, rework 1 of L2-S, review N-6), otherwise — the working copy's own."""
    return os.environ.get('LDR_BUILD') or DEFAULT_BUILD

C_FILE_LIST, C_FILE_READ, C_FILE_WRITE, C_FILE_DELETE, C_MKDIR, C_FILE_CRC, C_FILE_RENAME = range(0x0500, 0x0507)
PO_WRITE, PO_MKDIR, PO_DELETE, PO_RMTREE = 1, 2, 3, 4          # ldr_files.c path_ok (L3)
CH_USB, CH_WIFI = 0, 1
C_APP_LIST, C_APP_START, C_REBOOT, C_USB_MODE, C_BATTERY = 0x0510, 0x0511, 0x0512, 0x0513, 0x0514
C_GET_INFO, C_GET_STATUS, C_MEM_READ = 0x0002, 0x0003, 0x0F10
C_LOADER_UPDATE, C_LOADER_UPDATE_STAT = 0x0520, 0x0521
C_APP_DELETE, C_APP_DELETE_STAT, C_ESP_FW_APPLY = 0x0522, 0x0523, 0x0535      # L2 (loader spec, guarded commands)
OK, E_BAD_ARG, E_BUSY, E_STATE, E_RANGE, E_UNKNOWN_CMD = 0, 4, 7, 8, 13, 3
E_BAD_LEN, E_UNSUPPORTED, E_INTERNAL = 2, 5, 255
UPD_NONE, UPD_WAIT, UPD_DECLINED, UPD_TIMEOUT, UPD_REPLACING, UPD_DONE, UPD_FAIL_COPY, UPD_FAIL_COND = range(8)
UR = dict(OK=0, NOT_MENU=1, BUSY=2, COOLDOWN=3, BATT_LOW=4, BATT_UNKNOWN=5, NO_FILE=6, BAD_FILE=7, IO=8, NO_SPACE=9)
UF_FILE_OLD, UF_FILE_NEW, UF_TMP_OK, UF_TMP_LEFT, UF_OLD_KNOWN = 1, 2, 4, 8, 16
LDR_FILE, LDR_NEW = '/DPOSMCP.BIN', '/DPOSMCP.BIN.new'
# the keys of the shown question (host/files.c HK_OK, HK_NO: their centre on the real layout; 3.0.0: the safe key is the left one)
OK_XY = (0xFF01, 0)
NO_XY = (0xFF02, 0)
OUTSIDE_XY = (511, 200)
K_CLOSE, K_LEFT, K_RIGHT, K_POWER_OFF = 8, 9, 10, 11               # src/ldr_ui.h LDR_UI_*
DESC_MAGIC, DESC_BASE = 0x31444C44, 0xD1D1D1D1


def build(build_dir=None):
    build_dir = build_dir or default_build()
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl1ldr.so')
    fl = [*BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough', '-Wno-unused-function',
          '-I', HERE, '-I', SRC, '-I', os.path.join(L0, 'fatfs_conf'), '-I', FATFS]
    return BU.ensure(so, DEPENDS + _hdrs(), fl, lambda out: subprocess.run(['gcc', *fl, *SOURCES, '-o', out], check=True,
                                                                          capture_output=True, text=True))


_lib = None


def lib(build_dir=None):
    build_dir = build_dir or default_build()
    """Own library with the same l0_* functions (type registration — fsmodel.lib) and the l1_* functions."""
    global _lib
    if _lib is None:
        so = build(build_dir)
        saved = fsmodel._lib, fsmodel.build
        try:
            fsmodel._lib = None
            fsmodel.build = lambda build_dir=None: so
            L = fsmodel.lib()
        finally:
            fsmodel._lib, fsmodel.build = saved
        u32, cp = ctypes.c_uint32, ctypes.c_char_p
        L.l1_set_batt.argtypes = [u32]
        L.l1_set_mode.argtypes = [u32]
        L.l1_get_mode.restype = u32
        L.l1_set_now.argtypes = [u32]
        L.l1_set_other_busy.argtypes = [u32]
        L.l1_set_self.argtypes = [u32, cp]
        L.l1_cmd.argtypes = [ctypes.c_uint16, cp, u32, ctypes.POINTER(ctypes.POINTER(ctypes.c_uint8)),
                             ctypes.POINTER(u32), ctypes.POINTER(cp), ctypes.POINTER(u32)]
        L.l1_tick.argtypes = [u32, u32, u32, u32]
        L.l1_hold_ms.argtypes = [u32]
        L.l1_hold_ms.restype = u32
        L.l1_phase.restype = u32
        L.l1_img_check.argtypes = [cp, ctypes.POINTER(u32)]
        L.l1_replace.argtypes = [ctypes.POINTER(u32)]
        L.l1_set_free_limit.argtypes = [u32]
        L.l3_path_ok.argtypes = [ctypes.c_int, cp, u32, ctypes.c_int]
        L.l3_rename_ok.argtypes = [cp, u32, cp, u32, ctypes.c_int]
        L.l3_child_name_ok.argtypes = [cp, u32]
        L.l1_disk_free.argtypes = [ctypes.POINTER(u32)]
        # L2-B: questions (loader update, app delete), CAL/ guard (host/files.c l2b_*, host/esp_stub.c)
        L.l2b_guard.argtypes = [cp, u32, ctypes.c_int]
        L.l2b_cal_rename_ok.argtypes = [cp, u32, cp, u32]
        L.l2b_eq_state.restype = u32
        L.l2b_dq_state.restype = u32
        L.l2b_poll.argtypes = [u32]
        L.l2b_fw_block.argtypes = [u32, cp]
        L.l2b_fw_block.restype = u32
        L.hq_screen.argtypes = [u32, cp, u32]
        L.hq_hit.argtypes = [u32, u32, u32]
        L.hq_hit.restype = u32
        L.hq_key_box.argtypes = [u32, u32, ctypes.POINTER(u32)]
        L.hq_draw.argtypes = [u32]
        L.hq_draw.restype = ctypes.c_void_p
        L.hq_note.argtypes = [u32, cp, cp, u32, u32]
        L.hq_places.restype = u32
        L.hq_raw_tick.argtypes = [u32, u32, u32]
        L.ui_unit_lines.argtypes = [ctypes.c_int, cp]
        L.hq_rescan_count.restype = u32
        L.hq_lowbatt_key.argtypes = [u32]
        L.hq_blocked.argtypes = [u32, u32, u32, u32, cp, cp, u32, u32, cp, u32]
        if hasattr(L, 'l2b_esp_image'):            # ESP module stub host/esp_stubmod.c (in libl2int — the real ESP module)
            L.l2b_esp_image.argtypes = [u32, u32, u32, cp, u32]
            L.l2b_esp_ver_raw.argtypes = [cp]
            L.l2b_esp_run.argtypes = [u32, u32, u32, cp]
            L.l2b_esp_mode.argtypes = [u32, u32, u32, u32]
            L.l2b_esp_log.restype = cp
            L.l2b_esp_counts.argtypes = [ctypes.POINTER(u32)]
        _lib = L
    return _lib


class LdrDisk(fsmodel.Disk):
    def __init__(self, build_dir=None):
        self.L = lib(build_dir)

    # ---- loader inputs
    def reset(self):
        self.L.l1_reset()

    def set_batt(self, level):
        self.L.l1_set_batt(level)

    def set_mode(self, mode):
        self.L.l1_set_mode(mode)

    def mode(self):
        return self.L.l1_get_mode()

    def set_now(self, ms):
        self.L.l1_set_now(ms & 0xffffffff)

    def set_free_limit(self, clusters):
        self.L.l1_set_free_limit(clusters & 0xffffffff)

    def disk_free(self):
        a = (ctypes.c_uint32 * 2)()
        assert self.L.l1_disk_free(a) == 0
        return a[0], a[1]

    def set_other_busy(self, v):
        self.L.l1_set_other_busy(1 if v else 0)

    def set_self(self, version, build):
        self.L.l1_set_self(version, build.encode())

    def ucmd(self, code, payload=b''):
        """A command like the loader's proto_cmd. → (status, data, text, detail)."""
        return self.ucmd_buf(code, payload)[:4]

    def ucmd_buf(self, code, payload=b''):
        """Like ucmd; → (status, data, text, detail, request after the command).
        Rework 3 of L2-S (review R-1): the loader gets ITS OWN mutable copy of the request — on the device the request sits in the parse buffer
        `lin` (proto.c), and the loader wipes it (ESP_NET_SET, per the loader spec). Before, the buffer of the Python bytes object itself went here: the wipe
        corrupted an immutable object, and the single-byte b'\x01' in CPython is shared across the whole process (a singleton), and after ESP_NET_SET with
        the request b'\x01' (test_no_bypass.py::test_m2…, all codes in factory mode) every b'\x01' of the process became b'\x00':
        the "whole folder" flag disappeared from all subsequent APP_DELETE / FILE_DELETE."""
        buf = ctypes.create_string_buffer(bytes(payload), max(len(payload), 1))
        out = ctypes.POINTER(ctypes.c_uint8)()
        n, text, det = ctypes.c_uint32(), ctypes.c_char_p(), ctypes.c_uint32()
        st = self.L.l1_cmd(code, buf, len(payload), ctypes.byref(out), ctypes.byref(n), ctypes.byref(text),
                           ctypes.byref(det))
        return st, ctypes.string_at(out, n.value), (text.value or b'').decode(), det.value, buf.raw[:len(payload)]

    def tick(self, now, down=0, xy=(0, 0)):
        return self.L.l1_tick(now & 0xffffffff, 1 if down else 0, xy[0], xy[1])

    def busy(self):
        return self.L.l1_busy()

    def phase(self):
        return self.L.l1_phase()

    def stat(self):
        st, out, _, _ = self.ucmd(C_LOADER_UPDATE_STAT)
        assert st == OK and len(out) == 72
        return parse_stat(out)

    def img_check(self, path):
        a = (ctypes.c_uint32 * 8)()
        r = self.L.l1_img_check(path.encode(), a)
        return r, dict(zip(('len', 'crc', 'size', 'sum', 'entry', 'has_desc', 'version'), list(a)[:7]))

    def path_ok(self, op, path, ch=0):
        b = path.encode('latin-1') if isinstance(path, str) else path
        return self.L.l3_path_ok(op, b, len(b), ch)

    def rename_ok(self, src, dst, ch=0):
        a, b = (x.encode('latin-1') if isinstance(x, str) else x for x in (src, dst))
        return self.L.l3_rename_ok(a, len(a), b, len(b), ch)

    def child_name_ok(self, name):
        return self.L.l3_child_name_ok(name, len(name))

    def poke(self, offset, data):
        """Corrupt the image in memory (checks on a damaged disk)."""
        ctypes.memmove(self.L.l0_img_ptr() + offset, data, len(data))

    # ---- L2-B
    def guard(self, path, tree=0):
        b = path.encode('latin-1')
        return self.L.l2b_guard(b, len(b), tree)

    def cal_rename_ok(self, src, dst):
        a, b = src.encode('latin-1'), dst.encode('latin-1')
        return self.L.l2b_cal_rename_ok(a, len(a), b, len(b))

    def q_busy(self):
        return self.L.l2b_q_busy()

    def eq_state(self):
        return self.L.l2b_eq_state()

    def dq_state(self):
        return self.L.l2b_dq_state()

    def poll(self, now):
        return self.L.l2b_poll(now & 0xffffffff)

    def fw_block(self, now):
        b = ctypes.create_string_buffer(168)
        n = self.L.l2b_fw_block(now & 0xffffffff, b)
        return b.raw[:n]

    def ui(self, now):
        """What the screen shows (host/files.c hq_screen): dict; numbers as int, a missing key - not on the screen."""
        b = ctypes.create_string_buffer(4096)
        self.L.hq_screen(now & 0xffffffff, b, 4096)
        r = {}
        for ln in b.value.decode('latin-1').splitlines():
            k, _, v = ln.partition('=')
            r[k] = int(v) if k in ('q', 'kind', 'warnkind', 'secs', 'dead', 'hold') else v
        return r

    def hit(self, now, x, y):
        return self.L.hq_hit(now & 0xffffffff, x, y)

    def key_box(self, now, kind):
        """(x0, y0, x1, y1) of a key on the real layout, None - it is not on the screen."""
        o = (ctypes.c_uint32 * 4)()
        return tuple(o) if self.L.hq_key_box(now & 0xffffffff, kind, o) else None

    def esp_reset(self):
        self.L.l2b_esp_reset()

    def esp_image(self, st, length, crc, ver, src):
        self.L.l2b_esp_image(st, length, crc, ver.encode('latin-1'), src)

    def esp_ver_raw(self, ver32):
        self.L.l2b_esp_ver_raw(bytes(ver32).ljust(32, b'\0')[:32])

    def esp_run(self, flags, length, crc, ver):
        self.L.l2b_esp_run(flags, length, crc, ver.encode('latin-1'))

    def esp_mode(self, silent=0, apply_res=5, apply_reason=0, cancel_silent=0):
        self.L.l2b_esp_mode(silent, apply_res, apply_reason, cancel_silent)

    def esp_log(self):
        return self.L.l2b_esp_log().decode()

    def esp_counts(self):
        a = (ctypes.c_uint32 * 6)()
        self.L.l2b_esp_counts(a)
        return dict(zip(('state', 'apply', 'cancel', 'apply_len', 'apply_crc', 'st'), list(a)))

    def replace(self):
        f = ctypes.c_uint32()
        r = self.L.l1_replace(ctypes.byref(f))
        return r, f.value


HO_SRC = [os.path.join(HERE, 'handover.c')] + [os.path.join(SRC, f) for f in ('pe_bus.c', 'pe_bus.h', 'fpga_id.c')]


def handover_lib(handover=True, build_dir=None):
    build_dir = build_dir or default_build()
    """Model of handing the bus over to the stock firmware (host/handover.c). handover=False — without PE_HANDOVER (like the first build)."""
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libho%s.so' % ('' if handover else '-none'))
    fl = [*BU.cflags(), '-O1', '-fPIC', '-shared', '-Wall', '-Wno-unused-function', '-I', SRC, *([] if handover else ['-DHO_NO_HANDOVER'])]
    so = BU.ensure(so, HO_SRC, fl, lambda out: subprocess.run(['gcc', *fl, HO_SRC[0], '-o', out], check=True, capture_output=True, text=True))
    L = ctypes.CDLL(so)
    L.ho_run.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32)]
    return L


def ho_run(L, initial, session):
    o = (ctypes.c_uint32 * 6)()
    L.ho_run(initial, session, o)
    return dict(float_writes=o[0], conflicts=o[1], consistent=o[2], next_write_ok=o[3], others_kept=o[4],
                stock_conflicts=o[5])


def parse_stat(o):
    return dict(state=o[0], left=o[1], channel=o[2], flags=o[3], cond=o[4], phase=o[5], batt=o[6],
                new_len=struct.unpack_from('<I', o, 8)[0], new_crc=struct.unpack_from('<I', o, 12)[0],
                new_has_desc=struct.unpack_from('<I', o, 16)[0], new_version=struct.unpack_from('<I', o, 20)[0],
                new_build=o[24:40].rstrip(b'\0').decode('latin-1'), old_known=struct.unpack_from('<I', o, 40)[0],
                old_len=struct.unpack_from('<I', o, 44)[0], old_crc=struct.unpack_from('<I', o, 48)[0],
                self_version=struct.unpack_from('<I', o, 52)[0], self_build=o[56:72].rstrip(b'\0').decode('latin-1'))


# ------------------------------------------------------------------ images for checks
def desc_bytes(version, build):
    b = build.encode().ljust(16, b'\0')[:16]
    words = [DESC_MAGIC, 40, version] + list(struct.unpack('<4I', b)) + [0, 0]
    return struct.pack('<10I', *words, (DESC_BASE - sum(words)) & 0xffffffff)


def make_image(n_bytes=24000, version=0x02000001, build='mcpscope-ldr1', desc_at=0x288, seed=1, desc=True):
    """Loader image v1 (tools/mkplugin.py pack): body n_bytes, descriptor at desc_at (like loader.ld)."""
    import random
    rnd = random.Random(seed)
    body = bytearray(rnd.getrandbits(8) for _ in range(n_bytes - n_bytes % 4))
    if desc:
        body[desc_at:desc_at + 40] = desc_bytes(version, build)
    return mkplugin.pack(bytes(body), 0)


def crc(data):
    return zlib.crc32(data) & 0xffffffff
