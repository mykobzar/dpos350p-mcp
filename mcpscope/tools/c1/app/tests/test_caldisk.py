"""F1.4-Z: writing the calibration file on the model (2026-12-03: FatFs R0.16 + own SDC0 driver; Ch-015 — pins).

What is built (gcc, PC): the real core/sdmmc.c, caldisk.c, rxcal_dev.c, rxcal_calc.c and FatFs from ff/ — unmodified, registers
via the controller and card model tests/caldisk/sdemu.c (-DSDMMC_HOST). The disk is a FAT16 image as on the device: 245,760
sectors, 16 KB cluster, one FAT, MBR (built by other code — the L0 model, FatFs R0.13c, mcpscope/tools/l0/fsmodel.py), with the
loader, app and calibration files. After the action the image is read by the L0 model: FAT check (fsck: chains, shared and
lost clusters, lengths) and comparison of all files. If the PC has a real image of the device disk (L0-V), the same is done on
its copy.

Checks: write, read back, CRC; replacement (old file → new, no .new); two card kinds (SDSC, SDHC), pins after the stock
firmware and from reset values; refusal for a foreign path and a foreign action (the disk is not accessed); write failure of
each sector in turn — other files intact, .new removed, the calibration file is the old one, the new one or a corrupted one
(visible by CRC); charge < 40 % — not a single command to the card; only the needed FatFs functions in the image (from the ARM
build, if present)."""
import ctypes as C
import os
import shutil
import struct
import subprocess
import sys
import zlib

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
ROOT = os.path.abspath(os.path.join(APP, '..', '..', '..', '..'))
sys.path.insert(0, ROOT)
from mcpscope.tools.l0 import fsmodel as FS  # noqa: E402

CORE = os.path.join(APP, 'core')
FF = os.path.join(APP, 'ff')
EMU = os.path.join(HERE, 'caldisk')
REAL_IMG = next((p for p in (os.path.join(r, 'patch', 'build', 'rollback', '20261121-L0-disk', 'disk.img')
                              for r in (ROOT, os.path.expanduser('~/fnirsi'))) if os.path.exists(p)), '')
NSEC = 245760
SID = (0x12345678, 0x9ABCDEF0, 0x0F1E2D3C, 0x4B5A6978)
BUILD = 0xA5C31234                    # 32-bit build number from the loader block; admitted FPGA design — 0x1234
DIR = 'C1TEST'
NAME = 'CAL/%s_%08X.cal' % (''.join('%08X' % w for w in SID), BUILD)
MAIN = '/apps/%s/%s' % (DIR, NAME)
NEW = MAIN + '.new'
RXW = dict(NONE=0, OK=1, NO_STORE=2, BATT=3, NO_SID=4, OLD_BAD=5, TOO_BIG=6, NEW=7, READBACK=8, REPLACE=9)
CD = dict(OK=0, PATH=-1, REFUSED=-2, DISK=-3, FS=-4, IO=-5, CHECK=-6, SIZE=-7)
CDA = dict(WRITE_NEW=1, READ_NEW=2, REPLACE=3, REMOVE_NEW=4)
CDO = dict(OPEN_READ=1, OPEN_CREATE=2, UNLINK=3)
ALLOWED_CMDS = {0, 8, 55, 0x100 | 41, 2, 3, 9, 7, 16, 13, 17, 24}


@pytest.fixture(scope='module')
def lib(tmp_path_factory):
    d = tmp_path_factory.mktemp('caldisk')
    for f in ('sdmmc.c', 'sdmmc.h', 'caldisk.c', 'caldisk.h', 'ffconf.h', 'rxcal.h', 'rxcal_calc.c', 'rxcal_dev.c', 'bootinfo.h',
              'bootinfo_abi.h', 'fpga_cmds.h', 'proto.h'):
        shutil.copy(os.path.join(CORE, f), d)
    for f in ('ff.c', 'ff.h', 'diskio.h', 'ffunicode.c'):
        shutil.copy(os.path.join(FF, f), d)
    for f in ('hw.h', 'sdemu.c'):
        shutil.copy(os.path.join(EMU, f), d)
    so = str(d / 'caldisk.so')
    subprocess.run(['gcc', '-std=gnu11', '-O1', '-g', '-fPIC', '-shared', '-DSDMMC_HOST', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(d)] + [str(d / f) for f in ('sdemu.c', 'sdmmc.c', 'caldisk.c', 'rxcal_calc.c', 'rxcal_dev.c',
                                                            'ff.c', 'ffunicode.c')] + ['-o', so], check=True)
    L = C.CDLL(so)
    L.emu_cmd_log.restype = C.c_uint32
    L.emu_wr_log.restype = C.c_uint32
    L.emu_fail_write.argtypes = [C.c_long]
    L.rxcal_store_get.restype = C.c_void_p
    L.rxcal_store_run.restype = C.c_uint32
    L.rxcal_store_run.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p, C.c_uint32, C.c_uint32, C.c_void_p, C.c_uint32]
    L.rxcal_file_check.restype = C.c_uint32
    L.caldisk_why.restype = C.c_char_p
    L.caldisk_refusals.restype = C.c_uint32
    return L


