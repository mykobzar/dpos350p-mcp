"""L0-B: model of the device disk on the PC — a ctypes wrapper over l0fs.c (FatFs R0.13c + RAM disk with a journal + patch/plugin/files.c).

One disk per process (the state is in the library). Main calls:
    d = Disk(build_dir)
    d.new(sectors); d.mkfs(); d.mount()           — image with known parameters (f_mkfs as on the device)
    d.load_image(path)                            — real image: read into memory, the file is not changed
    d.journal_start(); ...actions...; d.journal_stop()
    d.goto(k); d.mount()                          — "power-cut snapshot": the image after the first k sector writes
    d.cmd(C_FILE_WRITE, payload)                  — a files.c command, as the loader executes it
FS integrity check (fsck) — FAT12/16 only (FAT16 on the device, dpos350p/docs/26_hardware.md:25).
"""
import ctypes
import os
import struct
import subprocess
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
FATFS = os.path.join(HERE, 'third_party', 'fatfs-r0.13c')
PLUGIN = os.path.join(ROOT, 'patch', 'plugin')
SOURCES = [os.path.join(HERE, 'l0fs.c'), os.path.join(FATFS, 'ff.c'), os.path.join(FATFS, 'ffunicode.c')]
DEPENDS = SOURCES + [os.path.join(HERE, 'fatfs_conf', 'ffconf.h'), os.path.join(FATFS, 'ff.h'),
                     os.path.join(FATFS, 'diskio.h'), os.path.join(PLUGIN, 'files.c'), os.path.join(PLUGIN, 'proto.h')]
DEFAULT_BUILD = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/mcpscope/L0/b-build')

C_FILE_LIST, C_FILE_READ, C_FILE_WRITE, C_FILE_DELETE, C_MKDIR, C_FILE_CRC, C_FILE_RENAME = range(0x0500, 0x0507)
C_REBOOT = 0x0512
FR_OK, FR_NO_FILE = 0, 4
FA_READ = 0x01

_lib = None


def build(build_dir=DEFAULT_BUILD):
    """Build libl0fs.so (gcc) if it does not exist or the sources are newer. -> path."""
    os.makedirs(build_dir, exist_ok=True)
    so = os.path.join(build_dir, 'libl0fs.so')
    if not os.path.exists(so) or os.path.getmtime(so) < max(os.path.getmtime(p) for p in DEPENDS):
        cmd = ['gcc', '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-implicit-fallthrough',
               '-I', os.path.join(HERE, 'fatfs_conf'), '-I', FATFS, '-I', PLUGIN, *SOURCES, '-o', so + '.tmp']
        subprocess.run(cmd, check=True, capture_output=True, text=True)
        os.replace(so + '.tmp', so)
    return so


def lib(build_dir=DEFAULT_BUILD):
    global _lib
    if _lib is None:
        L = ctypes.CDLL(build(build_dir))
        u32, u8p, cp = ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint8), ctypes.c_char_p
        L.l0_img_new.argtypes = [u32]
        L.l0_img_ptr.restype = ctypes.c_void_p
        L.l0_img_sectors.restype = u32
        L.l0_journal_len.restype = u32
        L.l0_journal_sec.restype = u32
        L.l0_journal_sec.argtypes = [u32]
        L.l0_journal_new.restype = ctypes.c_void_p
        L.l0_journal_new.argtypes = [u32]
        L.l0_journal_old.restype = ctypes.c_void_p
        L.l0_journal_old.argtypes = [u32]
        L.l0_goto.argtypes = [u32]
        L.l0_torn.argtypes = [u32, cp]
        L.l0_put_file.argtypes = [cp, cp, u32]
        L.l0_mkdir.argtypes = [cp]
        L.l0_unlink.argtypes = [cp]
        L.l0_get_file.argtypes = [cp, ctypes.c_void_p, u32, ctypes.POINTER(u32), ctypes.POINTER(u32)]
        L.l0_list.argtypes = [cp, ctypes.c_char_p, u32]
        L.l0_s0_open.argtypes = [cp, ctypes.c_int]
        L.l0_s0_read.argtypes = [ctypes.c_void_p, u32, ctypes.POINTER(u32)]
        L.l0_model_write_chunk.argtypes = [cp, u32, ctypes.c_int, cp, u32]
        L.l0_files_cmd.argtypes = [ctypes.c_uint16, cp, u32, ctypes.POINTER(u8p), ctypes.POINTER(u32),
                                   ctypes.POINTER(ctypes.c_char_p)]
        L.l0_copy_checked.argtypes = [cp, cp]
        L.l0_valid_program.argtypes = [cp, ctypes.c_int]
        L.l0_fs_info.argtypes = [ctypes.POINTER(u32)]
        L.l0_scratch_count.restype = u32
        L.l0_scratch_sec.restype = u32
        L.l0_scratch_sec.argtypes = [u32]
        _lib = L
    return _lib


