"""Loader 3.0.0, the menu fields of an app folder: icon96, color, data, about — the real src/ldr_apps.c
on the disk model (host/l3a); the folder tool mcpscope/tools/l3/menufields.py; the new folder on the parser of loader 2.6.0
(its sources are taken from git and checked against mcpscope/ref/l60/SOURCES.sha256)."""
import ctypes
import hashlib
import json
import os
import subprocess
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
LDR = os.environ.get('LDR_DIR') or os.path.join(HERE, '..')      # run_260: the 2.6.0 loader (host/old260.py)
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import old260  # noqa: E402
sys.path.insert(0, os.path.join(LDR, 'host', 'l3a'))
sys.path.insert(0, ROOT)
import appsmodel as A  # noqa: E402
from mcpscope.tools.l3 import menufields as MF  # noqa: E402
from mcpscope.tools.stockpatch import apply as P  # noqa: E402
import test_apps as T  # noqa: E402

MASK = (np.arange(96 * 96).reshape(96, 96) % 16).astype(np.uint8)
ICON96 = MF.icon_a4(MASK)
ABOUT = b'First paragraph.\r\n\r\nSecond line.\n'
ABOUT_TEXT = 'First paragraph.\n\nSecond line.\n'


def new_disk():
    d = A.AppsDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.reset()
    d.set_batt(7)
    d.set_now(1000)
    return d


@pytest.fixture
def d():
    return new_disk()


def look(d, folder):
    f = d.L.l3a_look
    n = (ctypes.c_uint32 * 4)()
    data, icon, about = ctypes.create_string_buffer(31), ctypes.create_string_buffer(4608), ctypes.create_string_buffer(4097)
    r = f(folder.encode(), n, data, icon, about)
    assert r != -2
    return dict(color=n[0], state=n[2], index=n[3], data=data.value.decode(), icon96=icon.raw if n[1] else None,
                about=about.value.decode() if r >= 0 else None)


def fields(icon=ICON96, about=ABOUT, color='3', data='ap_chips'):
    """APP.INF lines of the four keys for these files."""
    t = 'color=%s\ndata=%s\n' % (color, data)
    if icon is not None:
        t += 'icon96=ICON.A4\n' + A.sumline('ICON.A4', icon)
    if about is not None:
        t += 'about=ABOUT.TXT\n' + A.sumline('ABOUT.TXT', about)
    return t


def put_app(d, extra, files=None, folder='APP', fw=T.FW):
    files = {'ICON.A4': ICON96, 'ABOUT.TXT': ABOUT} if files is None else files
    T.install(d, folder, T.whole_inf(extra=extra), fw=fw, files={k: v for k, v in files.items() if v is not None})


GOOD = dict(color=3, data='ap_chips', icon96=ICON96, about=ABOUT_TEXT)


def check(d, **differs):
    g = look(d, 'APP')
    want = dict(GOOD, state=A.AS_OK, **differs)
    assert {k: g[k] for k in want} == want
    old = d.get('APP')                                        # the former icon and the state are as without the new keys
    assert old['flags'] & A.AF_ICON and d.icon('APP') == T.ICON and not old['reason']


def test_new_folder(d):
    put_app(d, fields())
    check(d)


def test_old_folder(d):
    put_app(d, '', files={})
    check(d, color=0, data='', icon96=None, about=None)


@pytest.mark.parametrize('key,value,field,empty', [
    ('color', '0', 'color', 0), ('color', '8', 'color', 0), ('color', '12', 'color', 0), ('color', '', 'color', 0),
    ('color', 'a', 'color', 0), ('data', '', 'data', ''), ('data', 'x' * 31, 'data', ''),
    ('icon96', '', 'icon96', None), ('icon96', '../ICON.A4', 'icon96', None), ('icon96', 'NONE.A4', 'icon96', None),
    ('about', '', 'about', None), ('about', 'FPGA/ABOUT.TXT', 'about', None), ('about', 'NONE.TXT', 'about', None),
])
def test_wrong_value(d, key, value, field, empty):
    lines = [('%s=%s' % (key, value)) if ln.startswith(key + '=') else ln for ln in fields().split('\n')]
    if value and '.' in value:                                # a good sum. line for the wrong name: the name itself is refused
        lines.insert(0, A.sumline(value, ICON96 if key == 'icon96' else ABOUT).strip())
    put_app(d, '\n'.join(lines))
    check(d, **{field: empty})


