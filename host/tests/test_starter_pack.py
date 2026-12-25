"""tools/mk_starter_pack.py: the archive whose content is copied to the root of the device disk.

What is checked:
  - two builds give the same bytes, and every file in the archive is the file of release/, byte for byte;
  - a changed, missing or extra input file gives a refusal and no archive;
  - the loader's own code (mcpscope/loader/src/ldr_apps.c on the PC disk model) shows the app folder taken from the
    archive as whole and starts it, and shows every damaged copy as not startable;
  - the loader file from the archive passes the conditions of stage 0, and a copy cut short does not.

The disk model is built with gcc; the cases that use it are skipped without gcc. The model is the loader's code over
the project's own FatFs driver on a disk image in memory; the files are put on it by that driver.
"""
import hashlib
import io
import os
import shutil
import sys
import zipfile
import zlib

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import mk_starter_pack as P  # noqa: E402
import mkplugin  # noqa: E402

RELEASE = os.path.join(ROOT, 'release')
APP = 'apps/SERVICE/'


def unpack(tmp_path):
    """Build the archive, unpack it the way a PC does, return ({path: bytes}, folder)."""
    data, _ = P.build()
    out = tmp_path / 'unpacked'
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        z.extractall(out)
    files = {}
    for folder, _, names in os.walk(out):
        for name in names:
            full = os.path.join(folder, name)
            files[os.path.relpath(full, out).replace(os.sep, '/')] = open(full, 'rb').read()
    return files, out


def test_archive_is_reproducible_and_equal_to_release(tmp_path):
    first, _ = P.build()
    second, _ = P.build()
    assert first == second

    files, _ = unpack(tmp_path)
    expected = {'DPOSMCP.BIN': 'loader/DPOSMCP.BIN'}
    for name in os.listdir(os.path.join(RELEASE, 'SERVICE')):
        expected[APP + name] = 'SERVICE/' + name
    assert set(files) == set(expected) | {P.README_NAME}                    # the disk paths, with no folder around them
    for path, rel in expected.items():
        assert files[path] == open(os.path.join(RELEASE, rel), 'rb').read(), path

    with zipfile.ZipFile(io.BytesIO(first)) as z:
        infos = z.infolist()
    assert all(i.compress_type == zipfile.ZIP_STORED and i.date_time == P.ZIP_TIME and i.external_attr == P.FILE_ATTR
               and i.create_system == 3 and not i.is_dir() for i in infos)
    assert not [i.filename for i in infos if i.filename.lower().endswith('.iso')]
    assert not [p for p, d in files.items() if d.startswith(b'DPOS350P')]   # no FNIRSI update file

    text = files[P.README_NAME].decode('ascii')
    for path in expected:
        assert '%s  %s' % (hashlib.sha256(files[path]).hexdigest(), path) in text


def release_copy(tmp_path):
    rel = tmp_path / 'release'
    shutil.copytree(os.path.join(RELEASE, 'SERVICE'), rel / 'SERVICE')
    shutil.copytree(os.path.join(RELEASE, 'loader'), rel / 'loader')
    shutil.copy(os.path.join(RELEASE, 'SHA256SUMS'), rel / 'SHA256SUMS')
    return rel


def relist(rel, name):
    """Make SHA256SUMS agree with the changed file release/<name>."""
    digest = hashlib.sha256((rel / name).read_bytes()).hexdigest()
    lines = [(digest + '  ' + name) if line.split(None, 1)[1].strip() == name else line.rstrip('\n')
             for line in (rel / 'SHA256SUMS').read_text().splitlines()]
    (rel / 'SHA256SUMS').write_text('\n'.join(lines) + '\n')


