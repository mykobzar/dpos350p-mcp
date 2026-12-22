"""NOR redirection for stock-patch folders (tools/stockpatch.py --nor-map).

A patched build may read its own extra code from SPI NOR regions that your device does not have (NOR is never written by the
stock-patch mechanism). The generator then
  1. copies the target's NOR region (bytes of the target .iso) into one memory block (BLOB0.DAT, block zone),
  2. puts our small read routine (norread.S: copy from that block, the signature of the stock spi_flash_read) into a free
     zero area of the target EXE,
  3. redirects the target's calls of spi_flash_read to it: Thumb bl/blx sites re-encoded as Thumb bl, literal words replaced
     by the routine address | 1.
Everything here is data handling on the PC: no byte of the target is executed; the target's code is only decoded to find
the call sites.

A redirection is only safe for a build whose reads are known, so only builds listed in NOR_BUILDS are accepted (sha256 of the
whole .iso). The list is empty here: add a record for your own build (fields below); the automatic search must then find
exactly the recorded sites. See docs/03-loader/own-patched-build.md.
"""
import hashlib
import struct
import zlib

import numpy as np

EXE_LOAD = 0x40000000
NOR_ISO_DELTA = 0x57000             # NOR address = .iso offset + 0x57000
SPI_FLASH_READ = 0x40043620          # stock spi_flash_read, ARM (fw2.h:117)
NOR_ROUTINES = (0x400434F4, 0x40044810)   # stock SPI NOR driver and every *_save function (65 §2 "unchanged", §14)
EXE_ROW_END = 0x400954A4

# norread.S assembled (arm-none-eabi-as 14.2, -mcpu=cortex-a7 -mthumb): 40 bytes of code, then 3 literal words
# (MAP_LO, MAP_LEN, BLOCK). The tests reassemble norread.S and compare.
NORREAD_CODE = bytes.fromhex('0948091ac8180cd2dff820c0604508d807480918013b02d3c85cd054fae7002070470120704700bf')
NORREAD_LEN = len(NORREAD_CODE) + 12

# Builds with a recorded NOR map: {sha256 of the .iso: record}. Fields of a record:
#   title            free text, shown by the generator
#   nor_map          (NOR address, length) of the region the build reads; it becomes block 0
#   sites            ((address, kind), ...) every call of spi_flash_read in the changed code, kind 'thumb_bl' or 'literal'
#   reads            ((NOR address, length), ...) what those calls read; all inside nor_map
#   reader           4-byte aligned address of a zero, unused area of the target EXE for our read routine
#   reader_room      size of that area, at least NORREAD_LEN
#   runtime_written  ((address, length), ...) areas the build writes in memory while it runs
# Optional checks of the build's own data:
#   crc_literal      EXE address of a word holding the CRC-32 of the NOR map
#   len_literal      EXE address of a word holding the length of the NOR map
#   magic            (NOR address, bytes) a signature expected inside the NOR map
NOR_BUILDS = {}


class RedirectError(Exception):
    pass


def sha(b):
    return hashlib.sha256(b).hexdigest()


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def make_reader(map_lo, map_len, block):
    return NORREAD_CODE + struct.pack('<3I', map_lo, map_len, block)