def cal_bytes(lib, rate_dly):
    """Real calibration file (rxcal_file_build): 8 sections by clock {rate_hz: positions}."""
    secs = b''.join(struct.pack('<I8sBBBB8s', r, bytes(d), 0x0F, 0, 3, 1, bytes([40] * 8)) for r, d in rate_dly.items())
    out = C.create_string_buffer(65536)
    n = C.c_uint32()
    sid = (C.c_uint32 * 4)(*SID)
    assert lib.rxcal_file_build(None, 0, sid, BUILD, secs, len(rate_dly), out, 65536, C.byref(n)) == 0
    return out.raw[:n.value]


OTHER = {}


@pytest.fixture(scope='module')
def l0dir(tmp_path_factory):
    return str(tmp_path_factory.mktemp('l0build'))


@pytest.fixture(scope='module')
def base(tmp_path_factory, lib, l0dir):
    """Image as on the device (L0 model): loader, apps, FPGA designs, calibrations, the old C1TEST calibration file."""
    d = FS.Disk(l0dir)
    d.new(NSEC)
    d.mkfs()
    assert d.mount() == 0
    old = cal_bytes(lib, {850000000: [9] * 8})
    files = {'/DPOSMCP.BIN': os.urandom(120000), '/apps/C1TEST/APP.INF': b'name=x\n' * 20,
             '/apps/C1TEST/APP.BIN': os.urandom(230000), '/apps/C1TEST/FPGA/0000F101.FPG': os.urandom(70000),
             '/apps/FAST/APP.BIN': os.urandom(50000), '/apps/FAST/CAL/%s_DEVICE.cal' % NAME[4:36]: os.urandom(300),
             '/apps/C1TEST/CAL/%s_DEVICE.cal' % NAME[4:36]: os.urandom(500), '/cal/old.cal': os.urandom(800),
             MAIN: old}
    for p in ('/apps', '/apps/C1TEST', '/apps/C1TEST/FPGA', '/apps/C1TEST/CAL', '/apps/FAST', '/apps/FAST/CAL', '/cal'):
        d.mkdir(p)
    for p, b in files.items():
        d.put(p, b)
    path = str(tmp_path_factory.mktemp('img') / 'base.img')
    with open(path, 'wb') as f:
        f.write(d.raw(0, NSEC))
    return dict(path=path, files=files, old=old, info=d.info())


def setup(lib, img, typ=0, stock_pins=1, batt=7, sid=SID, dirname=DIR, uc=BUILD):
    lib.emu_reset(typ, stock_pins)
    assert lib.emu_load(img.encode()) == 0
    lib.emu_bootinfo(1, (C.c_uint32 * 4)(*sid) if sid else None, dirname.encode() if dirname else None, uc, batt)


def stats(lib):
    o = (C.c_uint32 * 16)()
    lib.emu_stats(o)
    keys = ('wr', 'rd', 'cmd', 'viol', 'bad_cmd', 'pio_other', 'pf_cfg', 'pf_pull', 'gate', 'rst', 'clk', 'state', 'nlog', 'nwlog',
            'bus_width', 'ckcr')
    return dict(zip(keys, list(o)))


def store(lib, data, name=NAME, pct=70):
    tmp = C.create_string_buffer(65536)
    st = lib.rxcal_store_get()
    return lib.rxcal_store_run(st, name.encode(), data, len(data), pct, tmp, 65536)


