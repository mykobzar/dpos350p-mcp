"""Scenario command line: model — all scenarios; device — no writes; Wi-Fi password — only from the environment."""
import pytest

from mcpscope.tools.c1.scen import run as R


def test_model_all(capsys):
    assert R.main(['--port', 'model']) == 0
    assert 'FAILED' not in capsys.readouterr().out


def test_model_stock_not_applicable_is_not_failure(capsys):
    assert R.main(['--port', 'model', '--design', 'stock']) == 0
    assert 'not applicable' in capsys.readouterr().out


def test_writes_refused_on_device():
    with pytest.raises(SystemExit, match='only with --port model'):
        R.main(['--port', 'usb', '--writes'], env={})


def test_wifi_needs_env_password():
    with pytest.raises(SystemExit, match='DPOS_WIFI_PASS.*empty value'):
        R.main(['--port', 'wifi', '--scenarios', 'ident'], env={})


def test_wifi_empty_env_password_is_a_module_without_one():
    """Set and empty — the explicit "module without a password": not refused for the password; it goes on to the module (none here)."""
    with pytest.raises(SystemExit, match='ESP MODULE NOT READY'):
        R.main(['--port', 'wifi', '--scenarios', 'ident', '--wait', '1'], env={'DPOS_WIFI_PASS': '', 'DPOS_ESP_HOST': '127.0.0.1:1', 'DPOS_ESP_HTTP_PORT': '1'})


def test_unknown_scenario():
    with pytest.raises(SystemExit, match='no such scenarios'):
        R.main(['--port', 'model', '--scenarios', 'nope'])


def test_json_output(tmp_path):
    p = tmp_path / 'r.json'
    assert R.main(['--port', 'model', '--scenarios', 'ident,regs', '--json', str(p)]) == 0
    import json
    j = json.load(open(p))
    assert [r['name'] for r in j] == ['identification', 'test registers and address auto-increment'] and all(r['ok'] for r in j)


# ---- V1: Wi-Fi by default, USB — only with an explicit flag
def test_default_port_is_wifi_needs_password():
    with pytest.raises(SystemExit, match='DPOS_WIFI_PASS'):
        R.main(['--scenarios', 'ident'], env={})


def test_default_port_wifi_no_host_gives_hint(monkeypatch):
    import socket
    from mcpscope.tools.wifi import connect as C

    def nope(*a, **k):
        raise socket.gaierror()
    orig = C.make_cfg
    # resolver=socket.getaddrinfo is bound when connect is imported (finding No. 247) — patching socket.getaddrinfo has no effect: pass it ourselves
    monkeypatch.setattr(C, 'make_cfg', lambda env, host_arg=None, **kw: orig(env, host_arg, resolver=nope, **kw))

    def no_net(*a, **k):
        raise AssertionError('the test went to the network')
    monkeypatch.setattr(C, 'wait_ready', no_net)
    monkeypatch.setattr(socket, 'getaddrinfo', no_net)
    with pytest.raises(SystemExit, match='DPOS_ESP_HOST'):
        R.main(['--scenarios', 'ident'], env={'DPOS_WIFI_PASS': 'x-test-pass'})


def test_default_wifi_module_not_reachable_says_so_and_sends_nothing(capsys):
    with pytest.raises(SystemExit, match='ESP MODULE NOT READY') as e:
        R.main(['--scenarios', 'ident', '--wait', '1'], env={'DPOS_WIFI_PASS': 'x-test-pass', 'DPOS_ESP_HOST': '127.0.0.1:1', 'DPOS_ESP_HTTP_PORT': '1'})
    assert 'x-test-pass' not in str(e.value) and 'x-test-pass' not in capsys.readouterr().out


def test_usb_only_when_explicit(monkeypatch):
    seen = []
    from mcpscope.tools.l1 import link as L

    class Stub:
        def request(self, *a, **k):
            seen.append(1)
            raise L.LinkLost('no USB (test)')

        def close(self):
            pass
    monkeypatch.setattr(L, 'DposLink', lambda spec='auto', timeout=4.0: (seen.append(spec), Stub())[1])
    try:
        R.main(['--port', 'usb', '--scenarios', 'ident'], env={})
    except Exception:       # noqa: BLE001 — only the transport choice matters
        pass
    assert seen and seen[0] == 'usb2'
