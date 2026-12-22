"""L3-A: app folders, APP.INF, ICON.565, states, APP_LIST, APP_START, the launch state machine — the real src/ldr_apps.c
on the L0-B disk model (host/l3a). Scenarios from the app-folder spec ("intact, no descriptor, with broken firmware, with extra keys, with a descriptor
longer than the limit") and the L3 part of the protocol spec. The ESP module, identification and the 0x006C lock are stubs with preset outcomes (there is no
FPGA design model until C1, R-40): the order of the state machine actions is checked, not the FPGA design.
Run: .venv/bin/python -m pytest mcpscope/loader/tests -q --basetemp ~/dpos-data/scratch/mcpscope/L3/pytest-a
"""
import os
import struct
import sys
import zlib

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appsmodel as A  # noqa: E402

OK, E_BAD_LEN, E_BAD_ARG, E_BUSY, E_STATE = 0, 2, 4, 7, 8
FW = A.make_fw(8192, load=0x43800000, entry=0x40)
ICON = bytes(range(256)) * 18                                    # 4 608 bytes
D1 = A.make_design(0x0000C401, 4096)
D2 = A.make_design(0x0000C402, 3072)
SID = (0x11111111, 0x22222222, 0x33333333, 0x44444444)
SIDS = ''.join('%08X' % w for w in SID)


def inf(**kw):
    lines = ['format=1', 'name=MCP SCOPE', 'text=Oscilloscope for MCP', 'version=1.0', 'firmware=APP.BIN']
    over = kw.pop('lines', None)
    if over is not None:
        lines = over
    body = '\n'.join(lines) + '\n'
    return body + kw.pop('extra', '')


def whole_inf(designs=True, icon=True, extra=''):
    t = inf() + A.sumline('APP.BIN', FW)
    if icon:
        t += 'icon=ICON.565\n' + A.sumline('ICON.565', ICON)
    if designs:
        t += 'design.FAST=FPGA/0000C401.FPG\ndesign.STREAM=FPGA/0000C402.FPG\ndesign_default=FAST\n'
        t += A.sumline('FPGA/0000C401.FPG', D1) + A.sumline('FPGA/0000C402.FPG', D2)
    return t + extra


@pytest.fixture
def d():
    disk = A.AppsDisk()
    disk.new(65536)
    disk.mkfs()
    assert disk.mount() == 0
    disk.mkdir('/apps')
    disk.reset()
    disk.set_batt(7)
    disk.set_now(1000)
    return disk


def install(d, folder, inf_text=None, fw=FW, icon=ICON, designs=True, files=None):
    base = '/apps/' + folder
    d.mkdir(base)
    if fw is not None:
        d.put(base + '/APP.BIN', fw)
    if icon is not None:
        d.put(base + '/ICON.565', icon)
    if designs:
        d.mkdir(base + '/FPGA')
        d.put(base + '/FPGA/0000C401.FPG', D1)
        d.put(base + '/FPGA/0000C402.FPG', D2)
    for p, data in (files or {}).items():
        if '/' in p:
            d.mkdir(base + '/' + p.rsplit('/', 1)[0])
        d.put(base + '/' + p, data)
    if inf_text is not None:
        d.put(base + '/APP.INF', inf_text.encode('latin-1') if isinstance(inf_text, str) else inf_text)


def start(d, folder, kind=''):
    p = folder.encode() + b'\0' + (kind.encode() + b'\0' if kind else b'')
    return d.acmd(A.C_APP_START, p)


def bootinfo(d):
    return d.ram(A.LBI_ADDR, 512)


# ---------------------------------------------------------------- set of folders
def test_whole_app(d):
    install(d, 'MCP', whole_inf())
    g = d.get('MCP')
    assert g['state'] == A.AS_OK and g['flags'] & A.AF_ICON and g['n_designs'] == 2 and g['ds'] == [0, 0]
    assert d.menu() == ['MCP'] and d.icon('MCP') == ICON
    st, items = d.app_list()
    assert st == 0 and len(items) == 2 and items[0]['flags'] == 1 and items[0]['path'] == ''
    it = items[1]
    assert (it['name'], it['path'], it['state'], it['reason'], it['icon']) == ('MCP SCOPE', '/apps/MCP', 0, 0, 1)
    assert it['text'] == 'Oscilloscope for MCP' and it['version'] == '1.0'
    assert it['designs'] == ['FAST', 'STREAM'] and it['default'] == 'FAST'


