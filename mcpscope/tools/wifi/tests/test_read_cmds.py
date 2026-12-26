"""Read and start commands: info, apps, status, start (all outcomes), esp, journal, mem, screen; the password is never printed."""
import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import fake_loader as FL2
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3.tests import common as C3
from mcpscope.tools.wifi import cmds as K
from mcpscope.tools.wifi import texts as T

from .fakes import PW, FakeHttp, Rig, W1Loader


@pytest.fixture
def rig(tmp_path):
    made = []

    def mk(loader=None, **kw):
        r = Rig(loader=loader, **kw)
        made.append(r)
        return r
    yield mk
    for r in made:
        r.close()


def with_app(tmp_path, **kw):
    ld = W1Loader(**kw)
    from mcpscope.tools.l3 import installer as I
    from mcpscope.tools.l3.guard import AppPolicy
    logs = []
    ctx = I.make_ctx(ld, AppPolicy('MCP'), str(tmp_path / 'rb0'), log=logs.append, sleep=lambda dt: None, now=lambda: 0.0, stamp='s')
    I.execute(ctx, I.plan_install(ctx, I.load_source(C3.make_release(tmp_path / 'rel', seed=1, designs=('FAST',)), 'MCP'), str(tmp_path / 'rb0')))
    ld.writes.clear()
    ld.n = 0
    return ld


def test_info_loader(rig):
    r = rig()
    assert r.run(['info']) == K.OK
    t = r.text()
    assert 'answering: loader' in t and 'mcpscope-ldr4' in t and '80 %' in t and 'APP_DELETE' in t and 'LOADER_UPDATE' in t
    assert 'version 2.1.0 (0x02010000)' in t or 'version' in t
    assert PW not in t


def test_info_when_app_answers():
    from mcpscope.tools.l1 import link as L1
    info = L1.Info(bytes([2, 0, 0, 16, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0]) + b'mcpscope-c1t'.ljust(16, b'\0'))
    assert K.who(info) == 'app'
    info.proto, info.build = (1, 0), 'mcpscope-ldr4'
    assert K.who(info) == 'loader'


def test_info_app_through_wifi(rig):
    ld = W1Loader()
    ld.app_mode = True
    r = rig(loader=ld)
    assert r.run(['info']) == K.OK
    assert 'answering: app' in r.text() and 'battery' not in r.text().split('answering')[1].split('battery and app state')[0]


def test_apps_and_status(rig, tmp_path):
    ld = with_app(tmp_path)
    r = rig(loader=ld)
    assert r.run(['apps']) == K.OK
    t = r.text()
    assert 'MCP' in t and 'whole' in t and 'FAST' in t and 'Standard' in t
    ld.status_detail, ld.status_text = 7, 'ESP does not answer'
    r.out.clear()
    assert r.run(['status']) == K.OK
    t = r.text()
    assert 'AL_ESP' in t and 'ESP does not answer' in t and '20 s' in t


def test_status_plain(rig):
    r = rig()
    assert r.run(['status']) == K.OK
    assert 'loader menu is up' in r.text() and 'no start refusal' in r.text()


def test_start_success_follows_to_app(rig, tmp_path):
    r = rig(loader=with_app(tmp_path))
    assert r.run(['start', 'MCP', '--design', 'FAST']) == K.OK
    t = r.text()
    assert 'app start in progress' in t and 'app started' in t and 'mcpscope-c1t' in t
    assert r.loader.started_cmds == [b'MCP\0FAST\0']


@pytest.mark.parametrize('detail,text,must', [
    (7, 'ESP does not answer', ['AL_ESP', 'Module channel not ready', 'wait', '20 s']),
    (6, 'battery 20%: FPGA design load needs >= 50%, charge first', ['AL_BATT', '50 %']),
    (13, 'power key held by the ESP module', ['AL_KEY_HELD', 'ESP_KEY_RELEASE', 'WILL SWITCH OFF']),
    (12, 'power-button lock 0x6C still on', ['AL_LOCK_PENDING']),
    (9, 'design not recognised', ['AL_IDENT']),
    (99, 'x', ['AL_99', 'not in the PC table']),
])
def test_start_refusal_texts(rig, tmp_path, detail, text, must):
    r = rig(loader=with_app(tmp_path, start=('late', detail, text)))
    assert r.run(['start', 'MCP']) == K.REFUSED
    for m in must:
        assert m in r.text(), (m, r.text())


