"""L4-A build (mcpscope/ref/l4/a/DPOSMCP.BIN, ROG; gates — ref/l4/a/gate_check.txt): the checksum is written, the initial stage accepts it
(L0 checks and emulation), descriptor — 2.2.0 "mcpscope-ldr2" (the number did not change: the L4 version is assigned by the L4-C merge; a task image,
not for the device); the image is built from the branch sources (ref/l4/a/SOURCES.sha256 = the files src/ and build.sh of commit ddf6066; final image — test_build_l4int.py)."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l4', 'a')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l4/a')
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


def test_update_to_l4a_then_stage0_boots_it(dev):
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


BRANCH_COMMIT = 'ddf6066'                  # L4-C: the last commit of branch L4-A with the sources of this image


def test_sources_match_branch_commit():
    """The image is from these sources: the sums written by the gates at rebuild equal the files src/ and build.sh of commit BRANCH_COMMIT
    (after the merge the working copy holds the final image sources; test_build_l4int.py checks them)."""
    import subprocess
    built()
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        data = subprocess.run(['git', '-C', M.ROOT, 'show', '%s:mcpscope/loader/%s' % (BRANCH_COMMIT, p)], capture_output=True,
                              check=True).stdout
        assert hashlib.sha256(data).hexdigest() == h, p


def test_wifi_channel_in_source():
    """The Wi-Fi channel strings are in loader.c of commit BRANCH_COMMIT (L4-C return 1: the working copy holds the 2.3.1 sources, MEM_READ —
    ldr_memread_usb_ok; test_build_l4int.py checks them)."""
    import subprocess
    src = subprocess.run(['git', '-C', M.ROOT, 'show', '%s:mcpscope/loader/src/loader.c' % BRANCH_COMMIT], capture_output=True,
                         check=True).stdout.decode('utf-8')
    for s in ('#include "ldr_wproto.c"', '#include "ldr_wifi.c"', '#include "ldr_wifi_dev.c"', 'ldr_wifi_service(now,',
              'upd_cmd(cmd, ldr_cur_ch, r, now)', 'delq_cmd(cmd, p, n, ldr_cur_ch, r, now)', '!wl_memread_ok(addr, len)'):
        assert s in src, s