def test_without_description(d):
    install(d, 'HALF', None)
    g = d.get('HALF')
    assert g['state'] == A.AS_NO_INF and d.menu() == ['HALF']       # 2.6.0: shown as a blocked row "Not fully installed"
    it = d.app_list()[1][1]
    assert it['state'] == 2 and it['name'] == 'HALF' and it['path'] == '/apps/HALF'


@pytest.mark.parametrize('how,reason,code', [
    ('flip', 'firmware checksum does not match', 4),
    ('short', 'firmware length does not match', 3),
    ('missing', 'firmware file missing', 2),
    ('header', 'firmware header not valid', 5),
    ('wordsum', 'firmware word sum does not match', 5),
])
def test_broken_firmware(d, how, reason, code):
    fw, listed = bytearray(FW), FW
    if how == 'flip':
        fw[100] ^= 1
    elif how == 'short':
        fw = fw[:-4]
    elif how == 'header':
        struct.pack_into('<I', fw, 4, 3)          # hdr_version 3
        listed = bytes(fw)
    elif how == 'wordsum':
        fw[200] ^= 0x10                           # body changed, the word sum in the header is unchanged; sum. — over the new file
        listed = bytes(fw)
    t = inf() + A.sumline('APP.BIN', listed)
    install(d, 'BAD', t, fw=None if how == 'missing' else bytes(fw), icon=None, designs=False)
    g = d.get('BAD')
    assert g['state'] == A.AS_DAMAGED and g['reason'] == reason
    assert d.menu() == ['BAD']                    # a damaged one is shown with the reason
    it = d.app_list()[1][1]
    assert it['state'] == 3 and it['reason'] == code
    st, _, text, det = start(d, 'BAD')
    assert st == E_STATE and det == A.AL_NOT_WHOLE and reason in text
    assert d.launch('BAD') == A.AL_NOT_WHOLE and d.jumped() is None


def test_extra_keys_and_comments(d):
    t = '# comment line\n' + whole_inf(extra='future.key=whatever\n#x=y\nanother=1\nsum.OTHER.BIN=1,00000000\n')
    install(d, 'XK', t)
    assert d.get('XK')['state'] == A.AS_OK


def test_description_longer_than_limit(d):
    install(d, 'LONG', inf(lines=['format=1', 'name=N', 'text=' + 'x' * 61, 'version=1', 'firmware=APP.BIN'])
            + A.sumline('APP.BIN', FW), icon=None, designs=False)
    g = d.get('LONG')
    assert g['state'] == A.AS_DAMAGED and 'text longer than 60' in g['reason']


def test_text_exactly_60_ok(d):
    install(d, 'T60', inf(lines=['format=1', 'name=N', 'text=' + 'x' * 60, 'version=1', 'firmware=APP.BIN'])
            + A.sumline('APP.BIN', FW), icon=None, designs=False)
    assert d.get('T60')['state'] == A.AS_OK


def test_app_inf_longer_than_2048(d):
    t = whole_inf(designs=False, icon=False)
    t += '#' + 'p' * (2049 - len(t) - 2) + '\n'
    assert len(t) == 2049
    install(d, 'BIG', t, icon=None, designs=False)
    assert d.get('BIG')['reason'] == 'APP.INF longer than 2048 bytes'
    t2 = t[:2047] + '\n'
    install(d, 'B2K', t2, icon=None, designs=False)
    assert d.get('B2K')['state'] == A.AS_OK


# ---------------------------------------------------------------- APP.INF parsing (buffer)
BASE = ['format=1', 'name=N', 'text=t', 'version=1', 'firmware=APP.BIN', 'sum.APP.BIN=10,0000ABCD']


def P(d, lines, end='\n'):
    return d.parse(end.join(lines) + end)


def test_parse_base_ok(d):
    assert P(d, BASE)[0] == 0
    assert d.parse('\r\n'.join(BASE) + '\r\n')[0] == 0          # CR before LF is allowed
    assert d.parse('\n'.join(BASE))[0] == 0                     # last line without LF (interpretation P-2)