def test_start_refused_in_answer_key_held(rig, tmp_path):
    r = rig(loader=with_app(tmp_path, start=('now', 8, 13, 'power key held by the ESP module: Standard refused')))
    assert r.run(['start', 'MCP']) == K.REFUSED
    assert 'AL_KEY_HELD' in r.text()


def test_start_unknown_and_bad_names_send_nothing(rig, tmp_path):
    r = rig(loader=with_app(tmp_path))
    assert r.run(['start', 'NOPE']) == K.REFUSED and 'has no app NOPE' in r.text() and r.loader.started_cmds == []
    assert r.run(['start', 'bad name!']) == K.ARGS and r.loader.started_cmds == []
    assert r.run(['start', 'MCP', '--design', 'SLOW']) == K.REFUSED and 'has no FPGA design of kind' in r.text() and r.loader.started_cmds == []


def test_start_standard(rig):
    r = rig()
    assert r.run(['start', 'Standard']) == K.OK
    assert 'stock mode' in r.text() and r.loader.started_cmds == [b'\0']


def test_start_silence_after_accept_reports_failure(rig, tmp_path):
    ld = with_app(tmp_path, progress=10 ** 6)
    r = rig(loader=ld)
    assert r.run(['start', 'MCP', '--follow', '5']) == K.FAILED
    assert 'not confirmed' in r.text()


def test_esp_state_through_loader(rig):
    r = rig(loader=FL2.FakeLoaderL2())
    assert r.run(['esp']) == K.OK
    t = r.text()
    assert 'module over HTTP' in t and 'module channel is up' in t or 'SPI channel: up' in t
    assert 'ESP module firmware' in t and 0x0530 in r.relay.cmds() and PW not in t


def test_esp_channel_not_up(rig):
    r = rig(http=FakeHttp(ready_after=10 ** 6))
    assert r.run(['esp']) == K.NOTREADY
    assert 'NOT up' in r.text() and r.relay.connections == 0


def test_journal_and_module_log(rig):
    r = rig()
    assert r.run(['journal', '--module']) == K.OK
    t = r.text()
    assert 'The loader has no journal' in t and 'GET_STATUS' in t and 'SPI channel started' in t


class LogAsksLogin(FakeHttp):
    def handle(self, method, path, q, body):
        return (401, 'auth required') if path == '/api/log' else super().handle(method, path, q, body)


@pytest.mark.parametrize('pw,word', [('', 'asks for one'), (PW, 'check DPOS_WIFI_PASS')])
def test_module_journal_401_gives_the_password_hint(rig, pw, word):
    r = rig(http=LogAsksLogin(password=pw), password=pw)
    assert r.run(['journal', '--module']) == K.AUTH
    assert word in r.text() and (not pw or pw not in r.text())


def test_mem_denied_over_wifi_explained(rig):
    r = rig()
    assert r.run(['mem', '0x43700000', '16']) == K.REFUSED
    t = r.text()
    assert 'area of the loader image' in t and 'info block' in t
    r.out.clear()
    assert r.run(['mem', '0x43000000', '16']) == K.OK
    assert '43000000  00 01 02' in r.text()


def test_screen_not_over_wifi(rig):
    r = rig()
    assert r.run(['screen'], host=False) == K.NOT_OVER_WIFI
    assert 'No screenshot over Wi-Fi' in r.text() and r.relay.connections == 0 and r.http.seen == []


def test_password_never_printed_across_commands(rig, tmp_path):
    r = rig(loader=with_app(tmp_path))
    for args in (['info'], ['apps'], ['status'], ['journal', '--module'], ['mem', '0x43000000', '8'], ['esp'], ['start', 'NOPE'], ['screen']):
        r.run(args)
    assert PW not in r.text()
    for a in T.AL.values():
        assert PW not in a[1]


def test_usb_flag_does_not_touch_wifi(rig, monkeypatch):
    seen = []

    class Boom(L.Link):
        def request(self, cmd, payload=b'', timeout=None):
            seen.append(cmd)
            raise L.LinkLost('no USB (test)')

        def reconnect(self, wait_s=30.0):
            raise L.LinkLost('no USB (test)')
    monkeypatch.setattr('mcpscope.tools.l1.link.DposLink', lambda spec='auto', timeout=4.0: Boom())
    r = rig()
    assert r.run(['info', '--port', 'usb'], host=False) == K.NOTREADY
    assert seen and r.relay.connections == 0 and r.http.seen == []
