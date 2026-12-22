"""Test of the port E rules P-E1…P-E5 (pin safety rules) for the bus of the test app using the L1-B tool (pemodel.c unmodified):
the real file — 0 violations; deliberately wrong variants of the same file — violations with the expected tag (the test is
checked itself)."""
import os
import re
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'check'))
import porte_run  # noqa: E402

BUS = os.path.join(HERE, '..', 'core', 'fpga_bus.c')
PEMODEL = os.path.join(HERE, '..', '..', '..', '..', 'loader', 'check', 'porte', 'pemodel.c')


def break_label():
    """Label of the pemodel.c summary line with the number of interruption scenarios (taken from its printf of nbreak)."""
    m = re.search(r'printf\("([^"%]+): %d\\n", nbreak\)', open(PEMODEL, encoding='utf-8').read())
    assert m, 'pemodel.c: no summary line with nbreak'
    return m.group(1)


def test_real_bus_no_violations():
    r = porte_run.run()
    assert r['rc'] == 0, [l for l in r['out'] if l.startswith('VIOL')][:20]
    assert not any(k.startswith('VIOL') for k in r['tags'])
    assert set(r['tags']) <= {'WARN FALSEWR_PE1FALL'}     # warning "PE1 fall" (pin rules; finding No. 33), not a violation
    assert break_label() in '\n'.join(r['out'])


MUTANTS = [
    ('P-E5 (a): D not first', '\t/* 1 (a): D — inputs, in the first write */\n\twr(PE_CFG1, 0);\n', '\t/* 1 (a) removed */\n', 'PE5'),
    ('P-E5: PE1 as output without pauses', '\tFB_DELAY_US(5);\n\tif (REG32(PE_DAT) & 0x2u) {', '\tif (REG32(PE_DAT) & 0x2u) {', 'PE5'),
    ('P-E2: D as outputs without a 1 us pause', '\t\tFB_DELAY_US(1);                  /* pause at least 1 µs */\n', '', ('PE2', 'CONTENTION')),
    ('P-E1: PE2 = 0 before D are inputs',
     'static void idle(void)                   /* idle = read: D — inputs, then PE3 = 0, then PE2 = 0 */\n{\n\twr(PE_CFG1, 0);\n\td_out = 0;\n\tbit(3, 0);\n\tbit(2, 0);\n}',
     'static void idle(void)\n{\n\tbit(3, 0);\n\tbit(2, 0);\n\twr(PE_CFG1, 0);\n\td_out = 0;\n}', 'CONTENTION'),
    ('P-E3: outputs right after the PE1 fall', '\tbit(1, 0);\n\tFB_DELAY_US(5);\n\twr(PE_DAT, (REG32(PE_DAT) & ~0xdu) | 0x1u);',
     '\tbit(1, 0);\n\twr(PE_DAT, (REG32(PE_DAT) & ~0xdu) | 0x1u);', ('PE3c', 'CONTENTION')),
    ('Ch-018: PE3 = 1, pause, D as outputs, then PE2 = 1', '\t\tbit(2, 1);                       /* P-E2: first PE2 = 1 — the FPGA design releases D */\n\t\tFB_DELAY_US(1);                  /* pause at least 1 µs */\n\t\twr(PE_CFG1, 0x11111111u);        /* then D — outputs */\n\t\td_out = 1;\n', '\t\tbit(3, 1);\n\t\tFB_DELAY_US(1);\n\t\twr(PE_CFG1, 0x11111111u);\n\t\td_out = 1;\n\t\tbit(2, 1);\n', ('PE1', 'CONTENTION')),
    ('PE22/PE24: whole data register', '\twr(PE_DAT, v ? d | 1u << p : d & ~(1u << p));',
     '\twr(PE_DAT, (v ? d | 1u << p : d & ~(1u << p)) & 0xffffu);', 'PE22_24'),
    ('one address byte', '\tput(1, (a >> 8) & 0xffu);\n', '', 'ADDR2'),
]