# ---- decoding of call sites (data only) ----
def _sext(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def thumb_bl_target(hw1, hw2, addr):
    """Thumb-2 BL / BLX (immediate) at addr. -> (target, is_blx) or None."""
    if (hw1 & 0xF800) != 0xF000 or (hw2 & 0xC000) != 0xC000:
        return None
    blx = not (hw2 & 0x1000)
    if blx and hw2 & 1:
        return None
    s = (hw1 >> 10) & 1
    i1 = (~((hw2 >> 13) & 1 ^ s)) & 1
    i2 = (~((hw2 >> 11) & 1 ^ s)) & 1
    imm = _sext(s << 24 | i1 << 23 | i2 << 22 | (hw1 & 0x3FF) << 12 | (hw2 & 0x7FF) << 1, 25)
    pc = addr + 4
    return ((pc & ~3) + imm if blx else pc + imm) & 0xFFFFFFFF, blx


def arm_bl_target(w, addr):
    """ARM BL / BLX (immediate) at addr. -> (target, is_blx) or None."""
    if (w & 0xFE000000) == 0xFA000000:
        return (addr + 8 + (_sext(w & 0xFFFFFF, 24) << 2) + ((w >> 23) & 2)) & 0xFFFFFFFF, True
    if (w & 0x0F000000) == 0x0B000000 and (w >> 28) != 0xF:
        return (addr + 8 + (_sext(w & 0xFFFFFF, 24) << 2)) & 0xFFFFFFFF, False
    return None


def encode_thumb_bl(addr, target):
    """Thumb-2 BL (Thumb to Thumb) at addr to target (halfword aligned, within +-16 MB)."""
    off = target - (addr + 4)
    if target & 1 or not -(1 << 24) <= off < (1 << 24):
        raise RedirectError('call site 0x%08X cannot reach 0x%08X' % (addr, target))
    s = (off >> 24) & 1
    i1, i2 = (off >> 23) & 1, (off >> 22) & 1
    j1, j2 = (~i1 ^ s) & 1, (~i2 ^ s) & 1
    hw1 = 0xF000 | s << 10 | (off >> 12) & 0x3FF
    hw2 = 0xD000 | j1 << 13 | j2 << 11 | (off >> 1) & 0x7FF
    return struct.pack('<HH', hw1, hw2)


def references(exe, lo, hi, only=None):
    """Every reference in exe to [lo, hi): Thumb bl/blx at 2-byte steps, ARM bl/blx at 4-byte steps, 32-bit words at 2-byte
    steps (value or value|1). only: optional boolean array of exe length; a candidate is kept when any of its 4 bytes is
    set. -> sorted list of (addr, kind, value) with kind 'thumb_bl', 'arm_bl', 'literal'."""
    n = len(exe) - 3
    b = np.frombuffer(exe, np.uint8)
    if only is not None:
        keep = only[:n] | only[1:n + 1] | only[2:n + 2] | only[3:n + 3]
    else:
        keep = np.ones(n, bool)
    lo16 = b[:n].astype(np.uint32) | b[1:n + 1].astype(np.uint32) << 8
    hi16 = b[2:n + 2].astype(np.uint32) | b[3:n + 3].astype(np.uint32) << 8
    w = lo16 | hi16 << 16
    out = []
    even = np.zeros(n, bool)
    even[::2] = True
    for o in np.flatnonzero(keep & even & ((w & 0xFFFFFFFE) >= lo) & ((w & 0xFFFFFFFE) < hi)).tolist():
        out.append((EXE_LOAD + o, 'literal', int(w[o])))
    cand = np.flatnonzero(keep & even & ((lo16 & 0xF800) == 0xF000) & ((hi16 & 0xC000) == 0xC000))
    for o in cand.tolist():
        r = thumb_bl_target(int(lo16[o]), int(hi16[o]), EXE_LOAD + o)
        if r and lo <= r[0] < hi:
            out.append((EXE_LOAD + o, 'thumb_bl', r[0]))
    four = np.zeros(n, bool)
    four[::4] = True
    cand = np.flatnonzero(keep & four & (((w & 0xFE000000) == 0xFA000000) | (((w & 0x0F000000) == 0x0B000000) & ((w >> 28) != 0xF))))
    for o in cand.tolist():
        r = arm_bl_target(int(w[o]), EXE_LOAD + o)
        if r and lo <= r[0] < hi:
            out.append((EXE_LOAD + o, 'arm_bl', r[0]))
    return sorted(out)


def find_nor_sites(stock_exe, target_exe):
    """Step 2 of §7.3: references to the NOR routines inside the bytes the target changed against stock.
    -> list of (addr, kind) of spi_flash_read references. Any other NOR routine referenced -> RedirectError."""
    third = np.frombuffer(stock_exe, np.uint8) != np.frombuffer(target_exe, np.uint8)
    sites = []
    for addr, kind, val in references(target_exe, NOR_ROUTINES[0], NOR_ROUTINES[1], third):
        if (val & ~1) != SPI_FLASH_READ:
            raise RedirectError('the target references the NOR routine 0x%08X at 0x%08X (only spi_flash_read can be '
                                'redirected)' % (val, addr))
        sites.append((addr, kind))
    return sites


# ---- the redirection ----
def redirect(target_iso, stock_exe, target_exe, nor_map=None, blob_base=0x43100000, iso_exe_off=0x51020):
    """-> dict(exe=edited target EXE, block=(dst, payload), edits=[(addr, old, new, what)], build=table entry, report=[str]).
    Refuses (RedirectError) unless the target is a supported build and every check holds."""
    s = sha(target_iso)
    if s not in NOR_BUILDS:
        raise RedirectError('NOR redirection is supported only for known builds (%s); this target is sha256 %s' % (
            ', '.join('%s: %s' % (b['title'], k[:16]) for k, b in NOR_BUILDS.items()), s))
    bd = NOR_BUILDS[s]
    m_lo, m_len = nor_map if nor_map else bd['nor_map']
    if (m_lo, m_len) != bd['nor_map']:
        raise RedirectError('--nor-map 0x%X:0x%X differs from the map recorded for this build (0x%X:0x%X)' % (
            m_lo, m_len, bd['nor_map'][0], bd['nor_map'][1]))
    for a, n in bd['reads']:
        if not (m_lo <= a and a + n <= m_lo + m_len):
            raise RedirectError('a NOR read of the build (0x%X+0x%X) lies outside the map' % (a, n))
    io = m_lo - NOR_ISO_DELTA
    if io < 0x1000 or io + m_len > len(target_iso) - 36:
        raise RedirectError('NOR map outside the .iso')
    payload = target_iso[io:io + m_len]
    exe = bytearray(target_exe)

    def word(a):
        return struct.unpack_from('<I', target_exe, a - EXE_LOAD)[0]
    report = []
    # data checks: the build's own sums, lengths and signature over its NOR data (nothing executed)
    note = 'NOR map 0x%X..0x%X (iso 0x%X), CRC-32 %08X' % (m_lo, m_lo + m_len, io, crc32(payload))
    if 'crc_literal' in bd:
        if crc32(payload) != word(bd['crc_literal']):
            raise RedirectError('CRC-32 of the NOR map %08X differs from the build literal at 0x%08X' % (
                crc32(payload), bd['crc_literal']))
        note += ' = build literal'
    if 'len_literal' in bd and word(bd['len_literal']) != m_len:
        raise RedirectError('length literal at 0x%08X differs from the map length' % bd['len_literal'])
    if 'magic' in bd:
        at, sig = bd['magic']
        d = at - m_lo
        if d < 0 or payload[d:d + len(sig)] != sig:
            raise RedirectError('no %r signature at NOR 0x%X' % (sig, at))
        note += ', signature at NOR 0x%X' % at
    report.append(note)
    # sites: found automatically, must equal the recorded ones
    sites = find_nor_sites(stock_exe, target_exe)
    if not sites:
        raise RedirectError('no NOR read site found')
    if tuple(sites) != bd['sites']:
        raise RedirectError('NOR read sites found %s differ from the recorded %s' % (
            ['0x%08X %s' % x for x in sites], ['0x%08X %s' % x for x in bd['sites']]))
    # reader place
    r = bd['reader']
    room = bd['reader_room']
    if r & 3 or NORREAD_LEN > room or r + room > EXE_ROW_END:
        raise RedirectError('reader place 0x%08X unusable' % r)
    o = r - EXE_LOAD
    if any(target_exe[o:o + room]) or any(stock_exe[o:o + room]):
        raise RedirectError('reader place 0x%08X..+%d is not zero in the target and in stock' % (r, room))
    for a, n in bd['runtime_written']:
        if a < r + room and r < a + n:
            raise RedirectError('reader place overlaps bytes the build writes at run time')
    refs = references(target_exe, r, r + room)
    if refs:
        raise RedirectError('the target references the reader place: %s' % ['0x%08X' % x[0] for x in refs])
    edits = []
    rd = make_reader(m_lo, m_len, blob_base)
    edits.append((r, bytes(target_exe[o:o + len(rd)]), rd, 'our NOR read routine (norread.S)'))
    for a, kind in sites:
        q = a - EXE_LOAD
        old = bytes(target_exe[q:q + 4])
        if kind == 'thumb_bl':
            new = encode_thumb_bl(a, r)
        elif kind == 'literal':
            new = struct.pack('<I', r | 1)
        else:
            raise RedirectError('call site 0x%08X (%s) cannot be re-encoded' % (a, kind))
        edits.append((a, old, new, 'spi_flash_read %s -> our routine' % kind))
    for a, old, new, _ in edits:
        exe[a - EXE_LOAD:a - EXE_LOAD + len(new)] = new
    # the edited sites must now reach the reader and nothing else changed
    for a, kind in sites:
        q = a - EXE_LOAD
        if kind == 'thumb_bl':
            hw1, hw2 = struct.unpack_from('<HH', exe, q)
            assert thumb_bl_target(hw1, hw2, a) == (r, False)
        else:
            assert struct.unpack_from('<I', exe, q)[0] == r | 1
    return dict(exe=bytes(exe), block=(blob_base, payload), edits=edits, build=bd, report=report)


def diff_runs(a, b):
    """[(offset, length)] of bytes that differ (no merging)."""
    x = np.flatnonzero(np.frombuffer(a, np.uint8) != np.frombuffer(b, np.uint8)).tolist()
    out = []
    for p in x:
        if out and out[-1][0] + out[-1][1] == p:
            out[-1][1] += 1
        else:
            out.append([p, 1])
    return [tuple(r) for r in out]
