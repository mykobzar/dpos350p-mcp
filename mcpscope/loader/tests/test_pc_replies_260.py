"""The PC hears from loader 3.0.0 exactly what 2.6.0 said - byte for byte over one command sequence (pc_replies.py)."""
import json
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import old260  # noqa: E402


def test_replies_equal_260(tmp_path):
    r7j = os.path.join(HERE, '..', '..', '..', 'patch', 'build', 'DPOSMCP-launcher8-r7j.BIN')
    if not os.path.exists(r7j):
        pytest.skip('no DPOSMCP-launcher8-r7j.BIN (an earlier program, not in this repository)')
    ldr = old260.tree(str(tmp_path / 'old'))
    if ldr is None:
        pytest.skip('no commit %s in git' % old260.COMMIT)
    got = []
    for name, folder in (('b260', ldr), ('b300', os.path.join(HERE, '..'))):
        (tmp_path / name).mkdir()
        got.append(json.loads(old260.run(os.path.join(HERE, 'pc_replies.py'), folder, tmp_path / name)))
    old, new = got
    assert len(old) > 1500 and [x[0] for x in old] == [x[0] for x in new]
    diff = [(a, b) for a, b in zip(old, new) if a != b]
    assert not diff, diff[:5]
