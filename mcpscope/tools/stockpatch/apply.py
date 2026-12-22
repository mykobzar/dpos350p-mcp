"""Stock-patch folders (the stock-patch design §3-§5): file formats and the reference model of the loader checks.

One module, used by tools/stockpatch.py (build / verify / info) and by the tests as the model of the loader code
(mcpscope/loader/src/ldr_stockpatch.c). Everything here is pure data handling: no device access, nothing is executed.

  PATCH.DAT  rows "address, old bytes, new bytes" (§3.2), magic "DSP1"
  BLOBn.DAT  memory blocks (§3.3), magic "DSB1"
  APP.INF    kind=stock-patch keys (§3.1)

The checks are written in the same order as the loader runs them (§5.1 scan, §5.2 A8-A12 start); every refusal raises SpError
with the code the loader uses (AL_* of ldr_apps.h) and the same text.
"""
import struct
import zlib


# Characters the stock text fonts can draw (the menu design §4: the same 77 glyphs in every text font): letters,
# digits, space and ! % ( ) * + , - . / : = ? _ . Any other character is a 14-dot hole on the screen (loader 2.6.0 replaces it while
# drawing: ; -> ,  [ -> (  ] -> )  others -> ?). Tools that build folders refuse it in name, text and version.
SCREEN_CHARS = frozenset('ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 !%()*+,-./:=?_')


def screen_text_errors(**fields):
    """-> list of "key: characters" for values with characters the device fonts cannot draw."""
    return ['%s: %s' % (k, ' '.join(repr(c) for c in sorted(set(v) - SCREEN_CHARS)))
            for k, v in fields.items() if v is not None and set(v) - SCREEN_CHARS]

# ---- constants (same values as mcpscope/loader/src/ldr_apps.h, checked by tests) ----
PATCH_MAGIC = 0x31505344            # "DSP1"
BLOB_MAGIC = 0x31425344             # "DSB1"
FMT_VERSION = 1
PATCH_HDR = 40
PATCH_MAX = 262144
ROWS_MAX = 4096
ROW_LEN_MAX = 4096
BLOB_HDR = 32
BLOB_MAX = 0x00600000
BLOBS_MAX = 4

EXE_LOAD = 0x40000000
EXE_LEN = 0x957E0                   # bytes BT0 copies from NOR 0xA8020 (dpos350p/docs/14_boot_chain.md:27-29)
EXE_ROW_END = 0x400954A4            # the tail 0x400954A4..0x400957DF is zeroed by the stock start (§2.2)
NOR_EXE_HDR = 0xA8000
NOR_EXE = 0xA8020
NOR_ISO_DELTA = 0x57000             # NOR address = .iso offset + 0x57000 (NOR 0x58000 = iso 0x1000)
ISO_EXE_HDR = 0x51000
ISO_EXE = 0x51020

ZONE_LO = 0x430F0000                # block zone (§4.1)
ZONE_HI = 0x43800000
STAGE_BASE = 0x43800000             # staging (§4.1)
STAGE_PATCH = 0x43900000
STAGE_BLOBS = 0x43940000
STAGE_END = 0x43FF0000              # crash record 0x43FF0000 is left alone
RR_CODE = 0x43FF8000                # restart routine
RR_MOVES = 0x43FF9000
RR_STACK = 0x43FFC000
TABLE = 0x43FFC000

AL_OK, AL_NOT_WHOLE, AL_FW, AL_NO_KIND, AL_BATT, AL_LOCK_PENDING, AL_KEY_HELD = 0, 2, 3, 4, 6, 12, 13
AL_SP_FPGA, AL_SP_ISO, AL_SP_STATE, AL_SP_NOR, AL_SP_BASE, AL_SP_ROW, AL_SP_RESULT = 14, 15, 16, 17, 18, 19, 20
SP_BATT_MIN = 2                     # 20 % (safety rule: no start below 20 %)


class SpError(Exception):
    def __init__(self, code, text):
        super().__init__(text)
        self.code = code
        self.text = text


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


