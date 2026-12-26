"""Loader 3.1.0 build (release/loader/DPOSMCP.BIN; records in mcpscope/ref/l71): the released file has the recorded checksum and
passes the stage-0 header checks, the sources are the recorded ones (SOURCES.sha256 = src/ and build.sh), and the pin-check record
says "passed" for that checksum. The pin gate is not run here: its record is read (the gate itself — loader/check/gate.py check)."""
import hashlib
import json
import os
import re

from conftest import M

REF = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l71')
BUILD = os.path.join(M.ROOT, 'release', 'loader', 'DPOSMCP.BIN')
SHA = 'b898ab42102725d77778c1aabfacf73ccc05b41fbf73dec72dd5f6cc066d12ff'


def test_sha_recorded():
    data = open(BUILD, 'rb').read()
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')) if line.strip())
    assert sums['DPOSMCP.BIN'] == hashlib.sha256(data).hexdigest() == SHA
    for name, h in sums.items():
        if name != 'DPOSMCP.BIN':
            assert hashlib.sha256(open(os.path.join(REF, name), 'rb').read()).hexdigest() == h, name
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
    assert '#define LDR_VERSION 0x03010000u' in src and '#define PLUGIN_BUILD "mcpscope-ldr71"' in src
    assert "#define LDR_B3 W4('7', '1', 0, 0)" in src
    assert '#include "ldr_text.c"' in src and 'ldr_text_stub' not in src


def test_gate_record():
    g = open(os.path.join(REF, 'gate_check.txt'), encoding='utf-8').read()
    assert 'GATE RESULT: passed' in g and 'port E test: violations 0' in g
    assert 'discrepancies 0; unresolved 0' in g and 'PIO write sites 18' in g          # as 2.6.0: no new PIO write
    assert 'scenarios 892, violations 0, warnings 0; output collisions on D 0; stock firmware FPGA exchange function calls 0' in g
    assert g.count(SHA) == 2
    e = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))['entries'][0]
    assert (e['sha256'], e['version'], e['build'], e['discrepancies']) == (SHA, '3.1.0', 'mcpscope-ldr71', 0)
    used = re.findall(r'EXCEPTION used \(standing exception of 2026-12-26: [^)]*\): (\w+) at (\w+), (\d+) bytes, sha256 (\w+): (\d+) data words cleared', g)
    assert g.count('EXCEPTION used') == 5 and 'for review (kit data exception): 0 loads' in g and e['gate_date'] == '2026-12-26'
    assert used == [(x['symbol'], x['address'][2:], str(x['bytes']), x['sha256'], str(x['data_words_cleared'])) for x in e['exceptions']]
