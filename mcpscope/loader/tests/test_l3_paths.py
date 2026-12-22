"""L3-B: the path admission function (path_ok from src/ldr_files.c) — on every allowed and forbidden path, for
every operation and every channel (per the app layout spec: "the admission function ... is checked on every allowed and forbidden
path for every channel"). L3 had no Wi-Fi channel in the loader (stage L4) — everything was refused on it.

Operations: W — file write (FILE_WRITE, target and source of FILE_RENAME), D — MKDIR, X — deletion of a file or an empty folder
(FILE_DELETE), T — deletion of a whole folder (FILE_DELETE, flag 1; on a file it deletes the file, so T is where X is,
except for the loader temporary file: the "whole folder" flag is not allowed for it).
"""
import pytest
from conftest import M

W, D, X, T = M.PO_WRITE, M.PO_MKDIR, M.PO_DELETE, M.PO_RMTREE
OPS = {'W': W, 'D': D, 'X': X, 'T': T}

# (path, operations allowed over USB, why)
ALLOWED = [
    # Zap-1: app files directly in the folder
    ('/apps/MCP/APP.INF', 'WXT', 'Zap-1 description'),
    ('/apps/MCP/APP.BIN', 'WXT', 'Zap-1 firmware'),
    ('/apps/MCP/ICON.565', 'WXT', 'Zap-1 icon'),
    ('/apps/MCP/APP.BIN.new', 'WXT', 'Zap-1 temporary file'),
    ('/apps/MCP/APP.INF.new', 'WXT', 'Zap-1 temporary file'),
    ('/apps/A/x', 'WXT', 'folder name 1 character'),
    ('/apps/ABCDEFGH/x-y_z.1', 'WXT', 'folder name 8 characters; name characters'),
    ('/apps/APP_1/' + 'a' * 48, 'WXT', 'file name 48 characters'),
    # Zap-1: FPGA designs
    ('/apps/MCP/FPGA/0000C401.FPG', 'WXT', 'Zap-1 FPGA design'),
    ('/apps/MCP/FPGA/0000C401.FPG.new', 'WXT', 'Zap-1 FPGA design, temporary'),
    # Zap-2: calibrations
    ('/apps/MCP/CAL/12C00002940046207911891C202E12D0_0000C401.cal', 'WXT', 'Zap-2 calibration (45 characters)'),
    ('/apps/MCP/CAL/12C00002940046207911891C202E12D0_DEVICE.cal', 'WXT', 'Zap-2 device calibration'),
    # Zap-1: folders
    ('/apps/MCP', 'DXT', 'Zap-1 app folder; Zap-3 folder deletion'),
    ('/apps/MCP/FPGA', 'DXT', 'Zap-1 FPGA/; Zap-3'),
    ('/apps/MCP/CAL', 'DXT', 'Zap-1 CAL/; Zap-3'),
    ('/apps/MCP/TMP', 'DXT', 'Zap-1 TMP/; Zap-3'),
    # Zap-3: deleting everything inside /apps/<NAME>/ (including TMP/ and deeper)
    ('/apps/MCP/TMP/state.bin', 'XT', 'Zap-3: deletion in TMP/; writing is only by the app itself (Zap-5)'),
    ('/apps/MCP/TMP/sub/deep.dat', 'XT', 'Zap-3: nested'),
    ('/apps/MCP/FPGA/old/x.FPG', 'XT', 'Zap-3: deeper than FPGA/ — deletion only'),
    ('/apps/MCP/other', 'WXT', 'a file directly in the app folder'),
    ('/apps/MCP/sub/file', 'XT', 'Zap-3: a folder not from the layout — deletion only'),
    ('/apps/MCP/fpga/x', 'XT', '"fpga" is not FPGA: no writing'),
    # Zap-3, one-off: /doom, /decoders — deletion only, nested ones too
    ('/doom', 'XT', 'Zap-3 one-off'),
    ('/doom/doom1.wad', 'XT', 'Zap-3 one-off'),
    ('/decoders', 'XT', 'Zap-3 one-off'),
    ('/decoders/chips', 'XT', 'Zap-3 one-off, nested folder'),
    ('/decoders/chips/lcd_pcf8574.chip', 'XT', 'Zap-3 one-off, nested file'),
    ('/decoders/chips/a/b/c.chip', 'XT', 'nested at any depth'),
    # Zap-4: loader temporary file
    ('/DPOSMCP.BIN.new', 'WX', 'Zap-4 temporary file'),
    ('/dposmcp.bin.new', 'WX', 'the same in another case (FatFs: the same file)'),
]