def after(lib, tmp_path, l0dir):
    """Image after the action → L0 model: fsck and all files."""
    p = str(tmp_path / 'after.img')
    assert lib.emu_save(p.encode()) == 0
    d = FS.Disk(l0dir)
    d.load_image(p)
    assert d.mount() == 0
    return FS.fsck(d), d.walk('/'), d


def check_clean(lib, fsck, files, base, expect_main):
    s = stats(lib)
    assert s['viol'] == 0 and s['bad_cmd'] == 0 and s['pio_other'] == 0, s
    assert {lib.emu_cmd_log(i) for i in range(s['nlog'])} <= ALLOWED_CMDS
    assert not fsck['bad_chain'] and not fsck['crosslinked'] and not fsck['size_mismatch'] and fsck['lost'] == 0, fsck
    for p, b in base['files'].items():
        if p != MAIN:
            assert files.get(p) == b, p
    assert NEW not in files
    if expect_main is not None:
        assert files.get(MAIN) == expect_main
    fat = base['info']['fatbase']
    assert all(lib.emu_wr_log(i) >= fat for i in range(s['nwlog']))      # below the FAT (MBR, boot sector) — not a single write


# ------------------------------------------------------------------ write, read, replace
@pytest.mark.parametrize('typ, pins', [(0, 1), (1, 1), (0, 0)], ids=['SDSC', 'SDHC', 'pins-reset'])
def test_store_ok(lib, base, tmp_path, l0dir, typ, pins):
    """RXCAL write via the real rxcal_dev.c → caldisk → FatFs → sdmmc: .new, read back and CRC, replacement, .new removed."""
    setup(lib, base['path'], typ, pins)
    new = cal_bytes(lib, {850000000: [5] * 8, 950000000: [6] * 8, 1000000000: [7] * 8})
    assert store(lib, new) == RXW['OK'], lib.caldisk_why()
    s = stats(lib)
    assert s['pf_cfg'] & 0xFFFFFF == 0x222222 and s['pf_cfg'] >> 24 == 0x07          # PF0…PF5 = SDC0, PF6 untouched
    assert s['pf_pull'] & 0xFFF == 0x555 and s['bus_width'] == 0
    assert s['clk'] == 0x80000000 | 2 << 16 | 14                                       # 400 kHz from OSC24M
    assert s['state'] == 3                                                             # card not selected (CMD7 0)
    fsck, files, _ = after(lib, tmp_path, l0dir)
    check_clean(lib, fsck, files, base, new)
    assert lib.rxcal_file_check(files[MAIN], len(files[MAIN]), (C.c_uint32 * 4)(*SID), BUILD) == 0


# ------------------------------------------------------------------ limiter
BAD_NAMES = ['APP.INF', 'CAL/../APP.INF', NAME.lower(), NAME[:-4] + '.CAL', NAME + '.new', NAME[:36] + '_DEVICE.cal',
             'CAL/' + 'G' * 32 + NAME[36:], NAME.replace('CAL/', 'cal/'), '/' + NAME, NAME[:-1], NAME + 'x', 'CAL//' + NAME[4:],
             '/DPOSMCP.BIN', '', 'FPGA/0000F101.FPG']
BAD_DIRS = ['', 'c1test', 'C1TEST/', '../C1', 'C1TEST12X', 'C1 TEST', 'FAST/../C1TEST']


def test_bind_refuses_foreign_name_and_dir(lib):
    """Limiter: a foreign name or folder — no binding (CD_PATH)."""
    for name in BAD_NAMES:
        assert lib.caldisk_bind(DIR.encode(), name.encode()) != 0, name
    for d in BAD_DIRS:
        assert lib.caldisk_bind(d.encode(), NAME.encode()) != 0, d
    lib.caldisk_unbind()


