"""L3-V: path admission on the PC and in the fake loader, APP.INF parsing and app folder states, APP_LIST layout."""
import struct

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import applist as AL
from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.l3 import guard as G
from mcpscope.tools.l3.tests.common import firmware, new_fake

ISO = '.' + 'iso'


def wr(p):
    return struct.pack('<IB', 0, 1) + p.encode('latin-1') + b'\0' + b'x'


def pp(p):
    return p.encode('latin-1') + b'\0'


APP_OK = ['/apps/MCP/APP.INF', '/apps/MCP/APP.BIN.new', '/apps/MCP/FPGA', '/apps/MCP/FPGA/0000C401.FPG',
          '/apps/MCP/CAL/%s_0000C401.cal' % ('0' * 32), '/apps/MCP/TMP/x.dat']
APP_BAD = ['/apps', '/apps/', '/apps/MCP2/APP.INF', '/apps/OTHER/TMP/x', '/apps/mcp/APP.INF', '/apps/MCP/../OTHER/x',
           '/apps/MCP/..', '/apps/MCP/./x', '/apps//MCP/x', '/apps/MCP/a' + ISO, '/apps/MCP/A' + ISO.upper(), '/apps/MCP/a:b',
           '/apps/MCP/a\\b', '/apps/MCP/a~1', '/apps/MCP/x ', '/apps/MCP/x.', '/apps/MCP/a b', '/apps/MCP/\xe9',
           '/DPOSMCP.BIN', '/DPOSMCP.BIN.new', '/', '', 'apps/MCP/x', '/Screenshots/a.bmp', '/doom/doom1.wad', '/decoders/x',
           '/apps/MCP/' + 'a' * 49, '/apps/MCP/' + '/'.join(['d'] * 70), '/fpga/0000C2DA.bin', '/cal/x.cal', '/boot' + ISO,
           '/apps/MCP' + ISO, '/apps/MCP/x\x00y']


FOREIGN = ('/apps/MCP2/APP.INF', '/apps/OTHER/TMP/x')


@pytest.mark.parametrize('p', APP_OK)
def test_app_policy_allows(p):
    pol = G.AppPolicy('MCP')
    assert pol.check('write', p) is None and FK.admit('write', p) is None
    assert pol.check('delete', p) is None and FK.admit('delete', p) is None


@pytest.mark.parametrize('p', APP_BAD)
def test_app_policy_refuses(p):
    pol = G.AppPolicy('MCP')
    for op in ('write', 'delete', 'mkdir'):
        if p == '/doom/doom1.wad' and op == 'delete':
            continue
        if p == '/decoders/x' and op == 'delete':
            continue
        assert pol.check(op, p) is not None, (op, p)
        if p not in FOREIGN:                              # the loader does not know which app is "its own": the installer cuts off another app's folder
            assert FK.admit(op, p) is not None, (op, p)


def test_app_folder_itself_only_mkdir_delete():
    pol = G.AppPolicy('MCP')
    assert pol.check('mkdir', '/apps/MCP') is None and pol.check('delete', '/apps/MCP') is None
    assert pol.check('write', '/apps/MCP') is not None and FK.admit('write', '/apps/MCP') is not None


def test_policy_name_rules():
    for bad in ('mcp', 'TOOLONGNAME', '', 'A B', '..', 'A/B'):
        with pytest.raises(ValueError):
            G.AppPolicy(bad)


ONESHOT_OK = ['/doom', '/doom/doom1.wad', '/decoders', '/decoders/chips', '/decoders/chips/ina219.chip', '/DOOM/DOOM1.WAD']
ONESHOT_BAD = ['/apps/MCP/x', '/DPOSMCP.BIN', '/', '/doomx/a', '/decoders/../apps/x', '/decoders/chips/..', '/doom/a' + ISO,
               '/doom//a', '/Screenshots/a']


