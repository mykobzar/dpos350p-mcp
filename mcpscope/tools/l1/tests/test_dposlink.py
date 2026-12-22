"""L1-V: the DposLink adapter (the real link) — on a stub dposlib.client; does not access the device."""
import sys
import types

import pytest

from mcpscope.tools.l1 import link as L


class _DposError(Exception):
    def __init__(self, status, text=''):
        self.status, self.text = status, text


class _LinkError(Exception):
    pass


class _Dpos:
    calls = []
    script = []

    def __init__(self, spec, timeout=1.0):
        self.spec = spec

    def request(self, cmd, payload=b'', timeout=None):
        _Dpos.calls.append((cmd, bytes(payload), timeout))
        a = _Dpos.script.pop(0) if _Dpos.script else b'ok'
        if isinstance(a, Exception):
            raise a
        return a

    def get_info(self):
        return None

    def close(self):
        pass


@pytest.fixture(autouse=True)
def fake_dposlib(monkeypatch):
    mod = types.ModuleType('dposlib.client')
    mod.Dpos, mod.DposError, mod.LinkError = _Dpos, _DposError, _LinkError
    monkeypatch.setitem(sys.modules, 'dposlib', types.ModuleType('dposlib'))
    monkeypatch.setitem(sys.modules, 'dposlib.client', mod)
    _Dpos.calls, _Dpos.script = [], []


def test_maps_errors_and_passes_payload():
    lk = L.DposLink('auto')
    assert lk.request(0x0500, b'a', 2.0) == b'ok'
    _Dpos.script = [_DposError(13, 'no'), _LinkError('timeout'), OSError('usb')]
    with pytest.raises(L.DeviceError) as e:
        lk.request(1)
    assert e.value.status == 13 and e.value.text == 'no'
    with pytest.raises(L.LinkLost):
        lk.request(1)
    with pytest.raises(L.LinkLost):
        lk.request(1)
    assert _Dpos.calls[0] == (0x0500, b'a', 2.0)


def test_reconnect_gives_up(monkeypatch):
    lk = L.DposLink('auto')
    monkeypatch.setattr('time.sleep', lambda s: None)
    t = iter([0, 0.5, 1, 100, 100])
    monkeypatch.setattr('time.time', lambda: next(t))

    class Bad(_Dpos):
        def get_info(self):
            raise _LinkError('no')
    sys.modules['dposlib.client'].Dpos = Bad
    with pytest.raises(L.LinkLost):
        lk.reconnect(wait_s=10)
