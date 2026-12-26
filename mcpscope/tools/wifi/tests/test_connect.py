"""Connection: address (env / --host / name / error with a hint), password only from the environment, waiting for the module channel."""
import socket

import pytest

from mcpscope.tools.wifi import cli
from mcpscope.tools.wifi import cmds as K
from mcpscope.tools.wifi import connect as C

from .fakes import PW, FakeHttp, Rig, W1Loader


@pytest.fixture
def rig():
    made = []

    def mk(**kw):
        r = Rig(**kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


def test_host_order_arg_env_name_error():
    def gai_ok(name, *a):
        return [('x',)] if name == 'dpos-esp.local' else (_ for _ in ()).throw(socket.gaierror())
    assert C.resolve_host('1.2.3.4:6000', {'DPOS_ESP_HOST': 'ignored'}) == ('1.2.3.4', 6000, '--host')
    assert C.resolve_host(None, {'DPOS_ESP_HOST': '10.0.0.5'}) == ('10.0.0.5', None, 'DPOS_ESP_HOST')
    assert C.resolve_host(None, {}, gai_ok) == ('dpos-esp.local', None, 'network name')
    with pytest.raises(C.ConfigError) as e:
        C.resolve_host(None, {}, lambda *a: (_ for _ in ()).throw(socket.gaierror()), lambda s: None)
    assert 'DPOS_ESP_HOST' in str(e.value) and 'DHCP' in str(e.value)


def test_resolve_retries_lost_first_answer():
    """F1.4-D: the first name request is lost — a retry finds the module; a pause between rounds, RESOLVE_TRIES rounds in total."""
    calls, pauses = [], []

    def late(name, *a):
        calls.append(name)
        if len(calls) < 3:
            raise socket.gaierror()
        return [('x',)]
    assert C.resolve_host(None, {}, late, pauses.append) == ('dpos-esp', None, 'network name')
    assert pauses == [C.RESOLVE_PAUSE_S]
    calls.clear(), pauses.clear()
    with pytest.raises(C.ConfigError):
        C.resolve_host(None, {}, lambda n, *a: calls.append(n) or (_ for _ in ()).throw(socket.gaierror()), pauses.append)
    assert len(calls) == 2 * C.RESOLVE_TRIES and len(pauses) == C.RESOLVE_TRIES - 1


def test_no_host_clear_error_and_no_network(capsys):
    errs = []
    rc = cli.main(['info'], env={'DPOS_WIFI_PASS': PW}, out=lambda s: None, err=errs.append, resolver=lambda *a: (_ for _ in ()).throw(socket.gaierror()), sleep=lambda s: None)
    assert rc == K.ARGS and 'DPOS_ESP_HOST' in errs[0] and 'was not contacted' in errs[0] and PW not in errs[0]


def test_ipv6_or_bad_port_refused():
    with pytest.raises(C.ConfigError):
        C.split_host('a:b:c')
    with pytest.raises(C.ConfigError):
        C.split_host('host:xx')


def test_password_only_from_env(rig):
    r = rig()
    assert r.run(['info'], env={'DPOS_WIFI_PASS': None}) == K.ARGS
    assert 'DPOS_WIFI_PASS' in r.text() and r.relay.connections == 0 and r.http.seen == []


# ---- a module set up without a password (0.16.0+, change note Ч-049 §7): said by an EMPTY DPOS_WIFI_PASS, never guessed
def test_unset_password_is_not_a_try_without_one_and_the_hint_names_the_empty_value(rig):
    r = rig(http=FakeHttp(password=''), password='')                # the module would let anybody in
    assert r.run(['info'], env={'DPOS_WIFI_PASS': None}) == K.ARGS
    assert 'empty value' in r.text() and 'without a password' in r.text() and r.relay.connections == 0 and r.http.seen == []


def test_empty_password_works_with_a_module_without_one(rig):
    r = rig(http=FakeHttp(password=''), password='')
    assert r.run(['info']) == K.OK, r.text()
    assert r.http.auth_seen and not any(r.http.auth_seen) and set(r.relay.open_lines) == {b'DPOSAUTH'}


def test_empty_password_refused_by_a_module_that_has_one(rig):
    r = rig(http=FakeHttp(password=PW), password='', relay_password=PW)
    assert r.run(['info']) == K.AUTH
    assert 'asks for one' in r.text() and PW not in r.text() and r.relay.connections == 0
    r = rig(http=FakeHttp(password=''), password='', relay_password=PW)     # the port 5350 side of the same refusal
    assert r.run(['info']) == K.AUTH
    assert 'asks for one' in r.text() and PW not in r.text() and r.relay.seen == [] and r.relay.auth_failures == 2


@pytest.mark.parametrize('flag', ['--password', '--pass', '--pw', '--password=hunter2-secret'])
def test_password_on_command_line_refused_without_echo(rig, flag):
    r = rig()
    argv = ['info', flag] + ([] if '=' in flag else ['hunter2-secret'])
    assert r.run(argv) == K.ARGS
    assert 'hunter2-secret' not in r.text() and r.relay.connections == 0 and r.http.seen == []


def test_unknown_option_does_not_echo_value(rig):
    r = rig()
    assert r.run(['info', '--frobnicate', 'hunter2-secret']) == K.ARGS
    assert 'hunter2-secret' not in r.text()


def test_wrong_password_http_401_no_wait(rig):
    r = rig(http=FakeHttp(password='other-module-pass'), password=PW)        # the module password is different
    assert r.run(['info']) == K.AUTH
    t = r.text()
    assert 'did not accept the password' in t and PW not in t and 'other-module-pass' not in t
    assert r.relay.connections == 0                                          # TCP was not opened: the password was already rejected at HTTP


def test_wrong_password_tcp(rig):
    r = rig(relay_password='another-pass-for-relay')               # HTTP accepts, DPOSAUTH does not
    assert r.run(['info']) == K.AUTH
    t = r.text()
    assert 'password not accepted' in t and PW not in t and 'another-pass-for-relay' not in t
    assert r.relay.seen == []


def test_channel_not_ready_waits_then_ok(rig):
    r = rig(http=FakeHttp(ready_after=3))
    assert r.run(['info']) == K.OK
    t = r.text()
    assert 'module channel not up yet' in t and 'module channel is up' in t and 'loader' in t
    assert r.http.polls == 4 and r.relay.connections >= 1


def test_channel_never_ready_stops_before_loader(rig):
    r = rig(http=FakeHttp(ready_after=10 ** 6))
    assert r.run(['info', '--wait', '10']) == K.NOTREADY
    assert 'module channel not up yet' in r.text() and 'did not get it within' in r.text()
    assert r.relay.connections == 0 and r.relay.seen == []


def test_instrument_off_reported(rig):
    r = rig(http=FakeHttp(on=False))
    assert r.run(['status', '--wait', '6']) == K.NOTREADY
    assert 'device is off' in r.text() and r.relay.connections == 0


def test_module_down_reported(rig):
    r = rig()
    r.http.stop()
    assert r.run(['status', '--wait', '4']) == K.NOTREADY
    assert 'does not answer over HTTP' in r.text() and r.relay.connections == 0


def test_wait_zero_skips_http(rig):
    r = rig(http=FakeHttp(ready_after=10 ** 6))
    assert r.run(['info', '--wait', '0']) == K.OK
    assert r.http.seen == []


def test_old_module_without_spi_stat_goes_direct(rig):
    class Old(FakeHttp):
        def handle(self, method, path, q, body):
            return (404, 'no such uri') if path == '/api/spi/stat' else super().handle(method, path, q, body)
    r = rig(http=Old())
    assert r.run(['info']) == K.OK and 'could not be read' in r.text()