# (path, why) — all four operations are forbidden on any channel
FORBIDDEN = [
    # loader file (M-1): replacement only via LOADER_UPDATE
    ('/DPOSMCP.BIN', 'loader file'),
    ('/dposmcp.bin', 'loader file, case'),
    ('/DPOSMCP.BIN.', 'trailing dot (FatFs drops it -> loader file)'),
    ('/DPOSMCP.BIN ', 'trailing space'),
    ('/DPOSMCP.BIN.NEW.', 'trailing dot'),
    ('/DPOSMC~1.BIN', 'short name'),
    ('/DPOSMCP.BIN.new/x', 'inside the temporary file'),
    ('/apps/MCP/../../DPOSMCP.BIN', 'escape via ..'),
    ('/apps/../DPOSMCP.BIN', 'escape via ..'),
    # .iso
    ('/update.iso', '.iso in the root'),
    ('/UPDATE.ISO', '.iso, case'),
    ('/apps/MCP/x.iso', '.iso inside an app'),
    ('/apps/MCP/x.IsO', '.iso, mixed case'),
    ('/apps/MCP/a.iso.new', '.iso in the middle'),
    ('/apps/MCP/FPGA/x.iso', '.iso among FPGA designs'),
    ('/doom/x.iso', '.iso in /doom'),
    ('/apps/X.ISO/APP.INF', '.iso in a folder name'),
    # escaping the folder
    ('/apps/MCP/..', '..'),
    ('/apps/MCP/../OTHER/APP.BIN', '.. into another folder'),
    ('/apps/MCP/./APP.BIN', '.'),
    ('/apps/..', '..'),
    ('/apps/MCP/FPGA/../../x', '..'),
    ('/doom/../DPOSMCP.BIN', '.. out of /doom'),
    ('/decoders/../apps', '.. out of /decoders'),
    ('/..', '..'),
    ('/.', '.'),
    # spelling
    ('/apps//MCP/APP.INF', '//'),
    ('/apps/MCP//APP.INF', '//'),
    ('/apps/MCP/', 'trailing /'),
    ('/doom/', 'trailing /'),
    ('/apps/MCP/APP.INF.', 'trailing dot'),
    ('/apps/MCP/APP.INF ', 'trailing space'),
    ('/apps/MCP/A PP.INF', 'space'),
    ('/apps/MCP/x:y', ':'),
    ('/apps/MCP\\APP.INF', '\\'),
    ('/apps/MCP/APP~1.INF', '~'),
    ('/apps/MCP/caf\xe9', 'byte >= 0x80'),
    ('/apps/MCP/a\x01b', 'control byte'),
    ('/apps/MCP/a*b', '*'),
    ('/apps/MCP/' + 'a' * 49, 'name 49 characters'),
    ('apps/MCP/APP.INF', 'no leading /'),
    ('', 'empty'),
    ('/', 'root'),
    # the root, /apps itself, app folder names not per rule 2.1
    ('/apps', '/apps itself'),
    ('/APPS/MCP/APP.INF', '"APPS" is not the layout'),
    ('/apps/mcp/APP.INF', 'folder name in lowercase'),
    ('/apps/Mcp', 'folder name in mixed case'),
    ('/apps/ABCDEFGHI/APP.INF', 'folder name 9 characters'),
    ('/apps/MC-P/APP.INF', '"-" in the folder name'),
    ('/apps/MC.P/APP.INF', '"." in the folder name'),
    ('/apps/MCP.BIN', 'a file directly in /apps (old layout)'),
    ('/apps/BARE.BIN', 'old app'),
    ('/x', 'a file in the root'),
    ('/NEW.BIN', 'a file in the root'),
    ('/DPOSMCP.new', 'a similar name in the root'),
    ('/DPOSMCP.BIN.new2', 'a similar name in the root'),
    # old layout and stock firmware folders
    ('/fpga', 'old folder'),
    ('/fpga/0000C2DA.bin', 'old FPGA design'),
    ('/cal', 'old folder'),
    ('/cal/12C00002940046207911891C202E12D0_0000C2DA.cal', 'old calibration'),
    ('/Screenshots', 'stock'),
    ('/Screenshots/1.bmp', 'stock'),
    ('/Waveform/1.wav', 'stock'),
    ('/Captures/data.cap', 'stock'),
    ('/LOADER', 'rejected "two copies" layout'),
    ('/LOADER/NEW.BIN', 'rejected layout'),
    # /doom, /decoders — exact names
    ('/DOOM/doom1.wad', '"DOOM" is not that entry (exact name)'),
    ('/doomx', 'a similar name'),
    ('/doom1.wad', 'a similar name'),
    ('/decoders2/x', 'a similar name'),
]

