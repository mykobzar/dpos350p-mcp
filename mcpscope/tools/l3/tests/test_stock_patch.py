"""Installer and stock-patch folders (loader 2.5.0): a synthetic folder, damaged files refused on the PC, install on the fake loader."""
import sys
from pathlib import Path

import pytest

from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import applist as AL
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3.tests.common import install, new_fake
from mcpscope.tools.stockpatch import apply as SP

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'loader' / 'tests'))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'stockpatch'))
import sp_synth as SY  # noqa: E402  (synthetic inputs, no firmware bytes)

CHIPS = Path(__file__).resolve().parents[4] / 'patch' / 'chips'


def write(d, files):
    d.mkdir()
    for n, b in files.items():
        (d / n).write_bytes(b)
    return d


def ref_files(extra=None):
    return SY.folder(*SY.iso_pair(), extra=extra)


def copy_ref(tmp_path):
    return write(tmp_path / 'src', ref_files())


def resum(src, name):
    """Make sum.<name> in APP.INF match the changed file: only the format check is left to refuse it."""
    d = (src / name).read_bytes()
    lines = (src / 'APP.INF').read_text().splitlines()
    lines = ['sum.%s=%d,%08X' % (name, len(d), A.crc32(d)) if ln.startswith('sum.%s=' % name) else ln for ln in lines]
    (src / 'APP.INF').write_text('\n'.join(lines) + '\n')


def test_install_reference_folder(tmp_path):
    fake = new_fake()
    fake.disk.mkdir('/apps')
    r, _ = install(fake, tmp_path, str(copy_ref(tmp_path)), name='STOCK')
    assert sorted(r['changed']) == ['APP.INF', 'ICON.565', 'PATCH.DAT']
    it = next(i for i in fake.app_items() if i.folder == 'STOCK')
    assert (it.state, it.flags, it.icon) == (A.WHOLE, AL.F_STOCK_PATCH, True)


@pytest.mark.parametrize('resummed,why', [(False, 'does not match sum'), (True, 'own CRC differs')])
def test_damaged_patch_refused(tmp_path, resummed, why):
    src = copy_ref(tmp_path)
    d = bytearray((src / 'PATCH.DAT').read_bytes())
    d[60] ^= 1
    (src / 'PATCH.DAT').write_bytes(d)
    if resummed:
        resum(src, 'PATCH.DAT')
    with pytest.raises(I.Refused, match=why):
        I.load_source(str(src), 'STOCK')


def test_bad_block_refused_and_good_accepted(tmp_path):
    src = copy_ref(tmp_path)
    with (src / 'APP.INF').open('a') as f:
        f.write('blob.0=BLOB0.DAT\nsum.BLOB0.DAT=0,00000000\n')
    patch = bytearray((src / 'PATCH.DAT').read_bytes())
    patch[32] = 1                                             # one block declared
    patch[-4:] = A.crc32(patch[:-4]).to_bytes(4, 'little')
    (src / 'PATCH.DAT').write_bytes(patch)
    resum(src, 'PATCH.DAT')
    for dst, ok in ((SP.ZONE_LO, True), (SP.EXE_LOAD, False)):
        (src / 'BLOB0.DAT').write_bytes(SP.pack_blob(dst, b'abcd'))
        resum(src, 'BLOB0.DAT')
        if ok:
            assert I.load_source(str(src), 'STOCK').inf.files()[0] == 'BLOB0.DAT'
        else:
            with pytest.raises(I.Refused, match='outside the block zone'):
                I.load_source(str(src), 'STOCK')


@pytest.mark.parametrize('old,new', [('patch=PATCH.DAT', 'patch=PATCH.BIN'), ('patch=PATCH.DAT', 'patch=PATCH.DAT\nblob.0=B0.bin')])
def test_bin_data_file_names_refused(old, new):
    """The loader installs *.BIN only as programs: a stock-patch data file with that extension could never be renamed into place."""
    raw = ref_files()['APP.INF'].decode().replace(old, new)
    with pytest.raises(A.InfError, match=r'\.BIN is not allowed'):
        A.parse(raw.encode())


def test_install_variant_with_data_files(tmp_path):
    """A folder with plain data files (the chip descriptions of the MCP10 variant), named only by sum. lines: the installer puts
    them into /apps/MCP10/ with the rest and the loader shows the folder whole."""
    fake = new_fake()
    fake.disk.mkdir('/apps')
    chips = sorted(p.name for p in CHIPS.glob('*.chip'))
    src = write(tmp_path / 'mcp', ref_files(extra={n: (CHIPS / n).read_bytes() for n in chips}))
    r, _ = install(fake, tmp_path, str(src), name='MCP10')
    assert len(chips) == 27 and sorted(r['changed']) == sorted(['APP.INF', 'ICON.565', 'PATCH.DAT'] + chips)
    it = next(i for i in fake.app_items() if i.folder == 'MCP10')
    assert (it.state, it.flags & AL.F_STOCK_PATCH) == (A.WHOLE, AL.F_STOCK_PATCH)


@pytest.mark.parametrize('line,why', [('sum.X.BIN=1,00000000', 'data file name invalid'), ('sum.A/B.chip=1,00000000', 'data file name')])
def test_data_file_names_refused(line, why):
    raw = ref_files()['APP.INF'].decode() + line + '\n'
    with pytest.raises(A.InfError, match=why):
        A.parse(raw.encode())


def test_unlisted_file_still_refused(tmp_path):
    src = copy_ref(tmp_path)
    (src / 'x.chip').write_bytes(b'chip X\n')
    with pytest.raises(I.Refused, match='extra files'):
        I.load_source(str(src), 'STOCK')
