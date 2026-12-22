"""The built image of the new loader (mcpscope/ref/l1/a/DPOSMCP.BIN, built on ROG):
accepted by the initial stage (the real stage code from the .iso — L0 emulation, mcpscope/tools/l0/stage0.py), passes
the step 4 checks with its own code, the descriptor is readable; a full replacement r7j → new on the disk model and power-on."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l1', 'a')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')
SHA_FILE = os.path.join(REF, 'SHA256SUMS')


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l1/a')
    return open(BUILD, 'rb').read()


def test_sha_recorded():
    data = built()
    sums = dict(line.split()[::-1] for line in open(SHA_FILE) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest()


def test_build_passes_stage0_checks_and_has_descriptor(dev):
    data = built()
    assert M.mkplugin.check(data) == []
    dev.d.put('/T.BIN', data)
    r, ii = dev.d.img_check('/T.BIN')
    assert r == 0 and ii['has_desc'] == 1 and ii['version'] == 0x02000000 and ii['len'] == len(data)


def test_update_r7j_to_build_then_stage0_boots_it(dev):
    """Second replacement (via LOADER_UPDATE) on the model: r7j on disk → new; then the initial stage (emulation)
    loads the new file. The first transition is done by r7j with its own procedure — task L1-V."""
    data = built()
    try:
        import stage0 as S0
        if not os.path.exists(S0.PATCHED_ISO):
            pytest.skip('no .iso image for stage emulation')
    except ImportError as e:
        pytest.skip('no emulator: %s' % e)
    for st, _, text, _ in dev.write_file(M.LDR_NEW, data):
        assert st == M.OK, text
    s = M.parse_stat(dev.update()[1])
    assert s['state'] == M.UPD_WAIT and s['new_build'] == 'mcpscope-ldr1'
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == data
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'new': data}, fresh=True)
    assert out == 'new'


REAL = os.path.expanduser('patch/build/rollback/20261121-L0-disk/disk.img')   # device disk image (L0, outside git)
REAL_SHA = 'ce2fe971'                                                                     # start of the checksum


def test_update_on_real_disk_image():
    """Replacement on the real device disk image (L0 copy): other files do not change, the FS is intact."""
    data = built()
    if not os.path.exists(REAL):
        pytest.skip('no L0 disk image')
    from conftest import Dev
    d = M.LdrDisk()
    d.load_image(REAL)
    assert d.mount() == 0
    assert hashlib.sha256(d.raw(0, d.sectors())).hexdigest().startswith(REAL_SHA)
    d.reset()
    d.set_batt(7)
    before = d.walk('/')
    v = Dev(d)
    for st, _, text, _ in v.write_file(M.LDR_NEW, data):
        assert st == M.OK, text
    assert v.update()[0] == M.OK
    v.run(1200)
    assert v.run(2100, 1, M.OK_XY) == 1
    v.run(32)
    assert v.stat()['state'] == M.UPD_DONE
    after = d.walk('/')
    assert after.pop(M.LDR_FILE) == data and before.pop(M.LDR_FILE) != data
    assert after == before
    f = M.fsmodel.fsck(d)
    assert f['bad_chain'] == [] and f['crosslinked'] == 0 and f['size_mismatch'] == [] and f['lost'] == 0
