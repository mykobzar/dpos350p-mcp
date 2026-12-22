"""Final L2 build (L2-C merge; mcpscope/ref/l2/int/DPOSMCP.BIN, ROG; gates — ref/l2/int/gate_check.txt): the checksum is written,
the initial stage accepts it (L0 checks and emulation), descriptor — 2.2.0 "mcpscope-ldr2". The image sources are checked against the files
of commit L2_COMMIT (since L4 the working copy changes; the final image is checked against the working copy in test_build_l4int.py)."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l2', 'int')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l2/int')
    return open(BUILD, 'rb').read()


def test_sha_recorded():
    data = built()
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest()


def test_stage0_checks_and_descriptor(dev):
    data = built()
    assert M.mkplugin.check(data) == []
    dev.d.put('/T.BIN', data)
    r, ii = dev.d.img_check('/T.BIN')
    assert r == 0 and ii['has_desc'] == 1 and ii['version'] == 0x02020000 and ii['len'] == len(data)


def test_update_to_l2int_then_stage0_boots_it(dev):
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
    assert s['state'] == M.UPD_WAIT and s['new_build'] == 'mcpscope-ldr2'
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == data
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'new': data}, fresh=True)
    assert out == 'new'


L2_COMMIT = '1fc3fa0'                    # L4-A: the L2 sources — in main when L4 opened (the working copy changes them since L4)


def test_sources_match_working_tree():
    """The image is from these sources: the sums written by the gates at rebuild equal the files src/ and build.sh of L2 (since cycle L4 —
    the files of commit L2_COMMIT: the working copy changes per task, while the L2 image stays the same)."""
    import subprocess
    built()
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        data = subprocess.run(['git', '-C', M.ROOT, 'show', '%s:mcpscope/loader/%s' % (L2_COMMIT, p)], capture_output=True,
                              check=True).stdout
        assert hashlib.sha256(data).hexdigest() == h, p


def test_get_info_and_strings_in_source():
    import subprocess                    # L4-C: the L2 image source is from commit L2_COMMIT (the working copy has 2.3.0, test_build_l4int.py)
    src = subprocess.run(['git', '-C', M.ROOT, 'show', '%s:mcpscope/loader/src/loader.c' % L2_COMMIT], capture_output=True,
                         check=True).stdout.decode('utf-8')
    assert '#define LDR_VERSION 0x02020000u' in src and '#define PLUGIN_BUILD "mcpscope-ldr2"' in src
    assert "#define LDR_B3 W4('2', 0, 0, 0)" in src
    assert 'CAPS_LOADER_UPDATE | CAPS_ESP | CAPS_APP_DELETE' in src
    for gone in ('ldr_esp_iface.h', 'ldr_esp_none.c', 'ldr_q_stub.c'):
        assert gone not in src and not os.path.exists(os.path.join(M.ROOT, 'mcpscope', 'loader', 'src', gone))
