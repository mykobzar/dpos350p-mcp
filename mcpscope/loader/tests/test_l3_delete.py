"""L3-B: deletion (Wr-3: files and the whole app folder; one-off /doom, /decoders), battery ≥ 4/10 before writing and
"busy" — with the new loader commands on the disk model."""
import hashlib
import os

import pytest
from conftest import M

import appmodel as A

REAL = os.path.expanduser('patch/build/rollback/20261121-L0-disk/disk.img')    # L0 image (read only)
REAL_SHA = 'ce2fe971'


def P(p):
    return p.encode('latin-1') + b'\0'


def wr(path, data=b'd'):
    return b'\0\0\0\0\x01' + P(path) + data


@pytest.fixture
def two(dev):
    """Two apps via loader commands: MCP (with CAL/, TMP/ and files in them) and OTHER."""
    d = dev.d
    assert A.install(d, 'MCP', A.make_app('MCP', seed=1)) is None
    assert A.install(d, 'OTHER', A.make_app('Other', seed=2)) is None
    for p in ('/apps/MCP/CAL', '/apps/MCP/TMP'):
        assert dev.cmd(M.C_MKDIR, P(p))[0] == M.OK
    # L2: only *.new is written to CAL/, then FILE_RENAME to the name (previously — a write directly to X_DEVICE.cal)
    assert dev.cmd(M.C_FILE_WRITE, wr('/apps/MCP/CAL/X_DEVICE.cal.new', b'c' * 3000))[0] == M.OK
    assert dev.cmd(M.C_FILE_RENAME, P('/apps/MCP/CAL/X_DEVICE.cal.new') + P('/apps/MCP/CAL/X_DEVICE.cal'))[0] == M.OK
    d.put('/apps/MCP/TMP/state.bin', b's' * 5000)       # TMP/ is written by the app itself (Wr-5) — here by the model
    d.mkdir('/apps/MCP/TMP/sub')
    d.put('/apps/MCP/TMP/sub/deep.dat', b'q' * 700)
    assert apps(d) == {'MCP': (A.ST_WHOLE, ''), 'OTHER': (A.ST_WHOLE, '')}
    return dev


def apps(d):
    """The menu without the old /apps/*.BIN files of the "clean" L0-B disk (they are "not an app")."""
    return {k: v for k, v in A.menu(d).items() if v[0] != A.ST_OTHER}


def test_folder_needs_flag(two):
    d = two.d
    st, _, text, _ = two.cmd(M.C_FILE_DELETE, P('/apps/MCP'))
    assert st == M.E_STATE and 'not empty' in text
    assert A.app_state(d, 'MCP')[0] == A.ST_WHOLE


def test_delete_app_folder_whole(two):
    d = two.d
    before = d.walk('/')
    st, _, _, det = two.cmd(M.C_FILE_DELETE, P('/apps/MCP') + b'\x01')     # L2: only via a question
    assert (st, det) == (M.E_STATE, 22) and d.walk('/') == before
    st, text = A.app_delete(d, '/apps/MCP')
    assert st == M.OK, text
    after = d.walk('/')
    assert not any(p.startswith('/apps/MCP/') for p in after)
    assert after == {p: v for p, v in before.items() if not p.startswith('/apps/MCP/')}
    assert [n for is_dir, n in d.listdir('/apps') if is_dir] == ['OTHER']
    assert apps(d) == {'OTHER': (A.ST_WHOLE, '')}
    f = M.fsmodel.fsck(d)
    assert f['bad_chain'] == [] and f['crosslinked'] == 0 and f['lost'] == 0 and f['fat_mismatch'] == 0
    assert two.cmd(M.C_APP_DELETE, P('/apps/MCP') + b'\x01')[::3] == (M.E_BAD_ARG, 6)   # second time — no folder (L2)


