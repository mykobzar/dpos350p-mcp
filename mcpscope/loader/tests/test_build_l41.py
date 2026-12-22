"""Final L4.1 build (mcpscope/ref/l41/DPOSMCP.BIN, ROG; gates — ref/l41/gate_check.txt): checksums are written, the initial stage
accepts it (L0 checks and emulation), descriptor — 2.4.0 "mcpscope-ldr41"; the image is built from the working copy sources (SOURCES.sha256,
written by the gates at rebuild, = the files src/ and build.sh of commit SRC_COMMIT; since 2.4.1 the working copy holds the 2.4.1 sources,
test_build_l41b.py checks them); replacement 2.3.2 → 2.4.0 and rollback 2.4.0 → 2.3.2 via LOADER_UPDATE
on the model; MEM_READ over USB — classification of every .bss symbol of image 2.4.0 (S-1 tests test_rev_l4r1.py on ref/l41)."""
import hashlib
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l41')
BUILD = os.path.join(REF, 'DPOSMCP.BIN')
SHA = '89f94160ae6226d539bce75698ad43bf4d33fc6c18a45271bcfba2501dd9dd4a'   # return 1; before it — 7210fdf5…c093
OLD = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l4', 'int', 'DPOSMCP.BIN')
OLD_SHA = 'fd888cbb7ff5b52254f430f65b32d3ccbc0959c8c56bfc708d7cb85b6dd9999e'


def built():
    if not os.path.exists(BUILD):
        pytest.skip('no build in mcpscope/ref/l41')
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
    assert r == 0 and ii['has_desc'] == 1 and ii['version'] == 0x02040000 and ii['len'] == len(data)


def _update(dev, data, build):
    for st, _, text, _ in dev.write_file(M.LDR_NEW, data):
        assert st == M.OK, text
    s = M.parse_stat(dev.update()[1])
    assert s['state'] == M.UPD_WAIT and s['new_build'] == build
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == data


def test_update_to_l41_then_stage0_boots_it_and_back(dev):
    """2.3.2 → 2.4.0 (question on screen, hold), the initial stage loads 2.4.0; rollback 2.4.0 → 2.3.2 the same way."""
    data = built()
    try:
        import stage0 as S0
        if not os.path.exists(S0.PATCHED_ISO):
            pytest.skip('no .iso image for stage emulation')
    except ImportError as e:
        pytest.skip('no emulator: %s' % e)
    old = open(OLD, 'rb').read()
    assert hashlib.sha256(old).hexdigest() == OLD_SHA
    _update(dev, data, 'mcpscope-ldr41')
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'new': data}, fresh=True)
    assert out == 'new'
    _update(dev, old, 'mcpscope-ldr4')
    assert dev.d.mount() == 0
    out, _ = S0.boot(dev.d, {'old': old}, fresh=True)
    assert out == 'old'


SRC_COMMIT = 'ad2f8ef'                       # 2.4.1: first public commit — the 2.4.0 sources; the working copy — 2.4.1 (test_build_l41b.py)


def _git(*args, text=False):
    import subprocess
    r = subprocess.run(['git', '-C', M.ROOT] + list(args), capture_output=True, text=text)
    if r.returncode:
        pytest.skip('no git history with commit %s (2.4.0 sources)' % SRC_COMMIT)
    return r.stdout


def _show(p):
    return _git('show', '%s:mcpscope/loader/%s' % (SRC_COMMIT, p))


def _src_names():
    return _git('ls-tree', '--name-only', '%s:mcpscope/loader/src' % SRC_COMMIT, text=True).split()


def test_sources_match_commit():
    """The image is from these sources: the sums written by the gates at rebuild equal the files src/ and build.sh of commit SRC_COMMIT."""
    built()
    names = []
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        names.append(p)
        assert hashlib.sha256(_show(p)).hexdigest() == h, p
    assert sorted(names) == sorted(['build.sh'] + ['src/' + f for f in _src_names()])


def test_strings_in_source():
    src = _show('src/loader.c').decode('utf-8')
    assert '#define LDR_VERSION 0x02040000u' in src and '#define PLUGIN_BUILD "mcpscope-ldr41"' in src
    assert "#define LDR_B3 W4('4', '1', 0, 0)" in src
    assert '#include "ldr_fpga.c"' in src and 'apps_wait_gate(cmd, r)' in src
    assert '#define PE_HANDOVER() (REG8(FW_FPGA_DIR_VAR) = 0)' in src
    # Ch-011: not a single call of the stock firmware FPGA exchange functions in the loader code
    for f in _src_names():
        t = _show('src/' + f).decode('utf-8')
        if f in ('fw2.h', 'sigs.h'):
            continue                                            # addresses and signatures (firmware check), not calls
        for name in ('FW_CHARGE_READ', 'FW_FPGA_WRITE_CMD', 'FW_FPGA_WRITE_DATA', 'FW_FPGA_BUS_DIR_IN', 'FW_FPGA_READ_DONE',
                     'FW_POWER_POLL'):
            assert name not in t, (f, name)


def test_gate_record():
    import json
    g = open(os.path.join(REF, 'gate_check.txt'), encoding='utf-8').read()
    assert 'GATE RESULT: passed' in g and 'violations 0' in g and 'discrepancies 0; unresolved 0' in g and 'PIO write sites 18' in g
    assert 'port E test over loader paths: scenarios' in g and 'output collisions on D 0; stock firmware FPGA exchange function calls 0' in g
    assert g.count(SHA) == 2
    e = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))['entries'][0]
    assert (e['sha256'], e['version'], e['build'], e['pins_gate'], e['discrepancies']) == (SHA, '2.4.0', 'mcpscope-ldr41', 'pass-author', 0)


def test_no_stock_fpga_calls_in_listing():
    """From the listing analysis file: there are no calls of fpga_read_charge_flag, fpga_write_cmd/data, fpga_bus_dir_in (2.3.2 had 7)."""
    n = open(os.path.join(REF, 'l41_notes.txt'), encoding='utf-8').read()
    calls = [ln for ln in n.splitlines() if ln.startswith('call ')]
    assert calls and not [c for c in calls if ' fpga_' in c]
    old = open(os.path.join(M.ROOT, 'mcpscope', 'ref', 'l4', 'int', 'l4int_notes.txt'), encoding='utf-8').read()
    assert sum(1 for ln in old.splitlines() if ln.startswith('call ') and ' fpga_' in ln) == 7


def test_memread_classification_l41():
    import test_rev_l4r1 as R
    saved = R.REF
    try:
        R.REF = REF
        R.test_bss_symbols_all_classified()
        R.test_memread_usb_refuses_every_exchange_buffer_image()
        R.test_memread_wl_last_was_the_finding()
    finally:
        R.REF = saved
