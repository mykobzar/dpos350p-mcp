"""Loader 2.5.0: stock-patch folders (the stock-patch design §8.1) — the real src/ldr_apps.c + src/ldr_stockpatch.c
on the disk model (host/l3a), the NOR modelled from a synthetic image pair (sp_synth.py), the reference model
mcpscope/tools/stockpatch/apply.py. The generator tests and the real round trip need your own factory and base .iso and
are skipped without them.
Covers: folder format and every damage reason, every start refusal (A3-A13), the start of variant (1) (staged EXE = factory EXE
byte for byte, move list), and the device without an ESP module (no step of the stock-patch path talks to the module).
"""
import ctypes
import hashlib
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appsmodel as A  # noqa: E402

ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch'))
import apply as P  # noqa: E402
import sp_synth as SY  # noqa: E402

BASE_ISO = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2-UNTESTED.iso')
STOCK_ISO = os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
REAL_STOCK_EXE_SHA = '8eeb56ba00865d7bacde2d56c006c57cc8284d22bd26b24fcf0e3cf4defbca19'
AL_BATT, AL_NOT_WHOLE, AL_FW, AL_NO_KIND, AL_LOCK_PENDING, AL_KEY_HELD = 6, 2, 3, 4, 12, 13
AF_STOCK_PATCH = 16


def _iso(p):
    if not os.path.exists(p):
        pytest.skip('no .iso: ' + p)
    return open(p, 'rb').read()


@pytest.fixture(scope='module')
def isos():
    """Synthetic (base, stock) pair."""
    return SY.iso_pair()


@pytest.fixture(scope='module')
def folder(isos):
    return SY.folder(*isos)


@pytest.fixture(scope='module')
def real_isos():
    return _iso(BASE_ISO), _iso(STOCK_ISO)


@pytest.fixture(scope='module')
def real_folder(real_isos, tmp_path_factory):
    """Variant (1) folder built by tools/stockpatch.py from your own files."""
    out = str(tmp_path_factory.mktemp('stock') / 'STOCK')
    r = _gen(['build', '--base', BASE_ISO, '--stock', STOCK_ISO, '--target', STOCK_ISO, '--out', out, '--name', SY.NAME,
              '--text', SY.TEXT, '--version', SY.VERSION, '--icon', SY.ICON])
    assert r.returncode == 0 and 'result EQUALS the target EXE' in r.stdout, r.stdout + r.stderr
    return {f: open(os.path.join(out, f), 'rb').read() for f in os.listdir(out)}


def _setup(L):
    u32, cp, P_ = ctypes.c_uint32, ctypes.c_char_p, ctypes.POINTER
    L.l3a_nor_put.argtypes = [u32, cp, u32]
    L.l3a_live_put.argtypes = [u32, cp, u32]
    L.l3a_sp_set.argtypes = [u32, u32]
    L.l3a_root_readdir_fail.argtypes = [u32]
    L.l3a_sp_restarted.argtypes = [P_(u32)]
    L.l3a_sp_restarted.restype = u32


def load_nor(d, base_iso, live=True):
    """NOR as the device has it: NOR 0x58000.. = .iso[0x1000:]; the live program in RAM = the base EXE."""
    _setup(d.L)
    img = base_iso[0x1000:]
    d.L.l3a_nor_put(0x58000, img, len(img))
    if live:
        exe = P.iso_exe(base_iso)
        d.L.l3a_live_put(0, exe, len(exe))


def restarted(d):
    n = ctypes.c_uint32()
    r = d.L.l3a_sp_restarted(ctypes.byref(n))
    return r, n.value


@pytest.fixture
def d(isos):
    disk = A.AppsDisk()
    disk.new(65536)
    disk.mkfs()
    assert disk.mount() == 0
    disk.mkdir('/apps')
    disk.reset()
    disk.set_batt(7)
    disk.set_now(1000)
    disk.esp(A.E_SILENT)                     # the device may have no ESP module — none answers here
    load_nor(disk, isos[0])
    return disk


def install(d, files, name='STOCK'):
    d.mkdir('/apps/' + name)
    for f, b in files.items():
        d.put('/apps/%s/%s' % (name, f), b)


def esp_frames(d):
    """Frames to the ESP module in the substitute's journal (S status, A arm, D load, T transfer)."""
    return [x for x in d.log() if x in ('S', 'A', 'D', 'T')]


