"""L2-A build (mcpscope/ref/l2/a/DPOSMCP.BIN, ROG; gates — ref/l2/a/gate_check.txt): the checksum is written, the initial
stage accepts it (L0 checks and emulation), descriptor — 2.1.2 "mcpscope-ldr3" (the L2 version is assigned by the L2-C merge); the image is
built from the sources of branch mcpscope/L2-a (ref/l2/a/SOURCES.sha256). After the L2-C merge the sources differ — the check of sources
against the working copy moved to test_build_l2int.py (final build 2.2.0)."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l2', 'a')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l2/a')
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
    assert r == 0 and ii['has_desc'] == 1 and ii['version'] == 0x02010002 and ii['len'] == len(data)


def test_update_to_l2a_then_stage0_boots_it(dev):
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
    assert s['state'] == M.UPD_WAIT and s['new_build'] == 'mcpscope-ldr3'
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == data
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'new': data}, fresh=True)
    assert out == 'new'