@pytest.mark.parametrize('p', ONESHOT_OK)
def test_oneshot_delete_only(p):
    pol = G.OneShotPolicy()
    assert pol.check('delete', p) is None and FK.admit('delete', p) is None
    for op in ('write', 'mkdir'):                      # no write and no create
        assert pol.check(op, p) is not None and FK.admit(op, p) is not None


@pytest.mark.parametrize('p', ONESHOT_BAD)
def test_oneshot_refuses_elsewhere(p):
    assert G.OneShotPolicy().check('delete', p) is not None


def test_guarded_link_blocks_commands_and_paths():
    fake = new_fake()
    g = G.GuardedLink(fake, G.AppPolicy('MCP'))
    for cmd in (L.REBOOT, L.USB_MODE, L.LOADER_UPDATE, L.LOADER_UPDATE_STAT, 0x0F10, 0x0530, 0x0511):
        with pytest.raises(G.GuardRefused):
            g.request(cmd, b'')
    with pytest.raises(G.GuardRefused):
        g.request(L.FILE_WRITE, wr('/DPOSMCP.BIN'))
    with pytest.raises(G.GuardRefused):
        g.request(L.FILE_RENAME, pp('/apps/MCP/a') + pp('/DPOSMCP.BIN'))
    with pytest.raises(G.GuardRefused):
        g.request(L.FILE_RENAME, pp('/apps/OTH/a') + pp('/apps/MCP/a'))
    with pytest.raises(G.GuardRefused):
        g.request(L.FILE_DELETE, pp('/apps/MCP/../../DPOSMCP.BIN'))
    with pytest.raises(G.GuardRefused):
        g.request(L.MKDIR, pp('/apps/OTH'))
    assert fake.n == 0                                      # nothing reached the device


def test_fake_loader_itself_refuses_bad_paths():
    fake = new_fake()
    for cmd, pl in ((L.FILE_WRITE, wr('/DPOSMCP.BIN.new')), (L.FILE_DELETE, pp('/DPOSMCP.BIN')), (L.MKDIR, pp('/apps')),
                    (L.FILE_WRITE, wr('/apps/MCP/a' + ISO)), (L.FILE_WRITE, wr('/doom/new')), (L.MKDIR, pp('/doom/x'))):
        with pytest.raises(L.DeviceError) as e:
            fake.request(cmd, pl)
        assert e.value.status == L.E_RANGE
    assert fake.writes == []


# ---------------------------------------------------------------- APP.INF
def inf(**over):
    fw = firmware(1)
    d = dict(name='MCP scope', text='Oscilloscope', version='1.0', firmware='APP.BIN', files={'APP.BIN': fw})
    d.update(over)
    return A.build(**d), fw


def test_parse_ok_and_unknown_keys_comments_crlf():
    raw, _ = inf(extra=['future.key=1', '# comment'])
    a = A.parse(raw)
    assert a.name == 'MCP scope' and a.sums['APP.BIN'][0] > 0
    assert A.parse(raw.replace(b'\n', b'\r\n')).firmware == 'APP.BIN'


@pytest.mark.parametrize('mut', [
    lambda r: r.replace(b'format=1', b'format=2'),
    lambda r: r.replace(b'name=MCP scope\n', b''),
    lambda r: r.replace(b'name=MCP scope', b'name=' + b'x' * 32),
    lambda r: r.replace(b'text=Oscilloscope', b'text=' + b'x' * 61),
    lambda r: r.replace(b'version=1.0', b'version=' + b'1' * 17),
    lambda r: r.replace(b'firmware=APP.BIN', b'firmware=../APP.BIN'),
    lambda r: r + b'\x01\n',
    lambda r: r + b'k=\xc3\xa9\n',
    lambda r: r + b'x' * 3000,
    lambda r: r + b'format=1\n',
    lambda r: r.replace(b'sum.APP.BIN=', b'sum.OTHER=').replace(b'APP.BIN', b'APP.BIN'),
    lambda r: r + b'design.FAST=FPGA/0000C401.FPG\n',
    lambda r: r + b'tmp=2\n',
    lambda r: r + b'cal=maybe\n',
    lambda r: r + b'line without equal\n',
])
def test_parse_refuses(mut):
    raw, _ = inf()
    with pytest.raises(A.InfError):
        A.parse(mut(raw))