@pytest.mark.parametrize('key', ['format', 'name', 'text', 'version', 'firmware', 'sum.APP.BIN'])
def test_parse_missing_required(d, key):
    r, why, _ = P(d, [l for l in BASE if not l.startswith(key + '=')])
    assert r == -1 and 'missing key' in why


@pytest.mark.parametrize('lines,frag', [
    (BASE + ['name=M'], 'key given twice'),
    (['format=2'] + BASE[1:], 'format is not 1'),
    (BASE + [''], "line without '='"),                          # empty line (interpretation P-2)
    (BASE + ['noequals'], "line without '='"),
    (BASE + ['=v'], 'empty key'),
    (BASE + ['x=a\tb'], 'outside 0x20..0x7E'),
    (BASE + ['x=a\rb'], 'outside 0x20..0x7E'),
    (BASE + ['x=\xe9'], 'outside 0x20..0x7E'),
    (BASE[:1] + ['name=' + 'n' * 32] + BASE[2:], 'bad value of name'),
    (BASE[:1] + ['name='] + BASE[2:], 'bad value of name'),
    (BASE[:3] + ['version=' + '1' * 17] + BASE[4:], 'bad value of version'),
    (BASE[:3] + ['version='] + BASE[4:], 'bad value of version'),   # required key — an empty value is not acceptable
    (BASE[:2] + ['text='] + BASE[3:], 'bad value of text'),
    (BASE[:4] + ['firmware=../APP.BIN', 'sum.../APP.BIN=1,00000000'], 'bad value of firmware'),
    (BASE[:4] + ['firmware=A/APP.BIN', 'sum.A/APP.BIN=1,00000000'], 'bad value of firmware'),
    (BASE[:4] + ['firmware=APP.iso', 'sum.APP.iso=1,00000000'], 'bad value of firmware'),
    (BASE[:5] + ['sum.APP.BIN=10,ABCD'], 'bad value of sum.'),
    (BASE[:5] + ['sum.APP.BIN=,0000ABCD'], 'bad value of sum.'),
    (BASE[:5] + ['sum.APP.BIN=4294967296,0000ABCD'], 'bad value of sum.'),
    (BASE[:5] + ['sum.APP.BIN=10,0000ABCG'], 'bad value of sum.'),
    (BASE + ['cal=maybe'], 'bad value of cal'),
    (BASE + ['tmp=2'], 'bad value of tmp'),
    (BASE + ['icon=ICON.565'], 'missing key sum.ICON.565'),     # the icon sum is required
    (BASE + ['design.FAST=FPGA/0000C401.FPG', 'sum.FPGA/0000C401.FPG=1,00000000'], 'missing key design_default'),
    (BASE + ['design_default=FAST'], 'design_default names no design'),
    (BASE + ['design.FAST=FPGA/C401.FPG', 'design_default=FAST'], 'bad value of design.'),
    (BASE + ['design.FAST=../X/0000C401.FPG', 'design_default=FAST'], 'bad value of design.'),
    (BASE + ['design.FAST=FPGA//0000C401.FPG', 'design_default=FAST'], 'bad value of design.'),
    (BASE + ['design.fast=FPGA/0000C401.FPG', 'design_default=fast'], 'bad design kind'),
    (BASE + ['design.=FPGA/0000C401.FPG'], 'bad design kind'),
    (BASE + ['design.FAST=FPGA/0000C401.FPG', 'design.FAST=FPGA/0000C402.FPG', 'design_default=FAST'], 'twice'),
    (BASE + ['design.FAST=FPGA/0000C401.FPG', 'design_default=FAST'], 'missing key sum.FPGA/0000C401.FPG'),
])
def test_parse_damaged(d, lines, frag):
    r, why, _ = P(d, lines)
    assert r == -1 and frag in why, why