@pytest.mark.parametrize('key,field,empty', [('color', 'color', 0), ('data', 'data', ''), ('icon96', 'icon96', None),
                                             ('about', 'about', None), ('sum.ICON.A4', 'icon96', None),
                                             ('sum.ABOUT.TXT', 'about', None)])
def test_key_twice_and_missing_sum(d, key, field, empty):
    line = next(ln for ln in fields().split('\n') if ln.startswith(key + '='))
    put_app(d, fields() + line + '\n')
    check(d, **{field: empty})
    if key.startswith('sum.'):
        for new in ('', key + '=junk\n'):
            e = new_disk()
            put_app(e, fields().replace(line + '\n', new))
            check(e, **{field: empty})


@pytest.mark.parametrize('how', ['short', 'long', 'flipped', 'missing'])
def test_wrong_icon_file(d, how):
    data = {'short': ICON96[:-1], 'long': ICON96 + b'\0', 'flipped': b'\xff' + ICON96[1:], 'missing': None}[how]
    listed = data if how in ('short', 'long') else ICON96      # wrong length with a matching sum
    put_app(d, fields(icon=listed), files={'ICON.A4': data, 'ABOUT.TXT': ABOUT})
    check(d, icon96=None)


@pytest.mark.parametrize('how', ['empty', 'too long', 'tab', 'byte 0x80', 'nul', 'bare CR', 'CR at the end', 'flipped',
                                 'missing'])
def test_wrong_about_file(d, how):
    data = {'empty': b'', 'too long': b'a' * 4097, 'tab': b'a\tb', 'byte 0x80': b'a\x80', 'nul': b'a\0b', 'bare CR': b'a\rb',
            'CR at the end': b'ab\r', 'flipped': b'x' + ABOUT[1:], 'missing': None}[how]
    listed = ABOUT if how in ('flipped', 'missing') else data
    put_app(d, fields(about=listed), files={'ICON.A4': ICON96, 'ABOUT.TXT': data})
    check(d, about=None)


def test_limits_accepted(d):
    big = (b'x' * 62 + b'\r\n') * 64
    assert len(big) == 4096
    put_app(d, fields(about=big, color='7', data='d' * 30), files={'ICON.A4': ICON96, 'ABOUT.TXT': big})
    check(d, color=7, data='d' * 30, about=('x' * 62 + '\n') * 64)
    assert d.L.l3a_about_at(look(d, 'APP')['index']) == 1 and d.L.l3a_about_at(1) == 0 and d.L.l3a_about_at(0xFFFFFFFF) == 0


def test_damaged_app_keeps_its_picture(d):
    put_app(d, fields(), fw=T.FW[:-4])                          # sum.APP.BIN is of the whole firmware
    g = look(d, 'APP')
    assert g['state'] == A.AS_DAMAGED and (g['color'], g['icon96']) == (3, ICON96)


def test_app_list_unchanged(d):
    put_app(d, '', files={})
    before = d.acmd(A.C_APP_LIST)[1]
    e = new_disk()
    put_app(e, fields())
    assert e.acmd(A.C_APP_LIST)[1] == before


def put_stock(d):
    """A whole stock-patch folder of one row (the rows are compared with NOR only at the start)."""
    patch = P.pack_patch([(P.EXE_LOAD, b'\0', b'\1', False)], 1, 2, 0)
    inf = P.make_inf('STOCK', 'Factory', '1', P.EXE_LEN, 1, {'PATCH.DAT': patch}) + fields()
    d.mkdir('/apps/APP')
    for name, data in {'APP.INF': inf.encode(), 'PATCH.DAT': patch, 'ICON.A4': ICON96, 'ABOUT.TXT': ABOUT}.items():
        d.put('/apps/APP/' + name, data)


def test_stock_patch_folder(d):
    put_stock(d)
    g = look(d, 'APP')
    assert {k: g[k] for k in GOOD} == GOOD and g['state'] == A.AS_OK


# ---------------------------------------------------------------- the tool
def source(tmp_path, inf=None):
    src = tmp_path / 'src'
    (src / 'FPGA').mkdir(parents=True)
    for name, data in {'APP.INF': (T.whole_inf() if inf is None else inf).encode(), 'APP.BIN': T.FW, 'ICON.565': T.ICON,
                       'FPGA/0000C401.FPG': T.D1, 'FPGA/0000C402.FPG': T.D2}.items():
        (src / name).write_bytes(data)
    return src