# Writing (W) is forbidden, the rest is as in ALLOWED (cross-check below)
WRITE_FORBIDDEN_INSIDE = [
    ('/apps/MCP/TMP/x', 'another (any) TMP/: writing is only by the app itself, Zap-5'),
    ('/apps/OTHER/TMP/state.bin', "another app's TMP/"),
    ('/apps/MCP/tmp/x', 'TMP/ in another case is the same folder'),
    ('/apps/MCP/Tmp/x', 'the same'),
    ('/apps/MCP/TMP', 'a file named TMP'),
    ('/apps/MCP/tmp', 'a file named tmp'),
    ('/apps/MCP/FPGA', 'a file named FPGA'),
    ('/apps/MCP/cal', 'a file named cal'),
    ('/apps/MCP/CAL/sub/x.cal', 'deeper than CAL/'),
    ('/apps/MCP/FPGA/a/b', 'deeper than FPGA/'),
    ('/apps/MCP/a/b', 'a folder not from the layout'),
    ('/doom/doom1.wad', '/doom — deletion only'),
    ('/decoders/chips/new.chip', '/decoders — deletion only'),
]

MKDIR_FORBIDDEN = [
    ('/apps', '/apps itself'),
    ('/apps/MCP/fpga', 'not FPGA'),
    ('/apps/MCP/tmp', 'not TMP'),
    ('/apps/MCP/OTHER', 'not from the layout'),
    ('/apps/MCP/FPGA/sub', 'deeper'),
    ('/apps/MCP/TMP/sub', 'deeper than TMP/'),
    ('/doom/new', '/doom — deletion only'),
    ('/decoders', '/decoders — deletion only'),
    ('/DPOSMCP.BIN.new', 'loader temporary file — not a folder'),
    ('/fpga', 'old'),
    ('/LOADER', 'root'),
]


def cases():
    out = []
    for p, ops, why in ALLOWED:
        for o in 'WDXT':
            out.append((p, o, o in ops, why))
    for p, why in FORBIDDEN:
        for o in 'WDXT':
            out.append((p, o, False, why))
    return out


@pytest.fixture(scope='module')
def d():
    return M.LdrDisk()


@pytest.mark.parametrize('path,op,ok,why', cases())
def test_usb(d, path, op, ok, why):
    assert bool(d.path_ok(OPS[op], path, M.CH_USB)) == ok, (path, op, why)


def doom_like(path):
    """/doom/…, /decoders/… (exact first-level names): not over Wi-Fi (Wi-Fi column of the admission table)."""
    first = path.split('/')[1] if path.startswith('/') and len(path) > 1 else ''
    return first in ('doom', 'decoders')


@pytest.mark.parametrize('path,op,ok,why', cases())
def test_wifi_same_as_usb_except_doom(d, path, op, ok, why):
    """L4-A (Wi-Fi column of the admission table): over Wi-Fi — the same rules as over USB, except /doom, /decoders (not there).
    (L3: the loader had no Wi-Fi — every operation was refused.)"""
    want = ok and not doom_like(path)
    assert bool(d.path_ok(OPS[op], path, M.CH_WIFI)) == want, (path, op, why)