def rebuilt(files, rows=None, hdr=None, inf_extra='', inf_lines=None, blobs=(), patch=None, base=None):
    """A copy of the variant (1) folder with edits; APP.INF sums follow the edited files."""
    f = dict(files)
    sc = P.scan(files)
    p = sc['patch']
    names = []
    for i, (dst, payload) in enumerate(blobs):
        nm = 'BLOB%d.DAT' % i
        f[nm] = payload if isinstance(payload, bytes) and payload[:4] == b'DSB1' else P.pack_blob(dst, payload)
        names.append(nm)
    if patch is None:
        h = dict(base_crc=p['base_crc'], result_crc=p['result_crc'], n_blobs=len(names))
        h.update(hdr or {})
        patch = P.pack_patch(rows if rows is not None else p['rows'], h['base_crc'], h['result_crc'], h['n_blobs'])
    f['PATCH.DAT'] = patch
    bl, bc = base or sc['inf']['base']
    t = P.make_inf('Factory 2025619', 'Clean factory firmware from RAM. Power off to return.', '2025619', bl, bc, f,
                   'ICON.565', names)
    if inf_lines is not None:
        t = inf_lines(t)
    f['APP.INF'] = (t + inf_extra).encode()
    return f


# ---------------------------------------------------------------- format
def test_constants_match_reference_model():
    h = open(os.path.join(ROOT, 'mcpscope', 'loader', 'src', 'ldr_apps.h')).read()
    for name, v in (('SP_PATCH_MAGIC', P.PATCH_MAGIC), ('SP_BLOB_MAGIC', P.BLOB_MAGIC), ('SP_EXE_ROW_END', P.EXE_ROW_END),
                    ('SP_ZONE_LO', P.ZONE_LO), ('SP_ZONE_HI', P.ZONE_HI), ('SP_STAGE_BASE', P.STAGE_BASE),
                    ('SP_STAGE_PATCH', P.STAGE_PATCH), ('SP_STAGE_BLOBS', P.STAGE_BLOBS), ('SP_STAGE_END', P.STAGE_END),
                    ('SP_RR_CODE', P.RR_CODE), ('SP_RR_MOVES', P.RR_MOVES), ('SP_TABLE', P.TABLE),
                    ('SP_PATCH_MAX', P.PATCH_MAX), ('SP_BLOB_MAX', P.BLOB_MAX)):
        line = [ln for ln in h.splitlines() if ln.startswith('#define %s ' % name)][0]
        assert int(line.split()[2].rstrip('u'), 0) == v, name


def test_variant1_folder_round_trip(real_isos, real_folder):
    """tools/stockpatch.py output: base + rows = the factory EXE byte for byte (CRC 929650C4)."""
    base, stock = real_isos
    sc = P.scan(real_folder)
    assert sc['inf']['base'] == (0x957E0, 0x7BC98F3D) and sc['patch']['result_crc'] == 0x929650C4
    assert len(sc['patch']['rows']) == 5 and not sc['blobs']
    P.nor_exe_header(P.iso_nor(base, P.NOR_EXE_HDR, 32), 0x957E0)
    exe, _ = P.apply_rows(sc, P.iso_nor(base, P.NOR_EXE, P.EXE_LEN))
    assert exe == P.iso_exe(stock) and hashlib.sha256(exe).hexdigest() == REAL_STOCK_EXE_SHA


def test_folder_whole_listed_with_icon_without_esp(d, folder):
    install(d, folder)
    g = d.get('STOCK')
    assert g['state'] == A.AS_OK, g['reason']
    assert g['flags'] == A.AF_DIR | A.AF_ICON | AF_STOCK_PATCH and g['n_designs'] == 0
    assert d.menu() == ['STOCK'] and d.icon('STOCK') == folder['ICON.565']
    _, items = d.app_list()
    e = items[1]
    assert e['flags'] == 0x10 and e['state'] == 0 and e['icon'] == 1 and e['designs'] == [] and e['default'] == ''
    assert e['name'] == 'Factory 2025619' and e['version'] == '2025619'
    assert esp_frames(d) == []


def test_start_variant1_stages_factory_exe_without_esp(d, isos, folder):
    """A1-A16 on the model: staged EXE = factory EXE, move list = EXE only, restart reached; no frame to the ESP module."""
    install(d, folder)
    r = d.launch('STOCK')
    assert restarted(d) == (1, 2), (r, d.msg())
    exe = d.ram(P.STAGE_BASE, P.EXE_LEN)
    assert exe == P.iso_exe(isos[1])
    assert struct.unpack('<4I', d.ram(P.RR_MOVES, 16)) == (1, P.STAGE_BASE, P.EXE_LOAD, P.EXE_LEN)
    assert esp_frames(d) == []
    lg = d.log()
    assert lg.index('Kst') < lg.index('St') < lg.index('N') < lg.index('R')        # A3 < A6 < A8 < part B