def tree(p):
    return {os.path.relpath(os.path.join(dp, f), p): open(os.path.join(dp, f), 'rb').read() for dp, _, fn in os.walk(p) for f in fn}


def test_tool_adds_and_changes_nothing_else(tmp_path, d):
    src = source(tmp_path, T.whole_inf().replace('\n', '\r\n').rstrip())
    before = tree(src)
    np.save(tmp_path / 'i.npy', MASK)
    (tmp_path / 'about.txt').write_bytes(ABOUT)
    out = tmp_path / 'out'
    assert MF.main([str(src), str(out), '--icon', str(tmp_path / 'i.npy'), '--color', '3', '--data', 'ap_chips',
                    '--about', str(tmp_path / 'about.txt')]) == 0
    assert tree(src) == before
    after = tree(out)
    assert set(after) - set(before) == {'ICON.A4', 'ABOUT.TXT'} and all(after[k] == before[k] for k in before if k != 'APP.INF')
    assert after['APP.INF'].startswith(before['APP.INF'] + b'\r\n') and after['ICON.A4'][:2] == b'\x01\x23'
    d.mkdir('/apps/APP')
    d.mkdir('/apps/APP/FPGA')
    for name, data in after.items():
        d.put('/apps/APP/' + name, data)
    check(d)


@pytest.mark.parametrize('kw', [dict(color=0), dict(color=8), dict(data='x' * 31), dict(data='a\nb'), dict(about=b'a\tb'),
                                dict(about=b'a' * 4097), dict(icon=MASK + 1), dict(icon=MASK[:48]), dict()])
def test_tool_refuses(tmp_path, kw):
    with pytest.raises(MF.Refused):
        MF.add(str(source(tmp_path)), str(tmp_path / 'out'), **kw)
    assert not (tmp_path / 'out').exists()


def test_tool_refuses_to_overwrite_or_outgrow(tmp_path):
    src = source(tmp_path, T.whole_inf() + '#' + 'x' * (2048 - len(T.whole_inf()) - 4) + '\n')
    for out in (src, src / 'sub', tmp_path / 'out'):          # the last: APP.INF would pass 2048 bytes
        with pytest.raises(MF.Refused):
            MF.add(str(src), str(out), color=1)
    assert not (tmp_path / 'out').exists() and not (src / 'sub').exists()


def test_tool_new_name_and_text(tmp_path):
    src = source(tmp_path)
    old = (src / 'APP.INF').read_bytes().split(b'\n')
    MF.add(str(src), str(tmp_path / 'out'), name='PC oscilloscope', text='Controlled from the PC over USB or Wi-Fi')
    new = (tmp_path / 'out' / 'APP.INF').read_bytes().split(b'\n')
    assert [(a.split(b'=')[0], b.strip()) for a, b in zip(old, new, strict=True) if a != b] == [
        (b'name', b'name=PC oscilloscope'), (b'text', b'text=Controlled from the PC over USB or Wi-Fi')]


@pytest.mark.parametrize('kw', [{'name': ''}, {'name': 'x' * 32}, {'text': 'x' * 61}, {'name': 'a\nb'}, {'text': '\u00e9'}])
def test_tool_refuses_wrong_name_or_text(tmp_path, kw):
    with pytest.raises(MF.Refused):
        MF.add(str(source(tmp_path)), str(tmp_path / 'out'), **kw)
    assert not (tmp_path / 'out').exists()


# ---------------------------------------------------------------- loader 2.6.0
def run_260():
    """In a process of its own with LDR_DIR: the model of loader 2.6.0; the new folder and the whole stock-patch one."""
    assert A.lib().__dict__.get('l3a_look') is None
    out = []
    for stock in (False, True):
        d = new_disk()
        if stock:
            put_stock(d)
        else:
            put_app(d, fields())
        g = d.get('APP')
        if not stock:
            d.launch('APP')                                     # on the model the app returns at once
        out.append([g['state'], g['flags'] & A.AF_ICON, g['reason'], None if stock else d.jumped()])
    print(json.dumps(out))


def test_new_folder_on_260_parser(tmp_path):
    ldr = old260.tree(str(tmp_path / 'old'))
    if ldr is None:
        pytest.skip('no commit %s in git' % old260.COMMIT)
    out = old260.run(__file__, ldr, tmp_path / 'build')
    assert json.loads(out) == [[A.AS_OK, A.AF_ICON, '', 0x43800000 + 0x40], [A.AS_OK, 0, '', None]]


if __name__ == '__main__':
    run_260()