@pytest.mark.parametrize('path,op,ok,why', cases())
def test_unknown_channel_refused(d, path, op, ok, why):
    """There is no channel other than USB and Wi-Fi — every operation on every path is refused."""
    assert d.path_ok(OPS[op], path, 2) == 0 and d.path_ok(OPS[op], path, 0xff) == 0, (path, op)


@pytest.mark.parametrize('path,why', WRITE_FORBIDDEN_INSIDE)
def test_write_forbidden(d, path, why):
    for ch in (M.CH_USB, M.CH_WIFI):
        assert d.path_ok(W, path, ch) == 0, (path, why)


@pytest.mark.parametrize('path,why', MKDIR_FORBIDDEN)
def test_mkdir_forbidden(d, path, why):
    for ch in (M.CH_USB, M.CH_WIFI):
        assert d.path_ok(D, path, ch) == 0, (path, why)


def test_tables_consistent():
    """WRITE_FORBIDDEN_INSIDE paths from ALLOWED do not allow W by themselves (guard against contradicting tables)."""
    allowed = {p: ops for p, ops, _ in ALLOWED}
    for p, _ in WRITE_FORBIDDEN_INSIDE:
        assert 'W' not in allowed.get(p, '')


# ------------------------------------------------------------------ FILE_RENAME (M-1; mandatory cases of the app layout spec)
RENAME = [
    ('/apps/MCP/APP.BIN.new', '/apps/MCP/APP.BIN', 2, 'firmware: copy only of a valid app'),
    ('/apps/MCP/APP.INF.new', '/apps/MCP/APP.INF', 1, ''),
    ('/apps/MCP/FPGA/0000C401.FPG.new', '/apps/MCP/FPGA/0000C401.FPG', 1, ''),
    ('/apps/MCP/CAL/x.cal.new', '/apps/MCP/CAL/x.cal', 1, 'Zap-2'),
    # replacing the loader without confirmation is refused (per channel — below)
    ('/DPOSMCP.BIN.new', '/DPOSMCP.BIN', 0, 'M-1'),
    ('/apps/MCP/APP.BIN', '/DPOSMCP.BIN', 0, 'M-1'),
    ('/apps/MCP/x', '/DPOSMCP.BIN.new', 0, 'M-1: not into the temporary one'),
    ('/DPOSMCP.BIN', '/apps/MCP/x', 0, 'M-1'),
    ('/DPOSMCP.BIN.new', '/apps/MCP/x', 0, 'M-1'),
    ('/apps/MCP/x', '/apps/MCP/../../DPOSMCP.BIN', 0, '..'),
    ('/apps/MCP/x', '/dposmcp.bin', 0, 'case'),
    ('/apps/MCP/x', '/DPOSMCP.BIN.', 0, 'trailing dot'),
    # .iso
    ('/apps/MCP/x', '/update.iso', 0, '.iso'),
    ('/apps/MCP/x', '/apps/MCP/update.iso', 0, '.iso'),
    # TMP/
    ('/apps/MCP/x', '/apps/MCP/TMP/x', 0, 'not into TMP/'),
    ('/apps/MCP/TMP/x', '/apps/MCP/x', 0, 'not out of TMP/ (the source must pass the write check)'),
    ('/apps/MCP/x', '/apps/OTHER/TMP/x', 0, "into another app's TMP/"),
    # /doom, /decoders, other
    ('/doom/doom1.wad', '/apps/MCP/doom1.wad', 0, '/doom — deletion only'),
    ('/apps/MCP/x', '/doom/x', 0, ''),
    ('/apps/MCP/x', '/Screenshots/x', 0, 'stock'),
    ('/fpga/0000C2DA.bin', '/apps/MCP/FPGA/0000C2DA.FPG', 0, 'old layout'),
    ('/apps/MCP/x', '/apps/MCP/x', 0, 'the same file'),
    ('/apps/MCP/x', '/apps/MCP/X', 0, 'the same file, case'),
]


@pytest.mark.parametrize('src,dst,how,why', RENAME)
def test_rename(d, src, dst, how, why):
    assert d.rename_ok(src, dst, M.CH_USB) == how, (src, dst, why)
    assert d.rename_ok(src, dst, M.CH_WIFI) == how, (src, dst, why)      # L4-A: over Wi-Fi — the same


