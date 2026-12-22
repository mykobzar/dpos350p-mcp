"""MCP v2 guide: every call from the call blocks is run on the fake device (tools/mcp2_guide_check.py)."""
import os
import pytest
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', '..', 'tools'))
import mcp2_guide_check as G  # noqa: E402

pytestmark = pytest.mark.skipif(not os.path.exists(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'dpos2', '_dps2usb.so')), reason='no _dps2usb.so: build_dps2usb.sh')


def test_guide_calls_on_fake():
    res = G.run()
    bad = [r for r in res if not r['ok']]
    assert len(res) >= 25 and not bad, bad