# ---- PATCH.DAT ----
def pack_patch(rows, base_crc, result_crc, n_blobs):
    """rows: list of (addr, old, new, in_block). -> bytes of PATCH.DAT."""
    body = bytearray()
    for addr, old, new, blk in rows:
        assert len(old) == len(new)
        r = struct.pack('<IHH', addr, len(old), 1 if blk else 0) + bytes(old) + bytes(new)
        body += r + bytes(-len(r) % 4)
    total = PATCH_HDR + len(body) + 4
    hdr = struct.pack('<10I', PATCH_MAGIC, FMT_VERSION, total, len(rows), EXE_LOAD, EXE_LEN, base_crc, result_crc,
                      n_blobs, 0)
    data = hdr + bytes(body)
    return data + struct.pack('<I', crc32(data))


def parse_patch(data, blobs=()):
    """PATCH.DAT checks of §3.2 (scan time, §5.1). blobs: list of (dst, len) of the declared blocks.
    -> dict(hdr fields, rows=[(addr, old, new, in_block)]). Refusal: SpError(AL_NOT_WHOLE, reason)."""
    def bad(t):
        raise SpError(AL_NOT_WHOLE, 'PATCH.BIN: ' + t)
    n = len(data)
    if n < PATCH_HDR + 4 or n > PATCH_MAX or n % 4:
        bad('bad length')
    h = struct.unpack_from('<10I', data, 0)
    if h[0] != PATCH_MAGIC or h[1] != FMT_VERSION:
        bad('bad magic or version')
    if h[2] != n:
        bad('length field differs')
    if struct.unpack_from('<I', data, n - 4)[0] != crc32(data[:n - 4]):
        bad('own CRC differs')
    if not 1 <= h[3] <= ROWS_MAX or h[4] != EXE_LOAD or h[5] != EXE_LEN or h[9] != 0:
        bad('bad header field')
    if h[8] != len(blobs):
        bad('block count differs from APP.INF')
    rows, pos, prev_end = [], PATCH_HDR, 0
    for i in range(h[3]):
        if pos + 8 > n - 4:
            bad('rows run past the end')
        addr, ln, fl = struct.unpack_from('<IHH', data, pos)
        if not 1 <= ln <= ROW_LEN_MAX or fl & ~1:
            bad('bad row %d' % i)
        end = pos + 8 + 2 * ln
        if end > n - 4:
            bad('rows run past the end')
        if addr < prev_end or addr + ln > 0xFFFFFFFF:
            bad('rows not sorted or overlap')
        if fl & 1:
            if not any(d <= addr and addr + ln <= d + l for d, l in blobs):
                bad('block row %d outside its block' % i)
        elif not (EXE_LOAD <= addr and addr + ln <= EXE_ROW_END):
            bad('row %d outside the program' % i)
        rows.append((addr, data[pos + 8:pos + 8 + ln], data[pos + 8 + ln:end], bool(fl & 1)))
        prev_end = addr + ln
        pos = end + (-end % 4)
    if pos != n - 4:
        bad('bytes after the rows')
    return dict(rows=rows, base_len=h[5], base_crc=h[6], result_crc=h[7], n_blobs=h[8])


# ---- BLOBn.DAT ----
def pack_blob(dst, payload):
    h = struct.pack('<7I', BLOB_MAGIC, FMT_VERSION, dst, len(payload), crc32(payload), 0, 0)
    return h + struct.pack('<I', crc32(h)) + bytes(payload)


def parse_blob_hdr(hdr, file_len):
    """§3.3 checks on the 32-byte header and the file length. -> (dst, len, payload_crc)."""
    def bad(t):
        raise SpError(AL_NOT_WHOLE, 'block: ' + t)
    if len(hdr) < BLOB_HDR:
        bad('file too short')
    h = struct.unpack_from('<8I', hdr, 0)
    if h[0] != BLOB_MAGIC or h[1] != FMT_VERSION:
        bad('bad magic or version')
    if h[7] != crc32(hdr[:28]):
        bad('header CRC differs')
    if h[5] or h[6] or not 1 <= h[3] <= BLOB_MAX or h[2] & 3:
        bad('bad header field')
    if file_len != BLOB_HDR + h[3]:
        bad('file length differs')
    if h[2] < ZONE_LO or h[2] + h[3] > ZONE_HI:
        bad('outside the block zone')
    return h[2], h[3], h[4]