def test_delete_subfolder_and_file(two):
    d = two.d
    assert A.delete_tree(d, '/apps/MCP/TMP')[0] == M.OK
    assert d.listdir('/apps/MCP/TMP') is None
    assert two.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL/X_DEVICE.cal'))[::3] == (M.E_STATE, 22)   # L2: protected
    assert A.app_delete(d, '/apps/MCP/CAL/X_DEVICE.cal', tree=False)[0] == M.OK
    assert two.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL'))[0] == M.OK            # empty folder — without the flag
    assert A.app_state(d, 'MCP')[0] == A.ST_WHOLE
    assert A.delete_tree(d, '/apps/MCP/ICON.565')[0] == M.OK                  # the flag on a file — the file is deleted
    assert not two.exists('/apps/MCP/ICON.565')


def test_delete_refused_outside(two):
    for p in ('/apps', '/', '/Screenshots', '/apps/mcp', '/fpga', '/cal', M.LDR_FILE, '/apps/MCP/..'):
        for fl in (b'', b'\x01'):
            assert two.cmd(M.C_FILE_DELETE, P(p) + fl)[0] == M.E_RANGE, (p, fl)
    assert A.menu(two.d)['MCP'][0] == A.ST_WHOLE


def test_ldr_new_delete_but_no_tree(dev):
    for st, _, text, _ in dev.write_file(M.LDR_NEW, b'x' * 100):
        assert st == M.OK
    assert dev.cmd(M.C_FILE_DELETE, P(M.LDR_NEW) + b'\x01')[0] == M.E_RANGE
    assert dev.cmd(M.C_FILE_DELETE, P(M.LDR_NEW))[0] == M.OK
    assert not dev.exists(M.LDR_NEW)


def test_nested_too_long_stops_safely(dev):
    """A nested path longer than 127 bytes: deletion stops with a reason, nothing outside the folder is touched."""
    d = dev.d
    assert dev.cmd(M.C_MKDIR, P('/apps/DEEP'))[0] == M.OK
    p = '/apps/DEEP'
    while len(p) < 140:
        p += '/' + 'd' * 20
        d.mkdir(p)
    d.put(p + '/f', b'x')
    before = {k: v for k, v in d.walk('/').items() if not k.startswith('/apps/DEEP/')}
    st, _, _, det = dev.cmd(M.C_APP_DELETE, P('/apps/DEEP') + b'\x01')   # L2: the walk for the question fails — detail 8
    assert (st, det) == (M.E_STATE, 8)
    st, text = A.delete_tree(d, '/apps/DEEP/' + 'd' * 20)                 # deleting a whole folder — a subfolder (not protected)
    assert st == M.E_STATE and 'longer than 127' in text
    assert {k: v for k, v in d.walk('/').items() if not k.startswith('/apps/DEEP/')} == before


# ------------------------------------------------------------------ battery ≥ 4/10 and "busy"
WRITES = [
    (M.C_FILE_WRITE, wr('/apps/MCP/x.new')),
    (M.C_MKDIR, P('/apps/NEWAPP')),
    (M.C_FILE_DELETE, P('/apps/MCP/APP.INF')),
    (M.C_FILE_DELETE, P('/apps/MCP/TMP') + b'\x01'),   # L2: a whole app folder — only APP_DELETE; here — TMP/
    (M.C_FILE_RENAME, P('/apps/MCP/APP.INF') + P('/apps/MCP/APP2.INF')),
]


@pytest.mark.parametrize('code,pl', WRITES, ids=['write', 'mkdir', 'delete', 'delete-tree', 'rename'])
def test_battery_and_busy(two, code, pl):
    d = two.d
    snap = d.walk('/')
    for lv, st in ((3, M.E_STATE), (0, M.E_STATE), (0xFF, M.E_STATE)):
        d.set_batt(lv)
        assert two.cmd(code, pl)[0] == st, lv
    d.set_batt(4)
    d.set_other_busy(1)                                 # app launch / FPGA design load (L3-A sets ldr_other_busy)
    st, _, text, _ = two.cmd(code, pl)
    assert st == M.E_BUSY and 'app start' in text
    assert two.cmd(M.C_FILE_CRC, P('/apps/MCP/APP.INF'))[0] == M.OK        # reading is allowed
    d.set_other_busy(0)
    assert d.walk('/') == snap                          # no refused command changed the disk
    d.set_batt(4)
    assert two.cmd(code, pl)[0] == M.OK                 # exactly 4/10 — allowed