def test_parse_designs_limit(d):
    ds = ['design.K%d=F/0000000%d.FPG' % (i, i) for i in range(9)] + ['design_default=K0']
    ds += ['sum.F/0000000%d.FPG=1,00000000' % i for i in range(9)]
    assert 'more than 8 designs' in P(d, BASE + ds)[1]
    r, why, nd = P(d, BASE + [x for x in ds if 'K8' not in x and '08.FPG' not in x])
    assert r == 0 and nd == 8, why


def test_parse_line_number_in_reason(d):
    assert P(d, BASE[:2] + ['bad line'] + BASE[2:])[1].endswith('line 3')


# ---------------------------------------------------------------- names and order
def test_names_and_order(d):
    for f in ('ZED', 'ABC', 'M_1'):
        install(d, f, whole_inf(designs=False, icon=False), icon=None, designs=False)
    install(d, 'lower', whole_inf(designs=False, icon=False), icon=None, designs=False)
    install(d, 'NINECHARS', whole_inf(designs=False, icon=False), icon=None, designs=False)
    d.put('/apps/FILE.BIN', FW)
    assert d.menu() == ['ABC', 'M_1', 'ZED']
    items = d.app_list()[1]
    names = [(i['path'], i['state']) for i in items[1:]]
    assert ('/apps/FILE.BIN', 4) in names and ('/apps/NINECHARS', 4) in names
    assert [p for p, s in names if s == 0] == ['/apps/ABC', '/apps/M_1', '/apps/ZED']


def test_no_apps_folder(d):
    d.unlink('/apps')
    assert d.menu() == [] and len(d.app_list()[1]) == 1


# ---------------------------------------------------------------- icon
@pytest.mark.parametrize('icon', [ICON[:-2], ICON + b'xx', None])
def test_icon_wrong_or_missing_is_not_damage(d, icon):
    t = inf() + A.sumline('APP.BIN', FW) + 'icon=ICON.565\n' + A.sumline('ICON.565', icon or ICON)
    install(d, 'IC', t, icon=icon, designs=False)
    g = d.get('IC')
    assert g['state'] == A.AS_OK and not g['flags'] & A.AF_ICON


def test_icon_sum_mismatch_no_icon(d):
    t = inf() + A.sumline('APP.BIN', FW) + 'icon=ICON.565\n' + A.sumline('ICON.565', bytes(4608))
    install(d, 'IC', t, designs=False)
    g = d.get('IC')
    assert g['state'] == A.AS_OK and not g['flags'] & A.AF_ICON


# ---------------------------------------------------------------- FPGA design unavailable
def test_design_unavailable(d):
    install(d, 'MCP', whole_inf())
    d.unlink('/apps/MCP/FPGA/0000C402.FPG')
    g = d.get('MCP')
    assert g['state'] == A.AS_OK and g['ds'] == [A.DS_OK, A.DS_MISSING]
    it = d.app_list()[1][1]
    assert it['state'] == 1 and it['reason'] == 6
    st, _, text, det = start(d, 'MCP', 'STREAM')
    assert st == E_STATE and det == A.AL_DESIGN_FILE and 'design file missing' in text
    d.put('/apps/MCP/FPGA/0000C402.FPG', D2[:-1])
    assert d.get('MCP')['ds'] == [A.DS_OK, A.DS_LEN]
    d.put('/apps/MCP/FPGA/0000C402.FPG', bytes(len(D2)))
    assert d.get('MCP')['ds'] == [A.DS_OK, A.DS_CRC]
    assert start(d, 'MCP', 'FAST')[0] == OK                      # another FPGA design is available


# ---------------------------------------------------------------- launch
def check_bi(d, folder, kind, reason=1):
    bi = bootinfo(d)
    magic, contract, size, crc = struct.unpack_from('<4I', bi)
    assert (magic, contract, size) == (0x31494244, 1, 512) and crc == zlib.crc32(bi[16:]) & 0xffffffff
    assert bi[16:32].rstrip(b'\0') == b'mcpscope-ldr3' and struct.unpack_from('<I', bi, 32)[0] == reason
    flags = struct.unpack_from('<I', bi, 44)[0]
    app = struct.unpack_from('<4I', bi, 48)
    assert app == (0x43800000, len(FW) - 64, 0x40, struct.unpack_from('<I', FW, 20)[0])
    assert bi[68:116].rstrip(b'\0') == ('/apps/%s/APP.BIN' % folder).encode()
    assert bi[272:288].rstrip(b'\0') == folder.encode() and bi[288:304].rstrip(b'\0') == kind.encode()
    assert struct.unpack_from('<4I', bi, 168) == SID
    assert flags & (1 << 7) and flags & (1 << 6)
    return bi, flags