def folder(files, name='/apps/T1'):
    return A.classify(lambda p: files.get(p), lambda p: False, name)


def whole_files(extra_design=True):
    fw = firmware(3)
    des = firmware(4, 2000)
    icon = bytes(A.ICON_SIZE)
    fl = {'APP.BIN': fw, 'ICON.565': icon, 'FPGA/0000C401.FPG': des}
    raw = A.build('T', 'text', '1', 'APP.BIN', fl, icon='ICON.565', designs={'FAST': 'FPGA/0000C401.FPG'}, default='FAST')
    return {'/apps/T1/APP.INF': raw, '/apps/T1/APP.BIN': fw, '/apps/T1/ICON.565': icon, '/apps/T1/FPGA/0000C401.FPG': des}


def test_states_s4_2_4():
    f = whole_files()
    assert folder(f)[0] == A.WHOLE and folder(f)[3] is True
    g = dict(f)
    del g['/apps/T1/APP.INF']
    assert folder(g)[0] == A.NOT_FINISHED
    g = dict(f)
    g['/apps/T1/APP.INF'] = b'garbage'
    assert folder(g)[:2] == (A.DAMAGED, A.R_INF)
    g = dict(f)
    del g['/apps/T1/APP.BIN']
    assert folder(g)[:2] == (A.DAMAGED, A.R_FW_MISSING)
    g = dict(f)
    g['/apps/T1/APP.BIN'] = f['/apps/T1/APP.BIN'][:-4]
    assert folder(g)[:2] == (A.DAMAGED, A.R_FW_LEN)
    g = dict(f)
    b = bytearray(f['/apps/T1/APP.BIN'])
    b[-1] ^= 1
    g['/apps/T1/APP.BIN'] = bytes(b)
    assert folder(g)[:2] == (A.DAMAGED, A.R_FW_CRC)
    g = dict(f)
    del g['/apps/T1/FPGA/0000C401.FPG']
    assert folder(g)[:2] == (A.DESIGN_MISSING, A.R_DESIGN)
    g = dict(f)
    del g['/apps/T1/ICON.565']                           # the icon is optional for a whole app
    assert folder(g)[0] == A.WHOLE and folder(g)[3] is False
    assert A.classify(lambda p: None, lambda p: False, '/apps/lower')[0] == A.NOT_APP
    assert A.classify(lambda p: None, lambda p: False, '/apps/TOOLONGNAME')[0] == A.NOT_APP


def test_inf_longer_than_limit_is_damaged():
    f = whole_files()
    f['/apps/T1/APP.INF'] += b'# ' + b'x' * 2100 + b'\n'
    assert folder(f)[:2] == (A.DAMAGED, A.R_INF)


def test_applist_roundtrip():
    items = [AL.Item('Standard', '', 0, flags=1),
             AL.Item('MCP scope', '/apps/MCP', 1, 6, True, 'short', '1.0', ['FAST', 'STREAM'], 'FAST'),
             AL.Item('T9', '/apps/T9', 2)]
    st, got = AL.parse(AL.pack(items, 3))
    assert st == 3 and [(i.name, i.path, i.state, i.reason, i.icon, i.designs, i.default) for i in got] == [
        (i.name, i.path, i.state, i.reason, i.icon, i.designs, i.default) for i in items]
    assert got[1].folder == 'MCP'
    with pytest.raises(ValueError):
        AL.parse(AL.pack(items)[:-3])
    with pytest.raises(ValueError):
        AL.parse(AL.pack(items) + b'\0')