def test_factory_mode_refuses_delete(two):
    two.d.set_mode(1)
    assert two.cmd(M.C_FILE_DELETE, P('/apps/MCP') + b'\x01')[0] == M.E_STATE
    assert A.app_state(two.d, 'MCP')[0] == A.ST_WHOLE


# ------------------------------------------------------------------ /doom, /decoders on the real L0 image
@pytest.fixture
def real():
    if not os.path.exists(REAL):
        pytest.skip('no L0 disk image')
    d = M.LdrDisk()
    d.load_image(REAL)
    assert hashlib.sha256(d.raw(0, d.sectors())).hexdigest().startswith(REAL_SHA)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    return d


def test_doom_decoders_once_on_real_image(real):
    d = real
    before = d.walk('/')
    gone = {p for p in before if p.startswith(('/doom/', '/decoders/'))}
    assert len(gone) == 28                              # doom1.wad + 27 files in /decoders/chips (L0 read)
    for p in ('/doom/doom1.wad', '/decoders/chips/x.chip'):
        assert d.ucmd(M.C_FILE_WRITE, wr(p))[0] == M.E_RANGE                # deletion only
    assert d.ucmd(M.C_MKDIR, P('/decoders/new'))[0] == M.E_RANGE
    for top in ('/doom', '/decoders'):
        st, text = A.delete_tree(d, top)
        assert st == M.OK, text
    after = d.walk('/')
    assert after == {p: v for p, v in before.items() if p not in gone}
    names = {n for _, n in d.listdir('/')}
    assert 'doom' not in names and 'decoders' not in names
    f = M.fsmodel.fsck(d)
    assert f['bad_chain'] == [] and f['crosslinked'] == 0 and f['lost'] == 0 and f['fat_mismatch'] == 0
    for top in ('/doom', '/decoders'):                  # "one-off": nothing more to delete
        assert A.delete_tree(d, top)[0] == M.E_STATE


# ------------------------------------------------------------------ assumptions of the L3-V installer
def test_installer_assumptions(two):
    """(1) FILE_DELETE deletes an empty folder; (2) FILE_RENAME overwrites an existing file in allowed paths, but not the
    loader files; (3) MKDIR of an existing folder is not an error; (4) temporary names in the app folder are allowed
    (calibration: ".cal" → ".new", 45 chars; "NAME.cal.new" = 49 chars — refused, the name length limit); FILE_LIST: 0x10 for folders."""
    d = two.d
    assert two.cmd(M.C_MKDIR, P('/apps/MCP/TMP/../TMP'))[0] == M.E_RANGE
    assert two.cmd(M.C_FILE_DELETE, P('/apps/MCP/TMP/sub/deep.dat'))[0] == M.OK
    assert two.cmd(M.C_FILE_DELETE, P('/apps/MCP/TMP/sub'))[0] == M.OK                     # (1)
    assert d.listdir('/apps/MCP/TMP/sub') is None
    assert two.cmd(M.C_FILE_WRITE, wr('/apps/MCP/APP.INF.new', b'new-inf'))[0] == M.OK
    assert two.cmd(M.C_FILE_RENAME, P('/apps/MCP/APP.INF.new') + P('/apps/MCP/APP.INF'))[0] == M.OK   # (2)
    assert d.get('/apps/MCP/APP.INF')[1] == b'new-inf' and not two.exists('/apps/MCP/APP.INF.new')
    assert two.cmd(M.C_FILE_WRITE, wr('/apps/MCP/x.new', b'z'))[0] == M.OK
    assert two.cmd(M.C_FILE_RENAME, P('/apps/MCP/x.new') + P(M.LDR_FILE))[0] == M.E_RANGE
    for p in ('/apps/MCP', '/apps/MCP/FPGA', '/apps/MCP/CAL', '/apps/MCP/TMP'):
        assert two.cmd(M.C_MKDIR, P(p))[0] == M.OK                                          # (3)
    cal = '/apps/MCP/CAL/12C00002940046207911891C202E12D0_0000C401'
    for name, ok in (('.new', True), ('.cal.new', False), ('.cal', False)):                # (4); L2: only .new in CAL/
        assert (two.cmd(M.C_FILE_WRITE, wr(cal + name, b'c'))[0] == M.OK) == ok, name
    for p in ('/apps/MCP/APP.BIN.new', '/apps/MCP/ICON.565.new', '/apps/MCP/FPGA/0000C401.FPG.new'):
        assert two.cmd(M.C_FILE_WRITE, wr(p, b'n'))[0] == M.OK
    st, out, _, _ = two.cmd(M.C_FILE_LIST, P('/apps/MCP'))
    assert st == M.OK
    n, o, attrs = out[0] | out[1] << 8, 2, {}
    for _ in range(n):
        ln = out[o + 5]
        attrs[out[o + 6:o + 6 + ln].decode()] = out[o + 4]
        o += 6 + ln
    assert attrs['FPGA'] & 0x10 and attrs['CAL'] & 0x10 and not attrs['APP.INF'] & 0x10