def test_launch_without_design(d):
    install(d, 'NOD', whole_inf(designs=False), designs=False)
    d.launch('NOD')
    assert d.jumped() == 0x43800000 + 0x40
    assert d.ram(0x43800000, len(FW) - 64) == FW[64:]
    bi, flags = check_bi(d, 'NOD', '')
    assert not flags & 3 and struct.unpack_from('<I', bi, 116)[0] == 0
    assert struct.unpack_from('<I', bi, 316)[0] == 4            # LBI_L3_NO_CAL
    assert not any(x in d.log() for x in ('T', 'A', 'D', 'C', 'K9', 'Kst', 'L+', 'L-'))   # without an FPGA design the bus is not touched


def test_launch_loads_design_stock_running(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_STOCK)
    d.launch('MCP')
    lg = d.log()
    assert d.jumped() is not None, d.msg()
    assert lg.index('B+') < lg.index('T') < lg.index('A') < lg.index('Kst') < lg.index('D') < lg.index('J')
    assert lg[lg.index('A') - 1] == 'B+'                          # battery once more before ARM
    assert 'L+' not in lg                                         # no lock is written for the stock FPGA design
    bi, flags = check_bi(d, 'MCP', 'FAST')
    assert flags & 3 == 3 and struct.unpack_from('<I', bi, 116)[0] == 0xC401
    assert struct.unpack_from('<2I', bi, 128) == (len(D1), A.crc(D1))
    assert d.ram(0x43200000, len(D1)) == D1


def test_launch_s9_other_build_locks_before_load(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC499)
    d.launch('MCP', 'STREAM')
    lg = d.log()
    assert d.jumped() is not None, d.msg()
    assert lg.index('K9') < lg.index('L+') < lg.index('D')
    i = lg.index('D')
    assert 'C' in lg[i:] and lg.index('L-', i) > lg.index('C', i)    # step 12, then 13
    check_bi(d, 'MCP', 'STREAM')
    assert d.lock_on() == 0


def test_launch_design_already_running(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC401)
    d.launch('MCP')
    lg = d.log()
    assert d.jumped() is not None and 'T' not in lg and 'D' not in lg and 'L+' not in lg
    bi, flags = check_bi(d, 'MCP', 'FAST')
    assert flags & 3 == 2 and bi[148:150] == b'S9'


def test_unknown_design_no_load(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_UNKNOWN)
    assert d.launch('MCP') == A.AL_LOCK
    lg = d.log()
    assert 'D' not in lg and 'L+' not in lg and d.jumped() is None and 'not known' in d.msg()


def test_lock_not_read_back(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC499, lock_set=-1, lock_clear=0)
    assert d.launch('MCP') == A.AL_LOCK
    lg = d.log()
    assert 'D' not in lg and 'L-' in lg and not d.lock_pending()


def test_lock_not_read_back_and_not_cleared_blocks_starts(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC499, lock_set=-1, lock_clear=-1)
    assert d.launch('MCP') == A.AL_LOCK and d.lock_pending()
    st, _, text, det = start(d, 'MCP')
    assert st == E_STATE and det == A.AL_LOCK_PENDING
    assert d.app_list()[0] == 5
    st, _, text, det = d.acmd(A.C_APP_START, b'\0')            # "Standard" is refused too (review decision, item 1)
    assert st == E_STATE and det == A.AL_LOCK_PENDING and 'Standard refused' in text
    assert d.L.l3a_std_request() == 0
    d.design(kind=A.AK_S9, running=0xC499, lock_set=0, lock_clear=0)
    assert d.lock_poll(5000) == 1 and not d.lock_pending()
    assert d.acmd(A.C_APP_START, b'\0')[0] == OK       # afterwards "Standard" is accepted, a second APP_START gets "busy"
    assert start(d, 'MCP')[0] == E_BUSY