# ------------------------------------------------------------------ mandatory cases of the app layout spec as commands (USB)
def P(p):
    return p.encode('latin-1') + b'\0'


@pytest.fixture
def app_dev(dev):
    """The "clean" L1-A disk and the folder /apps/MCP with FPGA/, CAL/, TMP/ (MKDIR via loader commands)."""
    for p in ('/apps/MCP', '/apps/MCP/FPGA', '/apps/MCP/CAL', '/apps/MCP/TMP', '/apps/OTHER', '/apps/OTHER/TMP'):
        st, _, text, _ = dev.cmd(M.C_MKDIR, P(p))
        assert st == M.OK, (p, text)
    return dev


def test_loader_replacement_without_confirmation_refused(app_dev):
    """Replacing the loader without confirmation — via every write command (over USB; there is no Wi-Fi channel — path_ok above)."""
    dev = app_dev
    old = dev.loader()
    for st, _, text, _ in dev.write_file(M.LDR_NEW, b'x' * 100):
        assert st == M.OK, text
    reqs = [
        (M.C_FILE_RENAME, P(M.LDR_NEW) + P(M.LDR_FILE)),
        (M.C_FILE_WRITE, b'\0\0\0\0\x01' + P(M.LDR_FILE) + b'xx'),
        (M.C_FILE_DELETE, P(M.LDR_FILE)),
        (M.C_FILE_DELETE, P(M.LDR_FILE) + b'\x01'),
        (M.C_MKDIR, P(M.LDR_FILE)),
        (M.C_FILE_WRITE, b'\0\0\0\0\x01' + P('/apps/MCP/../../DPOSMCP.BIN') + b'xx'),
    ]
    for code, pl in reqs:
        st = dev.cmd(code, pl)[0]
        assert st == M.E_RANGE, hex(code)
    assert dev.loader() == old


def test_iso_never_created(app_dev):
    for p in ('/update.iso', '/apps/MCP/a.iso', '/apps/MCP/a.ISO.new'):
        st = app_dev.cmd(M.C_FILE_WRITE, b'\0\0\0\0\x01' + P(p) + b'data')[0]
        assert st == M.E_RANGE
        assert not app_dev.exists(p)
    st = app_dev.cmd(M.C_MKDIR, P('/apps/MCP/x.iso'))[0]
    assert st == M.E_RANGE


def test_dotdot_refused(app_dev):
    for p in ('/apps/MCP/../x', '/apps/MCP/../../x', '/apps/MCP/FPGA/../../OTHER/APP.INF'):
        assert app_dev.cmd(M.C_FILE_WRITE, b'\0\0\0\0\x01' + P(p) + b'd')[0] == M.E_RANGE
        assert app_dev.cmd(M.C_FILE_DELETE, P(p))[0] == M.E_RANGE
    assert not app_dev.exists('/x') and not app_dev.exists('/apps/x')


def test_foreign_tmp_refused(app_dev):
    """The "another app's TMP/ folder" case: a PC command (the loader) does not write into any TMP/ (Zap-5 — only the app itself)."""
    for p in ('/apps/OTHER/TMP/x', '/apps/MCP/TMP/x', '/apps/MCP/tmp/x'):
        assert app_dev.cmd(M.C_FILE_WRITE, b'\0\0\0\0\x01' + P(p) + b'd')[0] == M.E_RANGE
        assert not app_dev.exists(p)
    assert app_dev.cmd(M.C_MKDIR, P('/apps/OTHER/TMP/sub'))[0] == M.E_RANGE


def test_old_layout_refused(app_dev):
    """/fpga, /cal, /apps/*.BIN of the old layout are no longer allowed."""
    dev = app_dev
    for p in ('/fpga/0000C2DA.bin', '/cal/x.cal', '/apps/NEW.BIN.new'):
        assert dev.cmd(M.C_FILE_WRITE, b'\0\0\0\0\x01' + P(p) + b'd')[0] == M.E_RANGE
    for p in ('/fpga', '/cal', '/apps'):
        assert dev.cmd(M.C_MKDIR, P(p))[0] == M.E_RANGE
