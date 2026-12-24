"""Loader 3.0.0 build (release/loader/DPOSMCP.BIN; records in mcpscope/ref/l70): the released file has the recorded checksum and
passes the stage-0 header checks, the sources are the recorded ones (SOURCES.sha256 = src/ and build.sh), and the pin-check record
says "passed" for that checksum. The pin gate is not run here: the exception for the style kit data was valid for the image of that
day, the record of that day is read."""
import hashlib
import json
import os

from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l70')
BUILD = os.path.join(M.ROOT, 'release', 'loader', 'DPOSMCP.BIN')
SHA = '9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8'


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
    src = sorted(os.path.relpath(os.path.join(d, f), loader) for d, _, fs in os.walk(os.path.join(loader, 'src')) for f in fs)
    assert sorted(names) == sorted(['build.sh'] + src)


def test_strings_in_source():
    src = open(os.path.join(M.ROOT, 'mcpscope', 'loader', 'src', 'loader.c'), encoding='utf-8').read()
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
