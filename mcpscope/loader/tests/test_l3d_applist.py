"""L3-D item 2: APP_LIST layout — the reply of the real src/ldr_apps.c (L3-A host build, command via l3a_cmd like
proto_cmd) is parsed by the installer parser mcpscope/tools/l3/applist.py (L3-V); field by field it is checked:
  (a) against the L3-A parser appsmodel.parse_app_list of the same bytes (two independent layout implementations);
  (b) against what the loader knows about the folder after the scan (struct app_info via l3a_get: state, name, icon, number of
      FPGA designs, the state of each FPGA design, reason);
  (c) against what is expected from how the folder set was built (table below, without the loader).
Set: intact with an icon and two FPGA designs, without icon and without FPGA designs, long name/text/version (31/60/16), eight FPGA designs,
icon of the wrong length, FPGA design unavailable, no descriptor, descriptor not parseable, no firmware, length, CRC, header,
folder not following the name rule (lowercase, 9 chars), a file in /apps."""
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appsmodel as AM  # noqa: E402
from mcpscope.tools.l3 import applist as AL  # noqa: E402

FW = AM.make_fw(8192, load=0x43800000, entry=0x40, name='APP')
ICON = bytes(range(256)) * 18
D = {i: AM.make_design(0x0000C400 + i, 2048 + 64 * i) for i in range(1, 9)}
LONG_NAME, LONG_TEXT, LONG_VER = 'N' * 30 + 'x', 'T' * 59 + 'y', 'V' * 15 + 'z'


def inf(name='App', text='text', version='1.0', fw=FW, icon=None, designs=(), default=None, extra=''):
    t = 'format=1\nname=%s\ntext=%s\nversion=%s\nfirmware=APP.BIN\n' % (name, text, version) + AM.sumline('APP.BIN', fw)
    if icon is not None:
        t += 'icon=ICON.565\n' + AM.sumline('ICON.565', icon)
    for kind, i in designs:
        t += 'design.%s=FPGA/0000C4%02X.FPG\n' % (kind, i) + AM.sumline('FPGA/0000C4%02X.FPG' % i, D[i])
    if designs:
        t += 'design_default=%s\n' % (default or designs[0][0])
    return t + extra


def bad_header_fw():
    b = bytearray(FW)
    struct.pack_into('<I', b, 8, 0x40000000)             # load address outside 0x43800000…0x43FF0000
    return bytes(b)


# folder → (files, expected: state, reason, icon, name, text, version, designs, default)
FW_SHORT = FW[:-4]
FW_OTHER = FW[:-4] + bytes([FW[-4] ^ 1]) + FW[-3:]
CASES = {
    'A_WHOLE': ({'APP.BIN': FW, 'ICON.565': ICON, 'FPGA/0000C401.FPG': D[1], 'FPGA/0000C402.FPG': D[2],
                 'APP.INF': inf('Scope', 'two designs', '2.1', icon=ICON, designs=(('FAST', 1), ('STREAM', 2)),
                                default='STREAM')},
                (0, 0, 1, 'Scope', 'two designs', '2.1', ['FAST', 'STREAM'], 'STREAM')),
    'B_PLAIN': ({'APP.BIN': FW, 'APP.INF': inf('Plain', 'no icon no designs', '1')},
                (0, 0, 0, 'Plain', 'no icon no designs', '1', [], '')),
    'C_LONG': ({'APP.BIN': FW, 'ICON.565': ICON, 'APP.INF': inf(LONG_NAME, LONG_TEXT, LONG_VER, icon=ICON)},
               (0, 0, 1, LONG_NAME, LONG_TEXT, LONG_VER, [], '')),
    'D_EIGHT': ({'APP.BIN': FW, **{'FPGA/0000C4%02X.FPG' % i: D[i] for i in range(1, 9)},
                 'APP.INF': inf('Eight', 'eight designs', '8', designs=tuple(('K%d' % i, i) for i in range(1, 9)),
                                default='K5')},
                (0, 0, 0, 'Eight', 'eight designs', '8', ['K%d' % i for i in range(1, 9)], 'K5')),
    'E_ICON': ({'APP.BIN': FW, 'ICON.565': ICON[:4600], 'APP.INF': inf('Icon short', 't', '1', icon=ICON[:4600])},
                  (0, 0, 0, 'Icon short', 't', '1', [], '')),
    'F_NODES': ({'APP.BIN': FW, 'FPGA/0000C401.FPG': D[1],
                 'APP.INF': inf('No design', 't', '1', designs=(('FAST', 1), ('STREAM', 2)))},
                (1, 6, 0, 'No design', 't', '1', ['FAST', 'STREAM'], 'FAST')),
    'G_NOINF': ({'APP.BIN': FW}, (2, 0, 0, 'G_NOINF', '', '', [], '')),
    'H_BADINF': ({'APP.BIN': FW, 'APP.INF': 'format=1\nname=x\n'}, (3, 1, 0, None, '', '', [], '')),
    'I_NOFW': ({'APP.INF': inf('No fw')}, (3, 2, 0, None, '', '', [], '')),
    'J_FWLEN': ({'APP.BIN': FW_SHORT, 'APP.INF': inf('Fw len')}, (3, 3, 0, None, '', '', [], '')),
    'K_FWCRC': ({'APP.BIN': FW_OTHER, 'APP.INF': inf('Fw crc')}, (3, 4, 0, None, '', '', [], '')),
    'L_FWHDR': ({'APP.BIN': bad_header_fw(), 'APP.INF': inf('Fw hdr', fw=bad_header_fw())},
                (3, 5, 0, None, '', '', [], '')),
    'lower': ({'APP.BIN': FW, 'APP.INF': inf('Lower')}, (4, 0, 0, 'lower', '', '', [], '')),
    'TOO_LONG9': ({'APP.BIN': FW, 'APP.INF': inf('Nine')}, (4, 0, 0, 'TOO_LONG9', '', '', [], '')),   # 9 chars
}
STRAY = 'STRAY.BIN'                                      # a file, not a folder → "not an app"