def test_app_start_from_pc_then_pending_start(d, folder):
    install(d, folder)
    st, _, text, det = d.acmd(A.C_APP_START, b'STOCK\0')
    assert st == 0, text
    d.run_pending()
    assert restarted(d)[0] == 1


def test_app_start_with_design_kind_refused(d, folder):
    install(d, folder)
    st, _, text, det = d.acmd(A.C_APP_START, b'STOCK\0FAST\0')
    assert det == AL_NO_KIND and restarted(d)[0] == 0


# ---------------------------------------------------------------- start refusals
def _refused(d, code, text_part, nor_read=None):
    r = d.launch('STOCK')
    assert r == code and d.code() == code, (r, d.msg())
    assert text_part in d.msg(), d.msg()
    done, n = restarted(d)
    assert done == 0
    if nor_read is not None:
        assert (n > 0) == nor_read
    return r


def test_refuse_fpga_not_factory(d, folder):
    install(d, folder)
    for k in (A.AK_S9, A.AK_UNKNOWN):
        d.design(k)
        _refused(d, 14, 'factory FPGA design needed', nor_read=False)


def test_refuse_battery(d, folder):
    install(d, folder)
    d.set_batt(1)
    _refused(d, AL_BATT, 'battery below 20 %', nor_read=False)
    d.set_batt(0xFF)
    _refused(d, AL_BATT, 'battery not measured yet', nor_read=False)
    d.set_batt(2)
    d.launch('STOCK')
    assert restarted(d)[0] == 1


def test_refuse_iso_in_root(d, folder):
    install(d, folder)
    d.put('/UPDATE.ISO', b'x' * 64)
    _refused(d, 15, 'an .iso in the disk root', nor_read=False)


def test_refuse_root_read_error(d, folder):
    """a read error of the disk root during the "*.iso in the root" scan refuses (fail-closed), not "no .iso"."""
    install(d, folder)
    d.L.l3a_root_readdir_fail(1)
    _refused(d, 15, 'disk root cannot be read', nor_read=False)
    d.L.l3a_root_readdir_fail(0)
    d.launch('STOCK')
    assert restarted(d)[0] == 1


def test_refuse_device_state(d, folder):
    install(d, folder)
    d.L.l3a_sp_set(0, 0xFFFFFFFF)
    _refused(d, 16, 'unexpected device state', nor_read=False)


def test_refuse_live_code_changed(d, isos, folder):
    install(d, folder)
    d.L.l3a_live_put(0x6A560, b'\0', 1)                     # inside dcache_clean_all 0x4006A550..0x4006A5FB
    _refused(d, 16, 'unexpected device state', nor_read=True)


def test_refuse_nor_header_and_nor_read(d, isos, folder):
    install(d, folder)
    d.L.l3a_nor_put(0xA8004, b'eGON.BAD', 8)
    _refused(d, 17, 'NOR program header differs')
    load_nor(d, isos[0])
    d.L.l3a_sp_set(1, 0)
    _refused(d, 17, 'NOR program header differs')


def test_refuse_base_not_the_one(d, isos, folder):
    """One base byte flipped outside every row -> AL_SP_BASE (CRC of the NOR bytes)."""
    install(d, folder)
    d.L.l3a_nor_put(0xA8020 + 0x1000, b'\x5a', 1)
    _refused(d, 18, 'installed program is not the base')


def test_refuse_row_old_bytes_and_pass1_writes_nothing(d, isos, folder):
    """One base byte flipped under a row, base= and the header adjusted so every CRC passes -> AL_SP_ROW; the staged EXE is the
    flipped base exactly (pass 1 wrote nothing), the restart is never reached. Same refusal from the reference model."""
    base = bytearray(P.iso_nor(isos[0], P.NOR_EXE, P.EXE_LEN))
    base[0x93F00 + 10] ^= 0xFF                              # inside the cave row 0x40093F00
    c = P.crc32(bytes(base))
    f = rebuilt(folder, hdr=dict(base_crc=c), base=(P.EXE_LEN, c))
    install(d, f)
    d.L.l3a_nor_put(0xA8020, bytes(base), len(base))
    _refused(d, 19, 'row 3 at 0x40093F00: old bytes differ')
    assert d.ram(P.STAGE_BASE, P.EXE_LEN) == bytes(base)
    with pytest.raises(P.SpError) as e:
        P.apply_rows(P.scan(f), bytes(base))
    assert e.value.code == 19


