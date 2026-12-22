"""Final L4 build (L4-C merge; mcpscope/ref/l4/int/DPOSMCP.BIN, ROG; gates — ref/l4/int/gate_check.txt): checksums are written,
the initial stage accepts it (L0 checks and emulation), descriptor — 2.3.2 "mcpscope-ldr4" (L4-C return 2; 2.3.1 — 539b1358…d55b, pass-author; 2.3.0 — 7c0e14f5…9c13, review pass); the image is built from the working copy sources:
SOURCES.sha256 (written by the gates at rebuild) matches the files src/ and build.sh. The only check of sources against the working copy
(the L2 int, L4-A, L4-B images are checked against the files of their commits — test_build_l2int.py, test_build_l4a.py, test_build_l4b.py)."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l4', 'int')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')
SHA = 'fd888cbb7ff5b52254f430f65b32d3ccbc0959c8c56bfc708d7cb85b6dd9999e'


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l4/int')
    return open(BUILD, 'rb').read()


def test_sha_recorded():
    data = built()
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest() == SHA
    for name, h in sums.items():
        assert hashlib.sha256(open(os.path.join(REF, name), 'rb').read()).hexdigest() == h, name


def test_stage0_checks_and_descriptor(dev):
    data = built()
    assert M.mkplugin.check(data) == []
    dev.d.put('/T.BIN', data)
    r, ii = dev.d.img_check('/T.BIN')
    assert r == 0 and ii['has_desc'] == 1 and ii['version'] == 0x02030200 and ii['len'] == len(data)


def test_update_to_l4int_then_stage0_boots_it(dev):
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
    assert s['state'] == M.UPD_WAIT and s['new_build'] == 'mcpscope-ldr4'
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == data
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'new': data}, fresh=True)
    assert out == 'new'


SRC_COMMIT = 'ea5acd7'                       # L4.1: main before L4.1 — the 2.3.2 sources; the working copy — 2.4.0 (test_build_l41.py)


def _show(p):
    import subprocess
    return subprocess.run(['git', '-C', M.ROOT, 'show', '%s:mcpscope/loader/%s' % (SRC_COMMIT, p)], capture_output=True,
                          check=True).stdout


def test_sources_match_commit():
    """The image is from these sources: the sums written by the gates at rebuild equal the files src/ and build.sh of commit SRC_COMMIT
    (before L4.1 — of the working copy; after L4.1 the working copy holds the 2.4.0 sources, test_build_l41.py checks them)."""
    import subprocess
    built()
    names = []
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        names.append(p)
        assert hashlib.sha256(_show(p)).hexdigest() == h, p
    ls = subprocess.run(['git', '-C', M.ROOT, 'ls-tree', '--name-only', '%s:mcpscope/loader/src' % SRC_COMMIT], capture_output=True,
                        check=True, text=True).stdout.split()
    assert sorted(names) == sorted(['build.sh'] + ['src/' + f for f in ls])   # every file in src/ went into the build, nothing extra


def test_get_info_and_strings_in_source():
    src = _show('src/loader.c').decode('utf-8')
    assert '#define LDR_VERSION 0x02030200u' in src and '#define PLUGIN_BUILD "mcpscope-ldr4"' in src
    assert "#define LDR_B3 W4('4', 0, 0, 0)" in src
    assert 'CAPS_LOADER_UPDATE | CAPS_ESP | CAPS_APP_DELETE |' in src and 'CAPS_KEY_RELEASE);' in src
    for s in ('#include "ldr_wproto.c"', '#include "ldr_wifi.c"', '#include "ldr_wifi_dev.c"', '#include "ldr_key.c"',
              'upd_cmd(cmd, ldr_cur_ch, r, now)', 'delq_cmd(cmd, p, n, ldr_cur_ch, r, now)', '!ldr_memread_usb_ok(addr, len)',
              '#include "ldr_menu.c"', 'ldr_wifi_service(now, menu_nor_waiting(m_go, m_sel));',
              'switch (menu_nor_action(now, m_go)) {', 'ldr_esp_menu_enter();', 'lb_decide('):
        assert s in src, s
    esp = _show('src/ldr_esp.c').decode('utf-8')
    assert 'no-jump-tables' not in esp and '\nstatic int es_dispatch(' in esp      # L4-C return 2: workaround No. 131 removed, as in 2.3.0


def test_gate_record():
    import json
    g = open(os.path.join(REF, 'gate_check.txt'), encoding='utf-8').read()
    assert 'GATE RESULT: passed' in g and 'violations 0' in g and 'discrepancies 0; unresolved 0' in g and 'PIO write sites 18' in g
    assert g.count(SHA) == 2                                    # the rebuilt and the checked image have the same sum
    e = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))['entries'][0]
    assert (e['sha256'], e['version'], e['build'], e['discrepancies']) == (SHA, '2.3.2', 'mcpscope-ldr4', 0)
    assert e['pins_gate'] == 'pass'                             # L4.1: pass after the independent pin re-check (was pass-author)