def check_blobs(blobs):
    """blobs: list of (dst, len). No overlap; staging room."""
    s = sorted(blobs)
    for (a, la), (b, _) in zip(s, s[1:]):
        if a + la > b:
            raise SpError(AL_NOT_WHOLE, 'block: blocks overlap')
    room = 0
    for _, ln in blobs:
        room += (ln + 3) & ~3
    if STAGE_BLOBS + room > STAGE_END:
        raise SpError(AL_NOT_WHOLE, 'block: blocks too large for staging')


# ---- APP.INF ----
FORBIDDEN = ('firmware', 'design_default', 'cal', 'tmp')


def make_inf(name, text, version, base_len, base_crc, files, icon=None, blobs=(), extra=()):
    """files: dict name -> bytes (PATCH.DAT, blobs, icon, extra). extra: names of plain data files of the folder that the started
    program reads itself (e.g. *.chip of the MCP10 variant); they only get a sum. line, so the installer checks and installs them.
    -> APP.INF text (LF line ends)."""
    lines = ['format=1', 'kind=stock-patch', 'name=' + name, 'text=' + text, 'version=' + version]
    if icon:
        lines.append('icon=' + icon)
    lines.append('base=%d,%08X' % (base_len, base_crc))
    lines.append('patch=PATCH.DAT')
    for i, b in enumerate(blobs):
        lines.append('blob.%d=%s' % (i, b))
    for f in ['PATCH.DAT'] + list(blobs) + ([icon] if icon else []) + list(extra):
        lines.append('sum.%s=%d,%08X' % (f, len(files[f]), crc32(files[f])))
    return '\n'.join(lines) + '\n'


def parse_inf(text):
    """Keys of a kind=stock-patch APP.INF (§3.1) — the subset the loader reads. -> dict."""
    kv = {}
    for ln in text.split('\n'):
        ln = ln.rstrip('\r')
        if not ln or ln.startswith('#'):
            continue
        k, _, v = ln.partition('=')
        if k in kv:
            raise SpError(AL_NOT_WHOLE, 'APP.INF: key given twice: ' + k)
        kv[k] = v
    if kv.get('kind') != 'stock-patch':
        raise SpError(AL_NOT_WHOLE, 'APP.INF: not kind=stock-patch')
    for k in kv:
        if k in FORBIDDEN or k.startswith('design.'):
            raise SpError(AL_NOT_WHOLE, 'APP.INF: key not allowed for stock-patch')
    for k in ('format', 'name', 'text', 'version', 'base', 'patch', 'sum.' + kv.get('patch', '')):
        if k not in kv:
            raise SpError(AL_NOT_WHOLE, 'APP.INF: missing key ' + k)

    def sumv(v):
        a, _, b = v.partition(',')
        if not a.isdigit() or len(b) != 8:
            raise SpError(AL_NOT_WHOLE, 'APP.INF: bad value')
        return int(a), int(b, 16)
    blobs = []
    while 'blob.%d' % len(blobs) in kv:
        blobs.append(kv['blob.%d' % len(blobs)])
    if any(k.startswith('blob.') for k in kv if k not in ['blob.%d' % i for i in range(len(blobs))]) or len(blobs) > BLOBS_MAX:
        raise SpError(AL_NOT_WHOLE, 'APP.INF: bad blob.N keys')
    sums = {k[4:]: sumv(v) for k, v in kv.items() if k.startswith('sum.')}
    return dict(kv=kv, base=sumv(kv['base']), patch=kv['patch'], blobs=blobs, icon=kv.get('icon'), sums=sums)


