"""Shared isolation: the global record-cancel flag (usbrec.CANCEL) must not leak between tests."""
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))


@pytest.fixture(autouse=True)
def _reset_usbrec_cancel():
    try:
        from dpos2 import usbrec
    except Exception:                                 # noqa: BLE001  (no build/module — nothing to reset)
        yield
        return
    usbrec.CANCEL.clear()
    yield
    usbrec.CANCEL.clear()


@pytest.fixture(autouse=True)
def _no_so_check(monkeypatch):
    """T-032: the mcp2_accept bench checks/rebuilds _dps2usb.so before a run; tests do not need that (the check itself is tested by test_t032_stand)."""
    monkeypatch.setenv('DPOS_SO_CHECK', '0')