@pytest.mark.parametrize('lv,frag', [(4, 'battery 40%: FPGA design load needs >= 50%'), (0xFF, 'battery not measured')])
def test_battery_below_5_no_load(d, lv, frag):
    install(d, 'MCP', whole_inf())
    d.set_batt(lv)
    assert d.launch('MCP') == A.AL_BATT
    lg = d.log()
    assert not any(x in lg for x in ('T', 'A', 'D', 'L+')) and frag in d.msg()


@pytest.mark.parametrize('mode,s9,code,pending,unlock', [
    (A.E_SILENT, False, A.AL_ESP, False, False),
    (A.E_SEND_SILENT, False, A.AL_ESP, False, False),
    (A.E_SEND_REFUSE, False, A.AL_ESP, False, False),
    (A.E_ARM_SILENT, True, A.AL_ESP, False, False),
    (A.E_LOAD_REFUSE, True, A.AL_ESP, False, True),
    (A.E_LOAD_BUSY, True, A.AL_ESP, False, True),
    (A.E_LOAD_SILENT, True, A.AL_ESP, True, False),
    (A.E_LOAD_SILENT, False, A.AL_ESP, False, False),
    (A.E_LOAD_FAILED, True, A.AL_ESP, False, True),
    (A.E_LOAD_HANG, True, A.AL_ESP, True, False),
    (A.E_KEY_HELD, True, A.AL_KEY_HELD, True, False),   # L4-B: the FPGA design loaded, pin 6 is not held — the key is pressed
])
def test_esp_failures(d, mode, s9, code, pending, unlock):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9 if s9 else A.AK_STOCK, running=0xC499 if s9 else 0)
    d.esp(mode)
    assert d.launch('MCP') == code, d.msg()
    lg = d.log()
    assert d.jumped() is None and bool(d.lock_pending()) == pending
    if not s9:
        assert 'L+' not in lg
    if 'L+' in lg and unlock:
        assert lg.index('L-') > lg.index('L+')
    if mode in (A.E_SILENT, A.E_SEND_SILENT, A.E_SEND_REFUSE, A.E_ARM_SILENT):
        assert 'D' not in lg and 'L+' not in lg                   # without ARM — neither lock nor LOAD


def test_wrong_design_after_load(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_STOCK, after_load=0xC4FF)
    assert d.launch('MCP') == A.AL_IDENT and d.jumped() is None


def test_design_file_changed_before_launch(d):
    install(d, 'MCP', whole_inf())
    assert start(d, 'MCP')[0] == OK
    d.put('/apps/MCP/FPGA/0000C401.FPG', bytes(len(D1)))         # replaced after the APP_START reply
    assert d.run_pending() == A.AL_DESIGN_FILE and d.jumped() is None
    assert 'T' not in d.log()


# ---------------------------------------------------------------- calibrations
def test_calibrations_both(d):
    cd, cs = b'D' * 100, b'S' * 61
    install(d, 'MCP', whole_inf(extra='cal=required\n'),
            files={'CAL/%s_DEVICE.cal' % SIDS: cd, 'CAL/%s_0000C401.cal' % SIDS: cs})
    d.design(kind=A.AK_S9, running=0xC401)
    d.launch('MCP')
    assert d.jumped() is not None, d.msg()
    bi, flags = check_bi(d, 'MCP', 'FAST')
    assert flags & 4
    dev = struct.unpack_from('<2I', bi, 304)
    des = struct.unpack_from('<2I', bi, 156)
    assert dev == (0x43701000, 100) and des == (0x43701000 + 100, 61)
    assert struct.unpack_from('<I', bi, 312)[0] == A.crc(cd) and struct.unpack_from('<I', bi, 164)[0] == A.crc(cs)
    assert struct.unpack_from('<I', bi, 316)[0] == 1 | 2 | 8
    assert d.ram(0x43701000, 161) == cd + cs


@pytest.mark.parametrize('have', ['none', 'device', 'design'])
def test_cal_required_missing(d, have):
    files = {}
    if have == 'device':
        files['CAL/%s_DEVICE.cal' % SIDS] = b'D'
    if have == 'design':
        files['CAL/%s_0000C401.cal' % SIDS] = b'S'
    install(d, 'MCP', whole_inf(extra='cal=required\n'), files=files)
    d.design(kind=A.AK_S9, running=0xC401)
    assert d.launch('MCP') == A.AL_CAL and d.jumped() is None