def change(rel, how):
    """Change the copy of release/; return words the refusal must contain."""
    if how == 'app file changed':
        data = bytearray((rel / 'SERVICE' / 'APP.BIN').read_bytes())
        data[1000] ^= 1
        (rel / 'SERVICE' / 'APP.BIN').write_bytes(bytes(data))
        return 'release/SHA256SUMS says'
    if how == 'loader changed':
        data = bytearray((rel / 'loader' / 'DPOSMCP.BIN').read_bytes())
        data[-1] ^= 0x80
        (rel / 'loader' / 'DPOSMCP.BIN').write_bytes(bytes(data))
        return 'release/SHA256SUMS says'
    if how == 'file missing':
        (rel / 'SERVICE' / 'ICON.A4').unlink()
        return 'missing file: release/SERVICE/ICON.A4'
    if how == 'extra file':
        (rel / 'SERVICE' / 'NOTES.TXT').write_bytes(b'x')
        return 'does not list: NOTES.TXT'
    if how == 'loader cut, sums updated':
        path = rel / 'loader' / 'DPOSMCP.BIN'
        path.write_bytes(path.read_bytes()[:-4])
        relist(rel, 'loader/DPOSMCP.BIN')
        return 'not a loader file stage 0 accepts'
    if how == 'app file differs from APP.INF, sums updated':
        (rel / 'SERVICE' / 'ABOUT.TXT').write_bytes(b'another text\n')
        relist(rel, 'SERVICE/ABOUT.TXT')
        return 'APP.INF states'
    if how == 'update file inside, sums and APP.INF updated':
        fake = b'DPOS350P' + bytes(2000)
        (rel / 'SERVICE' / 'ABOUT.TXT').write_bytes(fake)
        inf = (rel / 'SERVICE' / 'APP.INF').read_text().splitlines()
        inf = ['sum.ABOUT.TXT=%d,%08X' % (len(fake), zlib.crc32(fake)) if line.startswith('sum.ABOUT.TXT=') else line
               for line in inf]
        (rel / 'SERVICE' / 'APP.INF').write_text('\n'.join(inf) + '\n')
        relist(rel, 'SERVICE/ABOUT.TXT')
        relist(rel, 'SERVICE/APP.INF')
        return 'looks like a FNIRSI update file'
    raise AssertionError(how)


@pytest.mark.parametrize('how', ['app file changed', 'loader changed', 'file missing', 'extra file',
                                 'loader cut, sums updated', 'app file differs from APP.INF, sums updated',
                                 'update file inside, sums and APP.INF updated'])
def test_changed_input_is_refused_and_gives_no_archive(tmp_path, monkeypatch, capsys, how):
    rel = release_copy(tmp_path)
    monkeypatch.setattr(P, 'RELEASE', str(rel))
    out = tmp_path / 'out'
    assert P.main(['--out-dir', str(out)]) == 0 and os.listdir(out) == [P.NAME]      # the copy itself is good
    os.remove(out / P.NAME)
    capsys.readouterr()

    words = change(rel, how)
    assert P.main(['--out-dir', str(out)]) == 1
    said = capsys.readouterr().out
    assert said.startswith('REFUSED, no archive is built') and words in said, said
    assert os.listdir(out) == []


def test_loader_file_of_the_archive_passes_the_stage0_conditions(tmp_path):
    files, _ = unpack(tmp_path)
    loader = files['DPOSMCP.BIN']
    assert mkplugin.check(loader) == []
    for cut in (0, 16, 32, 4096, len(loader) - 4, len(loader) - 1):
        assert mkplugin.check(loader[:cut]), cut
    zero_tail = loader[:len(loader) // 2] + bytes(len(loader) - len(loader) // 2)     # right length, data not written
    assert mkplugin.check(zero_tail)


# ---------------------------------------------------------------------------------------------------------------------
# The loader's own code on the PC disk model
# ---------------------------------------------------------------------------------------------------------------------

@pytest.fixture(scope='module')
def model(tmp_path_factory):
    if not shutil.which('gcc'):
        pytest.skip('needs gcc to build the PC model of the loader')
    sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'loader', 'host', 'l3a'))
    import appsmodel
    appsmodel.lib(str(tmp_path_factory.mktemp('ldr-build')))                # built once, inside the test folder
    return appsmodel