# ---- folder scan (§5.1) and start (§5.2 A8-A12) ----
def scan(files):
    """files: dict name -> bytes of the folder. -> dict(inf, patch, blobs=[(dst, payload)]). SpError on damage."""
    inf = parse_inf(files['APP.INF'].decode('ascii'))
    for f in [inf['patch']] + inf['blobs']:
        if f not in files:
            raise SpError(AL_NOT_WHOLE, 'file missing: ' + f)
        ln, c = inf['sums'][f]
        if len(files[f]) != ln or crc32(files[f]) != c:
            raise SpError(AL_NOT_WHOLE, 'checksum does not match: ' + f)
    blobs = []
    for f in inf['blobs']:
        d = files[f]
        dst, ln, pc = parse_blob_hdr(d[:BLOB_HDR], len(d))
        if crc32(d[BLOB_HDR:]) != pc:
            raise SpError(AL_NOT_WHOLE, 'block: payload CRC differs')
        blobs.append((dst, d[BLOB_HDR:]))
    check_blobs([(a, len(p)) for a, p in blobs])
    p = parse_patch(files[inf['patch']], [(a, len(b)) for a, b in blobs])
    if p['base_crc'] != inf['base'][1] or p['base_len'] != inf['base'][0]:
        raise SpError(AL_NOT_WHOLE, 'PATCH.BIN: base differs from APP.INF')
    return dict(inf=inf, patch=p, blobs=blobs)


def nor_exe_header(nor_hdr, base_len):
    """A8: 32 bytes at NOR 0xA8000."""
    if nor_hdr[4:12] != b'eGON.EXE' or struct.unpack_from('<I', nor_hdr, 16)[0] - 0x20 != base_len:
        raise SpError(AL_SP_NOR, 'NOR program header differs')


def apply_rows(sc, base_exe):
    """A9-A12 on a clean base EXE (bytes). -> (result EXE bytes, {dst: block bytes}). SpError on refusal."""
    p = sc['patch']
    if len(base_exe) != p['base_len'] or crc32(base_exe) != sc['inf']['base'][1] or crc32(base_exe) != p['base_crc']:
        raise SpError(AL_SP_BASE, 'installed program is not the base this variant was built for')
    exe = bytearray(base_exe)
    blk = {d: bytearray(b) for d, b in sc['blobs']}

    def where(addr, ln, in_blk):
        if not in_blk:
            return exe, addr - EXE_LOAD
        for d, b in blk.items():
            if d <= addr and addr + ln <= d + len(b):
                return b, addr - d
        raise AssertionError
    for i, (addr, old, new, ib) in enumerate(p['rows']):          # pass 1: no writes
        buf, o = where(addr, len(old), ib)
        if bytes(buf[o:o + len(old)]) != old:
            raise SpError(AL_SP_ROW, 'row %d at 0x%08X: old bytes differ' % (i, addr))
    for addr, old, new, ib in p['rows']:                           # pass 2
        buf, o = where(addr, len(old), ib)
        buf[o:o + len(new)] = new
    if crc32(exe) != p['result_crc']:
        raise SpError(AL_SP_RESULT, 'result sum differs')
    return bytes(exe), {d: bytes(b) for d, b in blk.items()}


def move_list(blobs):
    """A16: (src, dst, len) in staging order — EXE first, then blocks as staged."""
    mv = [(STAGE_BASE, EXE_LOAD, EXE_LEN)]
    at = STAGE_BLOBS
    for d, b in blobs:
        mv.append((at, d, len(b)))
        at += (len(b) + 3) & ~3
    return mv


# ---- .iso helpers ----
def iso_exe(iso):
    return iso[ISO_EXE:ISO_EXE + EXE_LEN]


def iso_nor(iso, nor_addr, n):
    o = nor_addr - NOR_ISO_DELTA
    return iso[o:o + n]


def section_entry(mb):
    """BT0 table entry (bt0.bin 0x6184..0x619C; §2.1): flags 3 for 0x000 and 0x400..0x43F, else 0."""
    flags = 3 if mb == 0 or 0x400 <= mb < 0x440 else 0
    return (flags & 3) << 2 | mb << 20 | 0xC12


def bt0_table():
    return b''.join(struct.pack('<I', section_entry(i)) for i in range(4096))
