"""L3-V: APP.INF parsing by the installer matches the loader rules (L3-A, 14 rules; `ldr_apps.c`).
The loader verdicts ("damaged" / "parses") are taken from the text of those rules; the installer must not be more lenient."""
import struct

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3.tests.common import firmware, new_fake

FW = firmware(1, 3000)
ICON = bytes(A.ICON_SIZE)
DES = b'd' * 1500
FILES = {'APP.BIN': FW, 'ICON.565': ICON, 'FPGA/0000C401.FPG': DES}
GOOD = A.build('Name', 'Text', '1.0', 'APP.BIN', FILES, icon='ICON.565', designs={'FAST': 'FPGA/0000C401.FPG'}, default='FAST')


def sub(a, b):
    assert a.encode() in GOOD, a
    return GOOD.replace(a.encode(), b.encode(), 1)


def drop(prefix):
    return b''.join(l for l in GOOD.splitlines(True) if not l.startswith(prefix.encode()))


SUM_FW = [l for l in GOOD.decode().splitlines() if l.startswith('sum.APP.BIN')][0]
# (loader rule no., description, loader: damaged?)
CASES = [
    (0, 'valid', GOOD, False),
    (0, 'valid, CRLF', GOOD.replace(b'\n', b'\r\n'), False),
    (0, 'valid without final newline', GOOD.rstrip(b'\n'), False),
    (0, 'valid without icon', drop('icon=') .replace(b'sum.ICON.565', b'#sum.ICON.565'), False),
    (1, 'exactly 2048', GOOD + b'#' + b'x' * (2048 - len(GOOD) - 2) + b'\n', False),
    (1, '2049', GOOD + b'#' + b'x' * (2049 - len(GOOD) - 2) + b'\n', True),
    (2, 'CR not before LF', sub('name=Name', 'name=Na\rme'), True),
    (2, 'CR at end of file without LF', GOOD.rstrip(b'\n') + b'\r', True),
    (3, 'byte 0x80', GOOD + b'k=\x80\n', True),
    (3, 'byte 0x1f in a comment', GOOD + b'#\x1f\n', True),
    (3, 'TAB', sub('text=Text', 'text=Te\txt'), True),
    (4, 'comment', GOOD + b'# any = thing\n', False),
    (5, 'empty line', GOOD + b'\n', True),
    (5, 'empty line in the middle', sub('text=', '\ntext='), True),
    (5, 'line without =', GOOD + b'abc\n', True),
    (5, 'empty key', GOOD + b'=v\n', True),
    (5, 'value with = and spaces', sub('text=Text', 'text= a = b '), False),
    (6, 'unknown key', GOOD + b'future=1\n', False),
    (6, 'repeated name', GOOD + b'name=Other\n', True),
    (6, 'repeated design.FAST', GOOD + b'design.FAST=FPGA/0000C401.FPG\n', True),
    (7, 'format=2', sub('format=1', 'format=2'), True),
    (7, 'no format', drop('format='), True),
    (7, 'format=01', sub('format=1', 'format=01'), True),
    (8, 'name 31', sub('name=Name', 'name=' + 'n' * 31), False),
    (8, 'name 32', sub('name=Name', 'name=' + 'n' * 32), True),
    (8, 'name empty', sub('name=Name', 'name='), True),
    (8, 'text 60', sub('text=Text', 'text=' + 't' * 60), False),
    (8, 'text 61', sub('text=Text', 'text=' + 't' * 61), True),
    (8, 'text empty', sub('text=Text', 'text='), True),
    (8, 'no text', drop('text='), True),
    (8, 'version 16', sub('version=1.0', 'version=' + 'v' * 16), False),
    (8, 'version 17', sub('version=1.0', 'version=' + 'v' * 17), True),
    (8, 'version empty', sub('version=1.0', 'version='), True),
    (8, 'no version', drop('version='), True),
    (9, 'firmware with "/"', sub('firmware=APP.BIN', 'firmware=X/APP.BIN'), True),
    (9, 'firmware empty', sub('firmware=APP.BIN', 'firmware='), True),
    (9, 'firmware with a trailing dot', sub('firmware=APP.BIN', 'firmware=APP.'), True),
    (9, 'firmware with a space', sub('firmware=APP.BIN', 'firmware=A B'), True),
    (9, 'firmware 49 characters', sub('firmware=APP.BIN', 'firmware=' + 'a' * 49), True),
    (9, 'firmware .ISO', sub('firmware=APP.BIN', 'firmware=a.ISO'), True),
    (9, 'no firmware', drop('firmware='), True),
    (9, 'icon with "/"', sub('icon=ICON.565', 'icon=a/b'), True),
    (10, 'cal=required', GOOD + b'cal=required\n', False),
    (10, 'cal=maybe', GOOD + b'cal=maybe\n', True),
    (10, 'tmp=1', GOOD + b'tmp=1\n', False),
    (10, 'tmp=2', GOOD + b'tmp=2\n', True),
    (11, 'kind in lower case', sub('design.FAST', 'design.fast').replace(b'design_default=FAST', b'design_default=fast'), True),
    (11, 'kind 16 characters', sub('design.FAST', 'design.' + 'A' * 16).replace(b'design_default=FAST', b'design_default=' + b'A' * 16), True),
    (11, 'kind 15 characters', sub('design.FAST', 'design.' + 'A' * 15).replace(b'design_default=FAST', b'design_default=' + b'A' * 15), False),
    (11, 'design file not .FPG', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=FPGA/0000C401.BIN'), True),
    (11, 'build number not 8 hex', sub('0000C401.FPG', '0000C4.FPG'), True),
    (11, 'extension .fpg', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=FPGA/0000C401.fpg').replace(b'sum.FPGA/0000C401.FPG', b'sum.FPGA/0000C401.fpg'), False),
    (11, 'path with ..', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=../0000C401.FPG'), True),
    (11, 'path with //', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=FPGA//0000C401.FPG'), True),
    (11, 'path with leading /', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=/FPGA/0000C401.FPG'), True),
    (11, 'path with a trailing dot in a component', sub('design.FAST=FPGA/0000C401.FPG', 'design.FAST=FPGA./0000C401.FPG'), True),
    (12, 'designs without design_default', drop('design_default='), True),
    (12, 'design_default not among the designs', sub('design_default=FAST', 'design_default=SLOW'), True),
    (12, 'design_default without designs', drop('design.').replace(b'sum.FPGA/0000C401.FPG', b'#'), True),
    (13, 'no firmware sum', drop('sum.APP.BIN'), True),
    (13, 'no design sum', drop('sum.FPGA'), True),
    (13, 'no icon sum', drop('sum.ICON'), True),
    (13, 'CRC 7 digits', GOOD.replace(b',', b',', 1)[:0] + sub(SUM_FW.split(',')[1], SUM_FW.split(',')[1][:-1]), True),
    (13, 'CRC not hex', sub(SUM_FW.split(',')[1], 'ZZZZZZZZ'), True),
    (13, 'length > 4294967295', sub(SUM_FW.split('=')[1], '4294967296,' + SUM_FW.split(',')[1]), True),
    (13, 'length 4294967295', sub(SUM_FW.split('=')[1], '4294967295,' + SUM_FW.split(',')[1]), False),
    (13, 'CRC in lower case', sub(SUM_FW.split(',')[1], SUM_FW.split(',')[1].lower()), False),
]


# loader 2.5.0, kind=stock-patch (rule 15: `ldr_stockpatch.c` sp_parse)
SP = ('format=1\nkind=stock-patch\nname=N\ntext=T\nversion=1\nbase=612320,7BC98F3D\npatch=PATCH.DAT\n'
      'sum.PATCH.DAT=1056,2144DF1C\n').encode()
BLOB = b'blob.0=B0.DAT\nsum.B0.DAT=36,00000000\n'
CASES += [
    (15, 'stock-patch valid', SP, False),
    (15, 'stock-patch with a block', SP + BLOB, False),
    (15, 'kind=app without firmware', SP.replace(b'kind=stock-patch', b'kind=app'), True),
    (15, 'unknown kind', GOOD + b'kind=other\n', True),
    (15, 'kind=app', GOOD + b'kind=app\n', False),
    (15, 'no base', SP.replace(b'base=612320,7BC98F3D\n', b''), True),
    (15, 'base CRC 7 hex', SP.replace(b'7BC98F3D', b'7BC98F3'), True),
    (15, 'base length not a multiple of 4', SP.replace(b'612320', b'612321'), True),
    (15, 'base length over staging', SP.replace(b'612320', b'1048580'), True),
    (15, 'no patch', SP.replace(b'patch=PATCH.DAT\n', b''), True),
    (15, 'no sum of patch', SP.replace(b'sum.PATCH', b'#'), True),
    (15, 'firmware', SP + b'firmware=APP.BIN\n', True),
    (15, 'design', SP + b'design.FAST=FPGA/0000C401.FPG\n', True),
    (15, 'design_default', SP + b'design_default=FAST\n', True),
    (15, 'cal=optional', SP + b'cal=optional\n', True),
    (15, 'tmp=0', SP + b'tmp=0\n', True),
    (15, 'blob gap', SP + BLOB.replace(b'blob.0', b'blob.1'), True),
    (15, 'blob.4', SP + b'blob.4=B0.DAT\n', True),
    (15, 'blob without sum', SP + b'blob.0=B0.DAT\n', True),
]


@pytest.mark.parametrize('rule,why,raw,damaged', CASES, ids=['%d-%s' % (c[0], c[1]) for c in CASES])
def test_installer_agrees_with_loader_rules(rule, why, raw, damaged):
    try:
        A.parse(raw)
        got = False
    except A.InfError:
        got = True
    assert got == damaged, '%s: loader %s, installer %s' % (why, damaged, got)


def test_more_than_8_designs_damaged():
    files = {'APP.BIN': FW}
    des = {}
    for i in range(9):
        rel = 'FPGA/0000C4%02X.FPG' % i
        files[rel] = DES
        des['K%d' % i] = rel
    with pytest.raises(A.InfError):
        A.build('N', 't', '1', 'APP.BIN', files, designs=des, default='K0')
    del des['K8']
    assert A.parse(A.build('N', 't', '1', 'APP.BIN', files, designs=des, default='K0')).designs


def test_build_never_produces_what_loader_calls_damaged():
    with pytest.raises(A.InfError):
        A.build('', 't', '1', 'APP.BIN', FILES)
    with pytest.raises(A.InfError):
        A.build('N', '', '1', 'APP.BIN', FILES)
    with pytest.raises(A.InfError):
        A.build('N', 't', '', 'APP.BIN', FILES)
    assert b'\n\n' not in GOOD and not GOOD.startswith(b'\n')


# ---------------------------------------------------------------- APP_START (L3-A, item 5)
START_OK = [b'\0', b'MCP\0', b'MCP\0FAST\0']
START_BAD = [b'', b'MCP', b'MCP\0FAST', b'MCP\0FAST\0\0', b'MCP\0FAST\0x', b'\0\0', b'\0x', b'MCP\0\0x']


@pytest.mark.parametrize('pl', START_OK)
def test_fake_app_start_accepts_only_exact_forms(pl):
    fake = new_fake()
    from mcpscope.tools.l3.tests.common import install, make_release
    import tempfile
    import pathlib
    t = pathlib.Path(tempfile.mkdtemp())
    install(fake, t, make_release(t / 'r', seed=1, designs=('FAST',)), name='MCP')
    fake.request(0x0511, pl)
    assert fake.started == pl


@pytest.mark.parametrize('pl', START_BAD)
def test_fake_app_start_refuses_other_payloads(pl):
    fake = new_fake()
    with pytest.raises(L.DeviceError) as e:
        fake.request(0x0511, pl)
    assert e.value.status == L.E_BAD_ARG and fake.started is None