def test_guard_table(lib):
    """Exactly 4 actions: each — only its own operations on its own path; everything else and without a binding — refusal."""
    lib.caldisk_unbind()
    for a in CDA.values():
        for o in CDO.values():
            assert lib.cdg_permit(a, o, NEW.encode()) == 0 and lib.cdg_permit(a, o, MAIN.encode()) == 0
    assert lib.caldisk_bind(DIR.encode(), NAME.encode()) == 0
    allow = {(1, 2, NEW), (2, 1, NEW), (3, 1, NEW), (3, 3, NEW), (3, 2, MAIN), (3, 1, MAIN), (4, 3, NEW)}
    paths = [MAIN, NEW, '/apps/C1TEST/APP.INF', '/apps/FAST/' + NAME, MAIN.lower(), MAIN + '.NEW', MAIN[:-1], NEW + 'x',
             '/DPOSMCP.BIN', '/apps/C1TEST/CAL', '']
    for a in list(CDA.values()) + [0, 5, 99]:
        for o in list(CDO.values()) + [0, 4]:
            for p in paths:
                assert lib.cdg_permit(a, o, p.encode()) == ((a, o, p) in allow), (a, o, p)
    lib.caldisk_unbind()


def test_foreign_name_through_store_touches_nothing(lib, base, tmp_path, l0dir):
    """A name from rxcal.c with a foreign SID / foreign build / without the C1TEST folder in the info block — not a single command to the card, the image is the same."""
    for kw, name in [({}, NAME.replace('1234567', '1234568')), ({}, NAME.replace('A5C31234', 'A5C31235')), ({}, NAME.replace('A5C31234', '00001234')),
                     (dict(dirname='FAST'), NAME), (dict(sid=None), NAME)]:
        setup(lib, base['path'], **kw)
        r = store(lib, b'z' * 100, name)
        assert r in (RXW['NEW'], RXW['NO_STORE']), r
        assert stats(lib)['cmd'] == 0
    for uc in (0x1234, 0xA5C31235):           # 16 bits in the block / another FPGA design admitted — no binding
        setup(lib, base['path'], uc=uc)
        assert store(lib, b'z' * 100) in (RXW['NEW'], RXW['NO_STORE']) and stats(lib)['cmd'] == 0
    setup(lib, base['path'], sid=None)
    assert lib.rxcal_store_get() is None                            # without a SID there is no executor
    setup(lib, base['path'], batt=3)
    assert store(lib, b'z' * 100, pct=30) == RXW['BATT'] and stats(lib)['cmd'] == 0


# ------------------------------------------------------------------ write failure of each sector
def test_write_fault_each_sector(lib, base, tmp_path, l0dir):
    """The card does not accept the k-th written sector (k = 0…N−1): other files intact, .new removed on any failure,
    the calibration file — the old one, the new one or corrupted so that it is visible by CRC (rxcal_file_check ≠ 0)."""
    new = cal_bytes(lib, {850000000: [5] * 8, 950000000: [6] * 8})
    setup(lib, base['path'])
    assert store(lib, new) == RXW['OK']
    n = stats(lib)['wr']
    assert 5 <= n <= 60, n
    seen = {}
    sid = (C.c_uint32 * 4)(*SID)
    for k in range(n):
        setup(lib, base['path'])
        lib.emu_fail_write(k)
        r = store(lib, new)
        fsck, files, _ = after(lib, tmp_path, l0dir)
        s = stats(lib)
        assert s['viol'] == 0 and s['bad_cmd'] == 0 and s['pio_other'] == 0
        assert not fsck['crosslinked'] and not fsck['bad_chain'], (k, fsck)
        for p, b in base['files'].items():
            if p != MAIN:
                assert files.get(p) == b, (k, p)
        m = files.get(MAIN)
        kind = 'old' if m == base['old'] else 'new' if m == new else \
            'broken' if lib.rxcal_file_check(m or b'', len(m or b''), sid, BUILD) != 0 else 'OTHER'
        assert kind != 'OTHER', k
        if r == RXW['OK']:
            assert kind == 'new'
        if r in (RXW['NEW'], RXW['READBACK']):
            assert kind == 'old', (k, r)
        seen[k] = (r, kind, NEW in files, fsck['lost'])
    assert not [k for k, v in seen.items() if v[2]], seen      # .new does not remain after any failure (no copies)
    open(str(tmp_path / 'fault_table.txt'), 'w').write('\n'.join('%d %s' % kv for kv in sorted(seen.items())))
    pytest.fault_table = seen