def test_refuse_result_sum(d, folder):
    f = rebuilt(folder, hdr=dict(result_crc=0x12345678))
    install(d, f)
    _refused(d, 20, 'result sum differs')


def test_refuse_lock_pending(d, folder):
    """The 0x6C lock (and the key record) exist only after an ESP module answered: with a module present the usual refusals apply."""
    install(d, folder)
    d.esp(A.E_OK)
    d.design(A.AK_S9, 0, -1, -1)                            # lock 0x6C cannot be set nor cleared: lock pending
    install(d, {'APP.INF': ('format=1\nname=X\ntext=x\nversion=1\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW) +
                            'design.FAST=FPGA/0000C401.FPG\ndesign_default=FAST\n' + A.sumline('FPGA/0000C401.FPG', D1)).encode(),
                'APP.BIN': FW}, 'MCP')
    d.mkdir('/apps/MCP/FPGA')
    d.put('/apps/MCP/FPGA/0000C401.FPG', D1)
    d.launch('MCP')
    assert d.lock_pending() == 1
    d.design(A.AK_STOCK)
    _refused(d, AL_LOCK_PENDING, 'lock 0x6C still on')


FW = A.make_fw(8192, load=0x43800000, entry=0x40)
D1 = A.make_design(0x0000C401, 4096)


def test_refuse_key_held(d, folder):
    install(d, folder)
    install(d, {'APP.INF': ('format=1\nname=X\ntext=x\nversion=1\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW) +
                            'design.FAST=FPGA/0000C401.FPG\ndesign_default=FAST\n' + A.sumline('FPGA/0000C401.FPG', D1)).encode(),
                'APP.BIN': FW}, 'MCP')
    d.mkdir('/apps/MCP/FPGA')
    d.put('/apps/MCP/FPGA/0000C401.FPG', D1)
    d.esp(A.E_FAIL_KEY)
    d.design(A.AK_STOCK)
    d.launch('MCP')
    assert d.code() == AL_KEY_HELD
    d.esp(A.E_SILENT)
    _refused(d, AL_KEY_HELD, 'power key held')


# ---------------------------------------------------------------- damaged folders (scan, §5.1)
def _damaged(d, f, reason, name='STOCK'):
    install(d, f, name)
    g = d.get(name)
    assert g['state'] == A.AS_DAMAGED and reason in g['reason'], g
    with pytest.raises(P.SpError):                          # the reference model refuses the same folder
        P.scan(f)
    assert d.launch(name) == A.AL_NOT_WHOLE and restarted(d)[0] == 0


ROW0 = 0x4003477C


def _rows(folder):
    return P.scan(folder)['patch']['rows']


@pytest.mark.parametrize('case', ['magic', 'version', 'length', 'owncrc'])
def test_damaged_patch_header(d, folder, case):
    p = bytearray(folder['PATCH.DAT'])
    if case == 'magic':
        p[0] ^= 1
    elif case == 'version':
        p[4] = 2
    elif case == 'length':
        p[8] ^= 4
    if case != 'owncrc':
        p[-4:] = struct.pack('<I', P.crc32(bytes(p[:-4])))
    else:
        p[-1] ^= 1
    want = {'magic': 'bad magic', 'version': 'bad magic', 'length': 'length field', 'owncrc': 'own CRC'}[case]
    _damaged(d, rebuilt(folder, patch=bytes(p)), want)


def test_damaged_rows(d, folder):
    r = _rows(folder)
    cases = [
        ([r[1], r[0]] + r[2:], 'not sorted'),
        ([(ROW0, b'\0' * 8, b'\0' * 8, False), (ROW0 + 4, b'\0', b'\0', False)], 'not sorted or overlap'),
        ([(0x40095400, b'\0' * 0xA8, b'\1' * 0xA8, False)], 'outside the program'),       # crosses 0x400954A4
        ([(0x3FFFFFF0, b'\0', b'\1', False)], 'outside the program'),
        ([(0x43100000, b'\0', b'\1', True)], 'block row outside'),
    ]
    for rows, why in cases:
        _damaged(d, rebuilt(folder, rows=rows), why)