def test_cal_optional_missing_marked(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC401)
    d.launch('MCP')
    bi, _ = check_bi(d, 'MCP', 'FAST')
    assert struct.unpack_from('<I', bi, 316)[0] == 4


def test_cal_empty_file_refused(d):
    install(d, 'MCP', whole_inf(), files={'CAL/%s_DEVICE.cal' % SIDS: b''})
    d.design(kind=A.AK_S9, running=0xC401)
    assert d.launch('MCP') == A.AL_CAL


# ---------------------------------------------------------------- commands
def test_app_start_command_and_busy(d):
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_S9, running=0xC401)
    st, out, text, _ = start(d, 'MCP', 'STREAM')
    assert st == OK and out == b''
    # while a launch is accepted — writes and a second APP_START get "busy", LOADER_UPDATE is refused with "busy" (Cond-5)
    st, _, text, _ = d.acmd(0x0502, struct.pack('<IB', 0, 1) + b'/apps/MCP/X.TXT\0abc')
    assert st == E_BUSY
    assert start(d, 'MCP')[0] == E_BUSY
    st, _, _, det = d.acmd(0x0520)
    assert st == E_BUSY and det == 2
    assert d.acmd(0x0501, struct.pack('<II', 0, 16) + b'/apps/MCP/APP.INF\0')[0] == OK   # reading is allowed
    assert d.app_list()[0] == 0
    d.design(kind=A.AK_S9, running=0xC499)
    d.run_pending()
    assert d.jumped() is not None, d.msg()
    check_bi(d, 'MCP', 'STREAM', reason=2)


@pytest.mark.parametrize('payload,status', [
    (b'', E_BAD_LEN), (b'MCP', E_BAD_ARG), (b'MCP\0FAST', E_BAD_ARG), (b'NOPE\0', E_BAD_ARG),
    (b'MCP\0SLOW\0', E_BAD_ARG), (b'\0FAST\0', E_BAD_ARG), (b'A' * 49 + b'\0', E_BAD_ARG),
    (b'MCP\0FAST\0\0', E_BAD_ARG), (b'MCP\0FAST\0x', E_BAD_ARG), (b'\0\0', E_BAD_ARG),   # extra bytes after the kind — refused
])
def test_app_start_bad_payloads(d, payload, status):
    install(d, 'MCP', whole_inf())
    assert d.acmd(A.C_APP_START, payload)[0] == status


def test_app_start_standard(d):
    assert d.acmd(A.C_APP_START, b'\0')[0] == OK and d.L.l3a_std_request() == 1


def test_app_start_no_designs_with_kind(d):
    install(d, 'NOD', whole_inf(designs=False), designs=False)
    st, _, text, det = start(d, 'NOD', 'FAST')
    assert st == E_BAD_ARG and det == A.AL_NO_KIND and 'no designs' in text


def test_factory_mode(d):
    install(d, 'MCP', whole_inf())
    d.set_mode(1)
    assert start(d, 'MCP')[0] == E_STATE
    assert d.acmd(A.C_APP_LIST)[0] == OK and d.app_list()[0] == 1


def test_menu_rebuilds_after_write_then_app_list(d):
    """Review L3-C return 1, item 1: the installer writes a folder and finishes with APP_LIST — the menu (loader.c via apps_menu_need)
    must be rebuilt: both after the APP_LIST scan and after "disk changed" once it has been quiet for 1 s."""
    install(d, 'MCP', whole_inf())
    built = d.L.l3a_scans()                                      # the menu was built from this scan
    assert d.L.l3a_menu_need(built, 1000, 0) == 0
    st = d.acmd(0x0502, struct.pack('<IB', 0, 1) + b'/apps/MCP/X.TXT\0abc')[0]
    assert st == OK and d.L.l3a_dirty() == 1
    assert d.L.l3a_menu_need(built, 1500, 0) == 0               # the disk has not gone quiet yet, no scan happened
    d.app_list()                                                 # the installer finishes with APP_LIST
    assert d.L.l3a_menu_need(built, 1500, 0) == 1               # a scan happened — rebuild the menu
    assert d.L.l3a_menu_need(d.L.l3a_scans(), 2100, 0) == 2      # the disk went quiet — reread (dirty is not cleared by APP_LIST)
    assert d.L.l3a_menu_need(d.L.l3a_scans(), 2100, 1) == 0      # not while a question is on screen