# ------------------------------------------------------------------ corrupted file
def test_broken_file_is_not_calibrated(lib):
    """A file cut off at any point or with one corrupted byte — rxcal_file_check ≠ 0 ("not calibrated")."""
    good = cal_bytes(lib, {850000000: [5] * 8, 950000000: [6] * 8, 1000000000: [7] * 8})
    sid = (C.c_uint32 * 4)(*SID)
    assert lib.rxcal_file_check(good, len(good), sid, BUILD) == 0
    for cut in range(0, len(good)):
        assert lib.rxcal_file_check(good[:cut], cut, sid, BUILD) != 0, cut
    for i in range(len(good)):
        b = bytearray(good)
        b[i] ^= 0x10
        assert lib.rxcal_file_check(bytes(b), len(b), sid, BUILD) != 0, i


# ------------------------------------------------------------------ real image (if present on the PC)
def test_no_cal_folder_writes_nothing(lib, base, tmp_path, l0dir):
    """No CAL/ folder — creating it is not our action: .new is not created, refusal, the image files are unchanged."""
    d = FS.Disk(l0dir)
    d.load_image(base['path'])
    d.mount()
    for p in list(d.walk('/apps/C1TEST/CAL')):
        assert d.unlink(p) == 0
    assert d.unlink('/apps/C1TEST/CAL') == 0
    before = d.walk('/')
    p = str(tmp_path / 'nocal.img')
    with open(p, 'wb') as f:
        f.write(d.raw(0, NSEC))
    setup(lib, p)
    assert store(lib, b'q' * 200) == RXW['NEW']
    assert b'CAL' in lib.caldisk_why()
    fsck, files, _ = after(lib, tmp_path, l0dir)
    assert files == before and fsck['lost'] == 0 and stats(lib)['wr'] == 0


# ------------------------------------------------------------------ image contents (ARM build ref/f14z/int)
REF = os.path.join(ROOT, 'mcpscope', 'ref', 'f14z', 'int', 'build')


@pytest.mark.skipif(not os.path.exists(os.path.join(REF, 'listing.lst')), reason='no build ref/f14z/int')
def test_only_allowed_fatfs_calls_linked():
    """The image contains only f_mount, f_open, f_read, f_write, f_sync (from f_close), f_close, f_unlink from FatFs — no f_mkdir,
    f_rename, f_mkfs, f_truncate…; f_* is called only by caldisk.c, caldisk_* — only by rxcal_dev.c, sdmmc_* — only by caldisk.c;
    the listing (objdump) is split by function labels."""
    syms = {ln.split()[2] for ln in open(os.path.join(REF, 'app.syms')) if len(ln.split()) == 3}
    fs = {x for x in syms if x.startswith('f_')} - {'f_src', 'f_dst'}
    assert fs == {'f_mount', 'f_open', 'f_read', 'f_write', 'f_sync', 'f_close', 'f_unlink'}, fs
    callers = {}
    fn = None
    import re
    for ln in open(os.path.join(REF, 'listing.lst'), encoding='utf-8', errors='replace'):
        m = re.match(r'^[0-9a-f]{8} <([^>]+)>:', ln)
        if m:
            fn = m.group(1)
            continue
        m = re.search(r'\t(?:bl|blx|b)(?:eq|ne|cs|cc|mi|pl|hi|ls|ge|lt|gt|le)?\s+[0-9a-f]+ <([^>+]+)>', ln)   # call or jump to the start
        if m and fn and m.group(1) != fn:
            callers.setdefault(m.group(1), set()).add(fn.split('.')[0])
    ff_internal = {c for f in fs for c in callers.get(f, ())}
    caldisk_fns = {'caldisk_write_new', 'caldisk_read_new', 'caldisk_replace', 'caldisk_remove_new', 'copy_checked'}
    for f in ('f_open', 'f_unlink', 'f_mount'):
        assert callers.get(f, set()) <= caldisk_fns | {'g_open', 'g_unlink', 'begin', 'end'}, (f, callers.get(f))
    for f in ('caldisk_write_new', 'caldisk_read_new', 'caldisk_replace', 'caldisk_remove_new', 'caldisk_bind'):
        assert callers.get(f, set()) <= {'d_write_new', 'd_read_new', 'd_replace', 'd_remove_new', 'bind'}, (f, callers.get(f))
    for f in ('sdmmc_init', 'sdmmc_write', 'sdmmc_read', 'sdmmc_end'):
        assert callers.get(f, set()) <= {'begin', 'end', 'disk_read', 'disk_write'} | caldisk_fns, (f, callers.get(f))
    assert 'f_mkdir' not in syms and 'f_rename' not in syms and 'f_mkfs' not in syms and ff_internal