def test_damaged_row_length_zero(d, folder):
    p = bytearray(folder['PATCH.DAT'])
    struct.pack_into('<H', p, 44, 0)                        # first row length
    p[-4:] = struct.pack('<I', P.crc32(bytes(p[:-4])))
    _damaged(d, rebuilt(folder, patch=bytes(p)), 'bad row')


def test_damaged_blocks(d, folder):
    r = _rows(folder)
    pay = bytes(range(64))
    cases = [
        ([(0x43000000, pay)], 'outside the block zone'),
        ([(0x437FFFF0, pay)], 'outside the block zone'),
        ([(0x43100002, pay)], 'outside the block zone'),                                  # not a multiple of 4
        ([(0x43100000, pay), (0x43100020, pay)], 'blocks overlap'),
    ]
    for blobs, why in cases:
        _damaged(d, rebuilt(folder, rows=r, blobs=blobs), why)
    bad = bytearray(P.pack_blob(0x43100000, pay))
    bad[40] ^= 1                                                                          # payload byte: payload CRC
    _damaged(d, rebuilt(folder, rows=r, blobs=[(0, bytes(bad))]), 'payload CRC')
    bad = bytearray(P.pack_blob(0x43100000, pay))
    bad[4] ^= 2                                                                           # version
    _damaged(d, rebuilt(folder, rows=r, blobs=[(0, bytes(bad))]), 'header not valid')


def test_block_with_rows_applied(d, isos, folder):
    """A block and a row inside it: whole, started; the block staged, the row applied in it, the move list carries it."""
    pay = bytes(64)
    rows = _rows(folder) + [(0x43100010, b'\0\0', b'\xAB\xCD', True)]
    f = rebuilt(folder, rows=rows, blobs=[(0x43100000, pay)])
    install(d, f)
    assert d.get('STOCK')['state'] == A.AS_OK, d.get('STOCK')['reason']
    d.launch('STOCK')
    assert restarted(d)[0] == 1, d.msg()
    assert struct.unpack('<7I', d.ram(P.RR_MOVES, 28)) == (2, P.STAGE_BASE, P.EXE_LOAD, P.EXE_LEN, P.STAGE_BLOBS,
                                                           0x43100000, 64)
    assert d.ram(P.STAGE_BLOBS, 64) == bytes(16) + b'\xAB\xCD' + bytes(46)


@pytest.mark.parametrize('edit,why', [
    (lambda t: t + 'firmware=APP.BIN\n', 'key not allowed'),
    (lambda t: t + 'design.FAST=FPGA/0000C401.FPG\n', 'key not allowed'),
    (lambda t: t + 'cal=optional\n', 'key not allowed'),
    (lambda t: t + 'tmp=1\n', 'key not allowed'),
    (lambda t: t.replace('kind=stock-patch', 'kind=stockpatch'), 'unknown kind'),
    (lambda t: '\n'.join(x for x in t.split('\n') if not x.startswith('base=')), 'missing key base'),
    (lambda t: t + 'blob.1=BLOB1.DAT\n', 'gap'),
    (lambda t: t + 'blob.7=BLOB7.DAT\n', 'bad blob key'),
    (lambda t: t.replace('sum.PATCH.DAT=', 'sum.PATCH.DAT=9'), 'patch length'),
])
def test_damaged_inf(d, folder, edit, why):
    _damaged(d, rebuilt(folder, inf_lines=edit), why)


def test_kind_app_is_an_ordinary_app(d):
    t = 'format=1\nkind=app\nname=X\ntext=x\nversion=1\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', FW)
    install(d, {'APP.INF': t.encode(), 'APP.BIN': FW}, 'MCP')
    g = d.get('MCP')
    assert g['state'] == A.AS_OK and not g['flags'] & AF_STOCK_PATCH


# ---------------------------------------------------------------- generator
def _gen(args):
    import subprocess
    return subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'stockpatch.py')] + args, capture_output=True, text=True)


def test_generator_refuses_wrong_base_and_nor_map(real_isos, tmp_path):
    common = ['--target', STOCK_ISO, '--out', str(tmp_path / 'X'), '--name', 'X', '--text', 'x', '--version', '1']
    r = _gen(['build', '--base', STOCK_ISO, '--stock', STOCK_ISO] + common)
    assert r.returncode != 0 and 'BASE is not the installed image' in r.stderr
    r = _gen(['build', '--base', BASE_ISO, '--stock', STOCK_ISO, '--nor-map', '0x71000:0x2A1F9'] + common)
    assert r.returncode != 0 and 'supported only for known builds' in r.stderr
    assert not os.path.exists(str(tmp_path / 'X'))