def test_loader_update_refused_after_standard_accepted(d):
    """Review L3-C return 1, item 2: after an accepted APP_START "" and until the switch to stock mode, LOADER_UPDATE and writes get
    "busy"."""
    assert d.acmd(A.C_APP_START, b'\0')[0] == OK
    st, _, _, det = d.acmd(0x0520)
    assert st == E_BUSY and det == 2
    assert d.acmd(0x0502, struct.pack('<IB', 0, 1) + b'/apps/X.TXT\0abc')[0] == E_BUSY
    assert d.acmd(A.C_APP_START, b'\0')[0] == E_BUSY


def test_launch_never_writes_disk(d):
    """The loader writes nothing to the disk when it launches an app."""
    install(d, 'MCP', whole_inf(), files={'CAL/%s_DEVICE.cal' % SIDS: b'D' * 10})
    d.design(kind=A.AK_STOCK)
    d.journal_start()
    d.app_list()
    start(d, 'MCP')
    d.run_pending()
    d.journal_stop()
    assert d.jumped() is not None and d.journal_len() == 0


def test_menu_builds_after_power_cut_at_every_sector_write(d):
    """Power cut on the disk model: installing a folder in the specified order (APP.INF last); after each sector write
    a snapshot is taken: the menu is built, the neighbouring app is intact, the new one is absent / "no descriptor" / intact (not "damaged"
    because of partially written firmware while APP.INF is not written). Writes are done by the model's FatFs (the loader write functions are
    task L3-B); the menu side is checked."""
    install(d, 'OLD', whole_inf())
    d.journal_start()
    d.mkdir('/apps/NEW')
    d.put('/apps/NEW/APP.BIN', FW)
    d.put('/apps/NEW/ICON.565', ICON)
    d.mkdir('/apps/NEW/FPGA')
    d.put('/apps/NEW/FPGA/0000C401.FPG', D1)
    d.put('/apps/NEW/FPGA/0000C402.FPG', D2)
    d.put('/apps/NEW/APP.INF', whole_inf().encode())
    d.journal_stop()
    n = d.journal_len()
    assert n > 10
    seen = set()
    for k in range(n + 1):
        d.goto(k)
        assert d.mount() == 0
        assert d.get('OLD')['state'] == A.AS_OK
        g = d.get('NEW')
        st = None if g is None else g['state']
        assert st in (None, A.AS_NO_INF, A.AS_OK, A.AS_DAMAGED), (k, g)
        if st == A.AS_DAMAGED:                    # only when APP.INF is not fully written (the last writes)
            assert g['reason'].startswith('APP.INF'), (k, g)
        seen.add(st)
        assert 'OLD' in d.menu()
    assert st == A.AS_OK and None in seen and A.AS_NO_INF in seen


@pytest.mark.parametrize('via', [1, 2])
@pytest.mark.parametrize('how', ['screen', 'pc'])
def test_write_during_design_load_is_busy(d, via, how):
    """L3-C item 1: writing a file during an app launch and FPGA design load gets "busy" both via files_gate (L3-B,
    ldr_other_busy) and via apps_busy_gate (proto_cmd); after the launch is refused the flag is cleared and writes go through again."""
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_STOCK)
    d.esp(A.E_LOAD_REFUSE)
    d.L.l3a_probe(via)
    if how == 'screen':
        assert d.launch('MCP') == A.AL_ESP
    else:
        assert start(d, 'MCP')[0] == OK
        assert d.run_pending() == A.AL_ESP
    assert d.L.l3a_probe_st() == E_BUSY
    assert d.L.l3a_other_busy() == 0
    st = d.acmd(0x0502, struct.pack('<IB', 0, 1) + b'/apps/MCP/X.TXT\0abc')[0]
    assert st == OK
