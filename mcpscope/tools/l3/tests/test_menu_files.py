"""Installer and the menu files of loader 3.0.0: a kind=app release may carry the files named by icon96=
and about=; they are checked on the PC, installed and verified; every other extra file is refused as before."""
import shutil
from pathlib import Path

import pytest

from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3.tests.common import app_files, install, make_release, new_fake, read_release, state

ICON96, ABOUT = bytes(A.ICON96_SIZE), b'First.\r\n\r\nSecond.\n'


def release(tmp_path, icon=ICON96, about=ABOUT, summed=None, names=('ICON.A4', 'ABOUT.TXT')):
    """summed: the content the sum. lines are computed from when it differs from what is written."""
    src = Path(make_release(tmp_path / 'src'))
    lines = 'icon96=%s\nabout=%s\n' % names
    for name, data, want in zip(names, (icon, about), summed or (icon, about)):
        (src / name).write_bytes(data)
        lines += 'sum.%s=%d,%08X\n' % (name, len(want), A.crc32(want))
    with (src / 'APP.INF').open('ab') as f:
        f.write(lines.encode())
    return src


def test_menu_files_installed(tmp_path):
    src = release(tmp_path)
    fake = new_fake()
    fake.disk.mkdir('/apps')
    r, _ = install(fake, tmp_path, str(src))
    assert {'ICON.A4', 'ABOUT.TXT'} <= set(r['changed']) and r['changed'][-1] == 'APP.INF'
    assert app_files(fake) == read_release(src) and state(fake) == A.WHOLE


@pytest.mark.parametrize('kw,why', [
    (dict(icon=ICON96[:-1]), 'icon96 is 4607'),
    (dict(about=b''), '0 bytes'), (dict(about=b'a' * 4097), '4097 bytes'), (dict(about=b'a\tb'), 'only characters'),
    (dict(about=b'a\rb'), 'only characters'),
    (dict(about=b'other text', summed=(ICON96, ABOUT)), 'does not match sum'),
])
def test_bad_menu_file_refused(tmp_path, kw, why):
    with pytest.raises(I.Refused, match=why):
        I.load_source(str(release(tmp_path, **kw)), 'MCP')


@pytest.mark.parametrize('break_', ['extra file', 'no sum line', 'path', 'program'])
def test_other_files_still_refused(tmp_path, break_):
    if break_ == 'path':
        src = release(tmp_path)
        (src / 'SUB').mkdir()
        shutil.move(src / 'ABOUT.TXT', src / 'SUB' / 'ABOUT.TXT')
        inf = (src / 'APP.INF').read_bytes().replace(b'ABOUT.TXT', b'SUB/ABOUT.TXT')
        (src / 'APP.INF').write_bytes(inf)
    elif break_ == 'program':
        src = release(tmp_path, names=('ICON.A4', 'MORE.BIN'))
    else:
        src = release(tmp_path)
        if break_ == 'extra file':
            (src / 'NOTES.TXT').write_bytes(b'x')
        else:
            inf = (src / 'APP.INF').read_bytes()
            (src / 'APP.INF').write_bytes(b''.join(ln for ln in inf.splitlines(True) if not ln.startswith(b'sum.ABOUT')))
    with pytest.raises(I.Refused, match='extra files'):
        I.load_source(str(src), 'MCP')
