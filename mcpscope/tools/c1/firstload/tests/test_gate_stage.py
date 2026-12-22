"""F1-S: stage of the FPGA design "pins" gate record. The first-load scenario accepts only the full record (pass, author and review);
the app build with a design before review (build.py --design-gate-author) — the author's record "pass-author". The C1TEST folder does not
depend on the stage: only the USERCODE is taken from the record."""
import copy
import hashlib
import json
import os

import pytest

from mcpscope.tools.c1.firstload import gate as G

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '../../../../..'))
REC = os.path.join(ROOT, 'mcpscope/ref/f11/int/gate_pins_author.json')   # F1.1-S: author's record of the F1.1-A design (before review)
DESIGN = os.path.join(ROOT, 'mcpscope/ref/f11/int/0000F101.bin')          # F1.1-A: build p1r1 without SSRAM, b44b46d2…a915
# F1 (previous design 1cc9c404…ed5b): the "pass" record after review and the rebuild from it — history, checked on its own files
REC_F1 = os.path.join(ROOT, 'mcpscope/ref/f1/int/gate_pins_author.json')
DESIGN_F1 = os.path.join(ROOT, 'mcpscope/ref/f1/int/0000F101.bin')


def _sha(path=DESIGN):
    return hashlib.sha256(open(path, 'rb').read()).hexdigest()


def test_author_record_refused_for_first_load():
    doc = G.load(REC)
    with pytest.raises(G.GateError, match='pass'):
        G.check(doc, _sha())                         # by default — the full record (first load, installation)


def test_author_record_accepted_for_app_build_only():
    e = G.check(G.load(REC), _sha(), stage='author')
    assert e['usercode'] == '0x0000F101' and e['pins_gate'] == 'pass-author'


@pytest.mark.parametrize('field,value', [('pins_gate', 'fail'), ('discrepancies', 1), ('author', {'discrepancies': 2}),
                                         ('author', None), ('usercode', None)])
def test_author_stage_still_strict(field, value):
    doc = copy.deepcopy(G.load(REC))
    doc['entries'][0][field] = value
    with pytest.raises(G.GateError):
        G.check(doc, _sha(), stage='author')


def test_bad_stage_name():
    with pytest.raises(G.GateError):
        G.check(G.load(REC), _sha(), stage='review')


def test_app_folder_inputs_same_for_both_stages(tmp_path):
    """build.design_from_gate: the author's record and a (future) full record with the same checksum and USERCODE give the same —
    design bytes, build number 0xF101, USERCODE, file name in the folder. So a rebuild with the "pass" record after review gives the
    same folder (APP.BIN/APP.INF checksums) as recorded in mcpscope/ref/f11/int/FILES_FOR_DEVICE.sha256."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'mcpscope/tools/c1/app'))
    import build as B
    full = copy.deepcopy(G.load(REC))
    full['entries'][0].update(pins_gate='pass', review={'discrepancies': 0, 'tool_sha256': '0' * 64})
    p = tmp_path / 'full.json'
    p.write_text(json.dumps(full))
    a = B.design_from_gate(DESIGN, REC, 'author')
    f = B.design_from_gate(DESIGN, str(p))
    assert a == f and a[1] == 0xF101 and a[3] == 'FPGA/0000F101.FPG'
    with pytest.raises(G.GateError):
        B.design_from_gate(DESIGN, REC)              # without --design-gate-author the author's record is not valid


PASS = os.path.join(ROOT, 'mcpscope/ref/f1/int/gate_pins.json')


def test_new_design_not_in_f1_pass_record():
    """F1.1-S: the F1 "pass" record is not valid for the new design (different checksum) — the first load of the new design before the "pass"
    record after review refuses; the F1.1 author's record too (stage full)."""
    with pytest.raises(G.GateError, match='checksum'):
        G.check(G.load(PASS), _sha())
    with pytest.raises(G.GateError):
        G.check(G.load(REC), _sha())


def test_pass_record_accepted_by_first_load():
    """F1-S completion: the design's "pass" gate record after review is accepted by the first-load scenario (step 0, before
    contacting the module); USERCODE 0x0000F101; without this design's checksum — refusal."""
    from mcpscope.tools.c1.firstload import scenario as SC
    data = open(DESIGN_F1, 'rb').read()
    f = SC.FirstLoad(data, '0000F101.bin', G.load(PASS), 'C1TEST', 'BASE', module_factory=None, loader_factory=None,
                     log=lambda s: None)
    f.check_gate()
    assert f.usercode == 0x0000F101 and G.check(G.load(PASS), _sha(DESIGN_F1))['review']['discrepancies'] == 0
    f2 = SC.FirstLoad(data + b'\0', 'x.bin', G.load(PASS), 'C1TEST', 'BASE', None, None, log=lambda s: None)
    with pytest.raises(SC.Refuse):
        f2.check_gate()


def test_pass_record_builds_same_folder_as_author_record():
    """A rebuild without --design-gate-author from the "pass" record gives the same build inputs as the author's record (folder checksums are the same,
    checked: ref/f1/int/rebuild_pass.sha256 = FILES_FOR_DEVICE.sha256)."""
    import sys
    sys.path.insert(0, os.path.join(ROOT, 'mcpscope/tools/c1/app'))
    import build as B
    assert B.design_from_gate(DESIGN_F1, PASS) == B.design_from_gate(DESIGN_F1, REC_F1, 'author')
    want = open(os.path.join(ROOT, 'mcpscope/ref/f1/int/FILES_FOR_DEVICE.sha256')).read()
    got = open(os.path.join(ROOT, 'mcpscope/ref/f1/int/rebuild_pass.sha256')).read()
    assert want == got
