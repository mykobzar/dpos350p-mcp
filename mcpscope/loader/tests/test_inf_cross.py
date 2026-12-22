"""L3-C item 3: APP.INF parsing by the installer (mcpscope/tools/l3/appinf.py, L3-V) against the real loader parser
(src/ldr_apps.c ap_parse in the host build). The case table is mcpscope/tools/l3/tests/test_inf_rules.py CASES (L3-V).
Requirement: the installer is not more lenient than the loader in any case (what the loader calls "damaged", the installer does not
install); both match the expected verdict of the table."""
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appsmodel as AM  # noqa: E402
from mcpscope.tools.l3 import appinf as AI  # noqa: E402
from mcpscope.tools.l3.tests import test_inf_rules as R  # noqa: E402

_disk = None


def loader_damaged(raw):
    global _disk
    if _disk is None:
        _disk = AM.AppsDisk()
    if len(raw) > 2048:                       # the limit is checked by ap_check before parsing (ldr_apps.c, "APP.INF longer than 2048")
        return True, 'APP.INF longer than 2048 bytes'
    r, why, _ = _disk.parse(raw)
    return r != 0, why


def installer_damaged(raw):
    try:
        AI.parse(raw)
        return False
    except AI.InfError:
        return True


@pytest.mark.parametrize('rule,why,raw,damaged', R.CASES, ids=['%d-%s' % (c[0], c[1]) for c in R.CASES])
def test_installer_not_softer_than_loader(rule, why, raw, damaged):
    ld, reason = loader_damaged(raw)
    inst = installer_damaged(raw)
    assert not (ld and not inst), '%s: loader says damaged (%s), installer accepted' % (why, reason)
    assert ld == damaged, '%s: loader %s (%s), table %s' % (why, ld, reason, damaged)
    assert inst == damaged


def test_more_than_8_designs_both():
    files = {'APP.BIN': R.FW}
    des = {}
    for i in range(9):
        rel = 'FPGA/0000C4%02X.FPG' % i
        files[rel] = R.DES
        des['K%d' % i] = rel
    raw = AI.build('N', 't', '1', 'APP.BIN', files, designs=des, default='K0', validate=False)
    assert loader_damaged(raw)[0] and installer_damaged(raw)