def _b(s):
    return s.encode('latin-1') if isinstance(s, str) else s


class Disk:
    def __init__(self, build_dir=DEFAULT_BUILD):
        self.L = lib(build_dir)

    # ---- image
    def new(self, sectors):
        assert self.L.l0_img_new(sectors) == 0

    def load_image(self, path):
        """Real image: a copy in memory (the file is not opened for writing)."""
        size = os.path.getsize(path)
        assert size % 512 == 0, 'the image is not a multiple of 512'
        self.new(size // 512)
        buf = (ctypes.c_char * size).from_address(self.L.l0_img_ptr())
        with open(path, 'rb') as f:
            f.readinto(buf)

    def sectors(self):
        return self.L.l0_img_sectors()

    def raw(self, sector, count=1):
        return ctypes.string_at(self.L.l0_img_ptr() + sector * 512, count * 512)

    def mkfs(self):
        r = self.L.l0_mkfs()
        assert r == 0, 'f_mkfs: %d' % r

    def mount(self):
        return self.L.l0_mount()

    def info(self):
        a = (ctypes.c_uint32 * 10)()
        self.L.l0_fs_info(a)
        return dict(zip(('fs_type', 'csize', 'n_fats', 'fsize', 'fatbase', 'dirbase', 'database', 'n_fatent', 'volbase',
                         'n_rootdir'), list(a)))

    # ---- journal and snapshots
    def journal_start(self):
        self.L.l0_journal_start()

    def journal_stop(self):
        self.L.l0_journal_stop()

    def journal_len(self):
        return self.L.l0_journal_len()

    def journal_sec(self, i):
        return self.L.l0_journal_sec(i)

    def journal_data(self, i):
        return ctypes.string_at(self.L.l0_journal_new(i), 512), ctypes.string_at(self.L.l0_journal_old(i), 512)

    def goto(self, k):
        assert self.L.l0_goto(k) == 0

    def torn(self, k, data):
        assert len(data) == 512 and self.L.l0_torn(k, data) == 0

    def scratch_begin(self):
        self.L.l0_scratch_begin()

    def scratch_rollback(self):
        self.L.l0_scratch_rollback()

    def scratch_secs(self):
        return [self.L.l0_scratch_sec(i) for i in range(self.L.l0_scratch_count())]

    # ---- files through FatFs
    def put(self, path, data):
        r = self.L.l0_put_file(_b(path), data, len(data))
        assert r == 0, (path, r)

    def mkdir(self, path):
        r = self.L.l0_mkdir(_b(path))
        assert r in (0, 8), (path, r)

    def unlink(self, path):
        return self.L.l0_unlink(_b(path))

    _buf = None

    def get(self, path):
        """-> (FRESULT, data, length from the directory). Reads not more than 16 MB."""
        if Disk._buf is None:
            Disk._buf = ctypes.create_string_buffer(16 << 20)
        n, size = ctypes.c_uint32(), ctypes.c_uint32()
        r = self.L.l0_get_file(_b(path), Disk._buf, len(Disk._buf), ctypes.byref(n), ctypes.byref(size))
        return r, ctypes.string_at(Disk._buf, n.value), size.value

    def listdir(self, path):
        out = ctypes.create_string_buffer(1 << 16)
        n = self.L.l0_list(_b(path), out, len(out))
        if n < 0:
            return None
        return [(x[0] == 'D', x[1:]) for x in out.value.decode('latin-1').split('\n') if x]

    def walk(self, path='/'):
        """{file path: data} of all files (FatFs)."""
        out = {}
        for is_dir, name in self.listdir(path) or []:
            p = path.rstrip('/') + '/' + name
            if is_dir:
                out.update(self.walk(p))
            else:
                out[p] = self.get(p)[1]
        return out

    # ---- loader commands (patch/plugin/files.c as is)
    def cmd(self, code, payload=b''):
        out = ctypes.POINTER(ctypes.c_uint8)()
        n, text = ctypes.c_uint32(), ctypes.c_char_p()
        st = self.L.l0_files_cmd(code, payload, len(payload), ctypes.byref(out), ctypes.byref(n), ctypes.byref(text))
        return st, ctypes.string_at(out, n.value), (text.value or b'').decode()

    def copy_checked(self, src, dst):
        return self.L.l0_copy_checked(_b(src), _b(dst))

    def valid_program(self, path, app=0):
        return self.L.l0_valid_program(_b(path), app)

    def model_write_chunk(self, path, off, fresh, data):
        return self.L.l0_model_write_chunk(_b(path), off, 1 if fresh else 0, data, len(data))

    # ---- stage 0
    def s0_open(self, path, mode):
        return self.L.l0_s0_open(_b(path), mode)

    def s0_read(self, n):
        buf = ctypes.create_string_buffer(max(n, 1))
        br = ctypes.c_uint32()
        r = self.L.l0_s0_read(buf, n, ctypes.byref(br))
        return r, buf.raw[:br.value]

    def s0_close(self):
        return self.L.l0_s0_close()


# ------------------------------------------------------------------ protocol commands (as the PC sends them)
def p_path(p):
    return _b(p) + b'\0'


def file_write_payloads(path, data, max_req):
    """As host/dposlib/client.py file_write: chunk = max_req − 5 − len(path\\0); the first one — with the "new file" flag."""
    pb = p_path(path)
    step = max_req - 5 - len(pb)
    out = [struct.pack('<IB', 0, 1) + pb + data[:step]]
    out += [struct.pack('<IB', o, 0) + pb + data[o:o + step] for o in range(step, len(data), step)]
    return out


# ------------------------------------------------------------------ FS check (FAT12/16)
def fsck(d):
    """FAT16 integrity after a snapshot: FAT copies, chains, lost and shared clusters. -> dict."""
    i = d.info()
    res = dict(fat_mismatch=0, lost=0, crosslinked=0, bad_chain=[], size_mismatch=[], supported=i['fs_type'] in (1, 2))
    if not res['supported']:
        return res
    fat16 = i['fs_type'] == 2
    nfat = i['n_fatent']
    fats = [d.raw(i['fatbase'] + k * i['fsize'], i['fsize']) for k in range(i['n_fats'])]
    if len(fats) == 2:
        res['fat_mismatch'] = sum(1 for a in range(0, len(fats[0]), 512) if fats[0][a:a + 512] != fats[1][a:a + 512])

    def ent(c):
        if fat16:
            return struct.unpack_from('<H', fats[0], 2 * c)[0]
        o = c + c // 2
        v = struct.unpack_from('<H', fats[0], o)[0]
        return v >> 4 if c & 1 else v & 0xfff
    eoc = 0xfff8 if fat16 else 0xff8
    csz = i['csize'] * 512
    used = {}

    def chain(c0, owner):
        c, n, seen = c0, 0, set()
        while True:
            if not 2 <= c < nfat or c in seen:
                res['bad_chain'].append((owner, c))
                return n
            seen.add(c)
            if c in used:
                res['crosslinked'] += 1
            used[c] = owner
            n += 1
            nx = ent(c)
            if nx >= eoc:
                return n
            c = nx

    def entries(raw):
        k = 0
        while k < len(raw):
            e = raw[k:k + 32]
            k += 32
            if e[0] == 0:
                return
            if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 0x08:
                continue
            yield e

    def walk(raw, prefix):
        for e in entries(raw):
            name = e[:11].decode('latin-1')
            if name.startswith('.'):
                continue
            c0 = struct.unpack_from('<H', e, 26)[0]
            size = struct.unpack_from('<I', e, 28)[0]
            owner = prefix + name
            if e[11] & 0x10:
                if c0:
                    n = chain(c0, owner)
                    walk(b''.join(d.raw(i['database'] + (c - 2) * i['csize'], i['csize'])
                                  for c in _clusters(c0, ent, eoc, nfat, n)), owner + '/')
            else:
                n = chain(c0, owner) if c0 else 0
                if n != (size + csz - 1) // csz:
                    res['size_mismatch'].append((owner, size, n))
    walk(d.raw(i['dirbase'], i['n_rootdir'] * 32 // 512), '/')
    if fat16:
        allent = struct.unpack_from('<%dH' % nfat, fats[0])
        res['lost'] = sum(1 for c in range(2, nfat) if allent[c] and c not in used)
    else:
        res['lost'] = sum(1 for c in range(2, nfat) if ent(c) and c not in used)
    return res


def _clusters(c0, ent, eoc, nfat, limit):
    c, out = c0, []
    while 2 <= c < nfat and len(out) < limit:
        out.append(c)
        n = ent(c)
        if n >= eoc:
            break
        c = n
    return out


def sector_role(info, sec):
    """Where a sector write landed: boot area, FAT1, FAT2, root directory, data (cluster N)."""
    if sec < info['fatbase']:
        return 'system'
    k = (sec - info['fatbase']) // info['fsize']
    if k < info['n_fats']:
        return 'FAT%d[%d]' % (k + 1, (sec - info['fatbase']) % info['fsize'])
    if info['fs_type'] in (1, 2) and sec < info['database']:
        return 'root[%d]' % (sec - info['dirbase'])
    return 'cl.%d' % ((sec - info['database']) // info['csize'] + 2)


def crc(data):
    return zlib.crc32(data) & 0xffffffff