# ------------------------------------------------------------------ L3-B review No. 1: corrupted directory
def test_damaged_subfolder_cluster0_does_not_reach_root(dev):
    """A nested folder with start cluster 0 (a corrupted directory entry): FatFs opens it as the root; deleting
    the whole folder is refused, nothing outside it is touched — /DPOSMCP.BIN and the root are intact."""
    d = dev.d
    assert dev.cmd(M.C_MKDIR, P('/apps/BAD'))[0] == M.OK
    d.mkdir('/apps/BAD/ZQXSUB')
    d.put('/apps/BAD/ZQXSUB/f.dat', b'f' * 100)
    img = d.raw(0, d.sectors())
    ent = b'ZQXSUB     '
    i = img.find(ent)
    assert i >= 0 and i % 32 == 0 and img[i + 11] & 0x10 and img.find(ent, i + 1) < 0
    d.poke(i + 26, b'\0\0')                             # start cluster (FAT16: low 16 bits) = 0
    assert d.mount() == 0
    root = {n for _, n in d.listdir('/')}
    assert {n for _, n in d.listdir('/apps/BAD/ZQXSUB')} == root     # the model really sees the root
    def snap():                                         # without walking /apps/BAD (it loops to the root)
        out = {}
        for is_dir, n in d.listdir('/'):
            if not is_dir:
                out['/' + n] = d.get('/' + n)[1]
            elif n != 'apps':
                out.update(d.walk('/' + n))
        out['/apps:'] = sorted(n for _, n in d.listdir('/apps'))
        return out

    before = snap()
    ldr = dev.loader()
    st, _, _, det = dev.cmd(M.C_APP_DELETE, P('/apps/BAD') + b'\x01')    # L2: an app folder — only APP_DELETE;
    assert (st, det) == (M.E_STATE, 8)                                    # the walk for the question sees cluster 0 — refused
    assert dev.loader() == ldr and {n for _, n in d.listdir('/')} == root
    assert snap() == before
    st, text = A.delete_tree(d, '/apps/BAD/ZQXSUB')    # and directly (rm_tree — the same cluster 0 check)
    assert st == M.E_STATE and 'start cluster 0' in text and dev.loader() == ldr and snap() == before


@pytest.mark.parametrize('name,ok', [(b'a.dat', 1), (b'x', 1), (b'', 0), (b'a\\b', 0), (b'a:b', 0), (b'a/b', 0),
                                     (b'\\', 0), (b'..\\DPOSMCP.BIN', 0)])
def test_child_name_check(dev, name, ok):
    assert dev.d.child_name_ok(name) == ok
