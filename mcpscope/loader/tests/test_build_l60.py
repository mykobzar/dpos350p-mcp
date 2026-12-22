"""Loader 2.6.0 build (release/loader/DPOSMCP.BIN; records in mcpscope/ref/l60): the released file has the recorded checksum and
passes the stage-0 header checks, the sources are the recorded ones (SOURCES.sha256 = src/ and build.sh), and the pin-check record
says "passed" for that checksum."""
import hashlib
import json
import os

import pytest
from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l60')
BUILD = os.path.join(M.ROOT, 'release', 'loader', 'DPOSMCP.BIN')
SHA = '05b0195f9b685f89895306d426e6b47b5f543a488d79132100261f94f4e98855'


def test_sha_recorded():
    data = open(BUILD, 'rb').read()
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest() == SHA
    assert M.mkplugin.check(data) == []


def test_sources_match_working_tree():
    loader = os.path.join(M.ROOT, 'mcpscope', 'loader')
    names = []
    for line in open(os.path.join(REF, 'SOURCES.sha256')):
        h, p = line.split()
        names.append(p)
        assert hashlib.sha256(open(os.path.join(loader, p), 'rb').read()).hexdigest() == h, p
    src = sorted('src/' + f for f in os.listdir(os.path.join(loader, 'src')))
    assert sorted(names) == sorted(['build.sh'] + src)


def test_strings_in_source():
    src = open(os.path.join(M.ROOT, 'mcpscope', 'loader', 'src', 'loader.c'), encoding='utf-8').read()
    assert '#define LDR_VERSION 0x02060000u' in src and '#define PLUGIN_BUILD "mcpscope-ldr60"' in src
    assert "#define LDR_B3 W4('6', '0', 0, 0)" in src
    assert '#include "ldr_mdraw.c"' in src


def test_gate_record():
    g = open(os.path.join(REF, 'gate_check.txt'), encoding='utf-8').read()
    assert 'GATE RESULT: passed' in g and 'port E test: violations 0' in g
    assert 'discrepancies 0; unresolved 0' in g and 'PIO write sites 18' in g          # as 2.5.0: no new PIO write
    assert 'scenarios 892, violations 0, warnings 0; output collisions on D 0; stock firmware FPGA exchange function calls 0' in g
    assert g.count(SHA) == 2
    e = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))['entries'][0]
    assert (e['sha256'], e['version'], e['build'], e['discrepancies']) == (SHA, '2.6.0', 'mcpscope-ldr60', 0)