@pytest.fixture(scope='module')
def disk():
    d = AM.AppsDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    for folder, (files, _) in CASES.items():
        base = '/apps/' + folder
        d.mkdir(base)
        for p, data in files.items():
            if '/' in p:
                d.mkdir(base + '/' + p.rsplit('/', 1)[0])
            d.put(base + '/' + p, data.encode() if isinstance(data, str) else data)
    d.put('/apps/' + STRAY, b'x' * 100)
    d.reset()
    d.set_batt(7)
    d.set_now(1000)
    return d


@pytest.fixture(scope='module')
def answer(disk):
    st, raw, text, _ = disk.acmd(AM.C_APP_LIST)
    assert st == 0, text
    return raw


def test_two_parsers_agree(answer):
    s1, inst = AL.parse(answer)
    s2, ldr = AM.parse_app_list(answer)
    assert s1 == s2 == 0 and len(inst) == len(ldr) == len(CASES) + 2      # + Standard + file STRAY.BIN
    for a, b in zip(inst, ldr):
        assert (a.flags, a.name, a.path, a.state, a.reason, int(a.icon), a.text, a.version, list(a.designs),
                a.default) == (b['flags'], b['name'], b['path'], b['state'], b['reason'], b['icon'], b['text'],
                               b['version'], b['designs'], b['default'])
    assert AL.pack(inst, s1) == answer                  # and back: the installer layout gives the same bytes


def test_order_and_standard(answer):
    _, items = AL.parse(answer)
    assert items[0].flags == 1 and items[0].name == 'Standard' and items[0].path == ''
    folders = [it.folder for it in items[1:]]
    assert folders == sorted(list(CASES) + [STRAY], key=lambda s: s.encode())


@pytest.mark.parametrize('folder', sorted(CASES))
def test_item_matches_expected_and_loader(disk, answer, folder):
    _, items = AL.parse(answer)
    it = {i.folder: i for i in items[1:]}[folder]
    state, reason, icon, name, text, version, designs, default = CASES[folder][1]
    # (c) expected by construction
    assert (it.state, it.reason, int(it.icon), it.text, it.version, list(it.designs), it.default) == \
        (state, reason, icon, text, version, designs, default)
    assert it.path == '/apps/' + folder and it.flags == 0
    if name is not None:
        assert it.name == name
    # (b) what the loader knows (struct app_info after the scan)
    g = disk.get(folder)
    assert g is not None
    as_to_state = {AM.AS_OK: 1 if any(s != AM.DS_OK for s in g['ds']) else 0, AM.AS_NO_INF: 2, AM.AS_DAMAGED: 3,
                   AM.AS_OTHER: 4}
    assert it.state == as_to_state[g['state']]
    assert it.name == (g['name'] or folder)
    assert int(it.icon) == (1 if g['flags'] & AM.AF_ICON else 0)
    if g['state'] == AM.AS_OK:
        assert len(it.designs) == g['n_designs'] and it.default == (it.designs[g['dflt']] if g['dflt'] != 0xFF else '')
    if g['state'] == AM.AS_DAMAGED:
        assert g['reason'] and it.reason in (1, 2, 3, 4, 5)


def test_stray_file(answer):
    _, items = AL.parse(answer)
    it = {i.folder: i for i in items[1:]}[STRAY]
    assert (it.state, it.reason, it.icon, it.name, it.designs) == (4, 0, False, STRAY, ())
