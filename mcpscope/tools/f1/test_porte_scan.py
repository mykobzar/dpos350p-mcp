"""Check of the porte_scan.py tool itself (per the safety spec, item 2): on the FPGA design sources — 0 mismatches; on copies with a deliberately introduced
violation of each kind — failure with code 1. The sources in the repository are not changed (copies are in the pytest temporary folder)."""
import os
import shutil
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.abspath(os.path.join(HERE, '..', '..', 'fpga'))
SCAN = os.path.join(HERE, 'porte_scan.py')


def run(d):
    return subprocess.run([sys.executable, SCAN, d], capture_output=True, text=True)


def test_sources_clean():
    r = run(SRC)
    assert r.returncode == 0, r.stdout
    assert 'mismatches: 0' in r.stdout


MUT = [
    ('mcb_base.v', 'wire pe_oe = drive_csi | (~pe2 & ~pe3);', 'wire pe_oe = drive_csi | (~pe2 & ~pe3) | main_ok;'),   # third condition
    ('mcb_base.v', 'wire drive_csi = pe1;', 'wire drive_csi = pe1 | out_en;'),
    ('mcb_base.v', "assign pe2 = drive_csi ? hs_q : 1'bZ;", "assign pe2 = pe_oe ? hs_q : 1'bZ;"),
    ('mcb_base.v', "assign pe_d = pe_oe ? pe_q : 8'hZZ;", "assign pe_d = pe_oe ? pe_q : 8'h00;"),        # D always an output
    ('mcb_osc.v', '    input             pe0, pe1, pe2, pe3,', '    inout             pe0, input pe1, pe2, pe3,'),   # output outside the base
    ('mcb_bus.v', '    input             pe0, pe1, pe2, pe3,', '    input             pe0, pe2, pe3, output pe1,'),
    ('mcb_out.v', '    assign out_en = st_on;', "    assign out_en = st_on;\n    assign pe1 = 1'b0;"),                 # assignment outside the base
]


@pytest.mark.parametrize('f,old,new', MUT)
def test_mutant_caught(tmp_path, f, old, new):
    d = tmp_path / 'src'
    shutil.copytree(SRC, d)
    p = d / f
    t = p.read_text(encoding='utf-8')
    assert old in t, (f, old)
    p.write_text(t.replace(old, new, 1), encoding='utf-8')
    r = run(str(d))
    assert r.returncode == 1, r.stdout