@pytest.mark.parametrize('name, old, new, tag', MUTANTS, ids=[m[0] for m in MUTANTS])
def test_mutant_caught(tmp_path, name, old, new, tag):
    src = open(BUS, encoding='utf-8').read()
    assert src.count(old) == 1, 'mutation pattern not found: %s' % name
    p = tmp_path / 'fpga_bus.c'
    p.write_text(src.replace(old, new), encoding='utf-8')
    r = porte_run.run(str(p))
    tags = (tag,) if isinstance(tag, str) else tag
    assert r['rc'] == 1 and any(k in ['VIOL ' + t for t in tags] for k in r['tags']), (name, r['tags'])


# ---- power-off path (review remark C1-B M-1; target check/porte_c1_pwr.c modelled on the independent t_pwr.c) ----
# fpga_bus_power_off(0/1) from all initial states of the pin rules and directly from output mode. ADDR2 violations at 0x0003
# are the stock power-off form with one address byte (finding No. 141); everything else is a failure (porte_run.power_ok).

def test_power_off_path():
    r = porte_run.run(target='power')
    ok, why = porte_run.power_ok(r)
    assert ok, why
    assert set(r['tags']) <= {'VIOL ADDR2', 'WARN FALSEWR_PE1FALL'}
    assert break_label() in '\n'.join(r['out'])


PWR_MUTANTS = [
    ('power-off without leaving output mode (no ready)', '\tif (!ready())\n\t\treturn;\n\tif (family)\n\t\twr_raw',
     '\tif (family)\n\t\twr_raw', 'CONTENTION'),
    ('P-E2 in the stock form: D as outputs without a 1 us pause', '\t\tFB_DELAY_US(1);                  /* pause at least 1 µs */\n', '',
     'CONTENTION'),
    ('stock form at another address', '\tput(1, 0x03);\n\tput(0, 0x01);', '\tput(1, 0x05);\n\tput(0, 0x01);', 'ADDR2 0x0005'),
    ('no stock form', '\tput(1, 0x03);\n\tput(0, 0x01);', '\tput(1, 0x00);\n\tput(1, 0x03);\n\tput(0, 0x01);', 'no form'),
]


@pytest.mark.parametrize('name, old, new, what', PWR_MUTANTS, ids=[m[0] for m in PWR_MUTANTS])
def test_power_mutant_caught(tmp_path, name, old, new, what):
    src = open(BUS, encoding='utf-8').read()
    assert src.count(old) == 1, 'mutation pattern not found: %s' % name
    p = tmp_path / 'fpga_bus.c'
    p.write_text(src.replace(old, new), encoding='utf-8')
    r = porte_run.run(str(p), target='power')
    ok, why = porte_run.power_ok(r)
    assert not ok, name
    if what == 'CONTENTION':
        assert 'VIOL CONTENTION' in r['tags'], r['tags']
    elif what == 'ADDR2 0x0005':
        assert any(l.startswith('VIOL ADDR2') and l.endswith('0x0005') for l in r['out'])
    else:
        assert 'VIOL ADDR2' not in r['tags'] and 'not a single' in why


# ---- fast write (F1-B; target check/porte_c1_fast.c): only STROBE is expected (short strobe with the ADC clock) ----

def test_fast_write_path():
    r = porte_run.run(target='fast')
    ok, why = porte_run.fast_ok(r)
    assert ok, why
    assert set(r['tags']) <= {'VIOL STROBE', 'WARN FALSEWR_PE1FALL'}


def test_fast_mutant_caught(tmp_path):
    """A fast write that turns D into outputs before PE2 = 1 (P-E1/P-E2 violation) — the fast target catches more than STROBE."""
    src = open(BUS, encoding='utf-8').read()
    old = '\tfast = 1;\n\tr = wr_raw(a, d, n);'
    assert src.count(old) == 1
    p = tmp_path / 'fpga_bus.c'
    p.write_text(src.replace(old, '\tfast = 1;\n\twr(PE_CFG1, 0x11111111u);\n\td_out = 1;\n\tr = wr_raw(a, d, n);'), encoding='utf-8')
    r = porte_run.run(str(p), target='fast')
    ok, why = porte_run.fast_ok(r)
    assert not ok and any(k in r['tags'] for k in ('VIOL CONTENTION', 'VIOL PE1', 'VIOL PE2')), (why, r['tags'])
