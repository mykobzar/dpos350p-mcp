"""Loader 3.0.0 build (records in mcpscope/ref/l70): the image published with commit SRC_COMMIT has the recorded checksum and passes
the stage-0 header checks, the sources of that commit are the recorded ones (SOURCES.sha256 = src/ and build.sh), and the pin-check
record says "passed" for that checksum. The pin gate is not run here: its record is read. The working copy holds
newer sources (test_build_l71.py)."""
import hashlib
import json
import os
import subprocess

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l70')
SRC_COMMIT = '53951a4'                        # a public commit with the 3.0.0 sources and image
SHA = '9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8'


def _git(*args):
    r = subprocess.run(['git', '-C', M.ROOT, *args], capture_output=True)
    if r.returncode:
        pytest.skip('no git history with commit %s (3.0.0 sources)' % SRC_COMMIT)
    return r.stdout


def _show(p):
    return _git('show', '%s:%s' % (SRC_COMMIT, p))


def test_sha_recorded():
    data = _show('release/loader/DPOSMCP.BIN')
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest() == SHA
    assert M.mkplugin.check(data) == []


def test_sources_match_commit():
    names = []
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        names.append(p)
        assert hashlib.sha256(_show('mcpscope/loader/' + p)).hexdigest() == h, p
    src = _git('ls-tree', '-r', '--name-only', SRC_COMMIT + ':mcpscope/loader/src').decode().split()
    assert sorted(names) == sorted(['build.sh'] + ['src/' + f for f in src])


def test_strings_in_source():
    src = _show('mcpscope/loader/src/loader.c').decode('utf-8')
    assert '#define LDR_VERSION 0x03000000u' in src and '#define PLUGIN_BUILD "mcpscope-ldr70"' in src
    assert "#define LDR_B3 W4('7', '0', 0, 0)" in src
    assert '#include "ldr_text.c"' in src


def test_gate_record():
    g = open(os.path.join(REF, 'gate_check.txt'), encoding='utf-8').read()
    assert 'GATE RESULT: passed' in g and 'port E test: violations 0' in g
    assert 'discrepancies 0; unresolved 0' in g and 'PIO write sites 18' in g          # as 2.6.0: no new PIO write
    assert 'scenarios 892, violations 0, warnings 0; output collisions on D 0; stock firmware FPGA exchange function calls 0' in g
    assert g.count(SHA) == 2 and g.count('EXCEPTION used') == 5 and 'for review (kit data exception): 0 loads' in g
    e = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))['entries'][0]
    assert (e['sha256'], e['version'], e['build'], e['discrepancies']) == (SHA, '3.0.0', 'mcpscope-ldr70', 0)
    assert e['gate_date'] == '2026-12-24'