def disk_with(model, files):
    """A fresh FAT disk that holds `files` ({path: bytes}), as the loader finds it after power-on."""
    d = model.AppsDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    for path in sorted(files):
        parts = path.split('/')
        for i in range(1, len(parts)):
            d.mkdir('/' + '/'.join(parts[:i]))
        d.put('/' + path, files[path])
    d.reset()
    d.set_batt(7)
    d.set_now(1000)
    return d


def test_loader_shows_the_copied_folder_as_whole_and_starts_it(model, tmp_path):
    files, _ = unpack(tmp_path)
    d = disk_with(model, files)
    got = d.get('SERVICE')
    assert got['state'] == model.AS_OK and got['name'] == 'Service', got
    assert d.menu() == ['SERVICE']
    item = d.app_list()[1][1]
    assert (item['name'], item['path'], item['state'], item['reason']) == ('Service', '/apps/SERVICE', 0, 0)
    d.launch('SERVICE')
    assert d.jumped() is not None                                           # the loader handed over to the app


def test_files_a_pc_adds_do_not_change_the_result(model, tmp_path):
    """What macOS and Windows leave on a disk they wrote to: none of it is an app, none of it breaks one."""
    files, _ = unpack(tmp_path)
    files.update({
        '._DPOSMCP.BIN': bytes(4096), '.DS_Store': bytes(6148), 'System Volume Information/IndexerVolumeGuid': b'x',
        'apps/.DS_Store': bytes(6148), 'apps/._SERVICE': bytes(4096),
        APP + '._APP.BIN': bytes(4096), APP + '._APP.INF': bytes(4096), APP + '.DS_Store': bytes(6148),
    })
    d = disk_with(model, files)
    assert d.get('SERVICE')['state'] == model.AS_OK
    assert d.menu() == ['SERVICE']
    d.launch('SERVICE')
    assert d.jumped() is not None


def damaged(files, how):
    f = dict(files)
    if how == 'program cut short':
        f[APP + 'APP.BIN'] = f[APP + 'APP.BIN'][:100000]
    elif how == 'program of the right length, second half not written':
        b = f[APP + 'APP.BIN']
        f[APP + 'APP.BIN'] = b[:len(b) // 2] + bytes(len(b) - len(b) // 2)
    elif how == 'program of the right length, start not written':
        b = f[APP + 'APP.BIN']
        f[APP + 'APP.BIN'] = bytes(4096) + b[4096:]
    elif how == 'program empty':
        f[APP + 'APP.BIN'] = b''
    elif how == 'program missing':
        del f[APP + 'APP.BIN']
    elif how == 'description cut short':
        f[APP + 'APP.INF'] = f[APP + 'APP.INF'][:120]
    elif how == 'description empty':
        f[APP + 'APP.INF'] = b''
    elif how == 'description missing':
        del f[APP + 'APP.INF']
    else:
        raise AssertionError(how)
    return f


@pytest.mark.parametrize('how,state', [
    ('program cut short', 'damaged'), ('program of the right length, second half not written', 'damaged'),
    ('program of the right length, start not written', 'damaged'), ('program empty', 'damaged'),
    ('program missing', 'damaged'), ('description cut short', 'damaged'), ('description empty', 'damaged'),
    ('description missing', 'not fully installed'),
])
def test_loader_does_not_start_a_damaged_copy(model, tmp_path, how, state):
    files, _ = unpack(tmp_path)
    d = disk_with(model, damaged(files, how))
    got = d.get('SERVICE')
    assert got['state'] == (model.AS_DAMAGED if state == 'damaged' else model.AS_NO_INF), got
    assert d.menu() == ['SERVICE']                                          # shown, as a tile that cannot start
    assert d.app_list()[1][1]['state'] in (2, 3)
    d.launch('SERVICE')
    assert d.jumped() is None
    status, _, _, _ = d.acmd(model.C_APP_START, b'SERVICE\0')
    assert status != 0 or d.run_pending() is not None
    assert d.jumped() is None
