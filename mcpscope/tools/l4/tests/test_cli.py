"""The cli wrapper: installers l3/esp_ctl/l1 with `--port wifi`; the password only from the environment or the keyboard; "USB only" refusals."""
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import fake_loader as FL2
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import fake_loader as F3
from mcpscope.tools.l3.tests import common as C3
from mcpscope.tools.l4 import cli
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.l4 import wifi_link as W

from .l4common import PW, Clock


def run(argv, fake, tmp_path, monkeypatch, password=PW.decode(), getpass_fn=None, relay_kw=None, relay_pw=PW):
    monkeypatch.setenv('DPOS_ROLLOUT_OK', '1')
    clk = Clock()
    outs, errs = [], []
    with FM.WifiRelay(fake, relay_pw, sleep=getattr(fake, 'advance', None) or (lambda dt: None), **(relay_kw or {})).start() as r:
        env = {'DPOS_WIFI_PASS': password} if password is not None else {}
        rc = cli.main([a.replace('@PORT', 'wifi:127.0.0.1:%d' % r.port) for a in argv], env=env, getpass_fn=getpass_fn,
                      out=outs.append, err=errs.append, sleep=clk.sleep, now=clk)
        return rc, outs, errs, r


def test_l3_install_over_wifi(tmp_path, monkeypatch):
    rel = C3.make_release(tmp_path / 'rel', seed=1, version='1.0', designs=('FAST',))
    fake = C3.new_fake()
    rc, outs, errs, r = run(['l3', 'install', '--port', '@PORT', '--name', 'MCP', '--src', rel, '--rollback-dir', str(tmp_path / 'rb'), '--yes'],
                            fake, tmp_path, monkeypatch)
    assert rc == 0, (outs, errs)
    assert C3.state(fake) == A.WHOLE and r.connections == 1 and r.auth_failures == 0
    blob = '\n'.join(outs + errs)
    assert PW.decode() not in blob
    for dp, _, fs in os.walk(tmp_path / 'rb'):                       # the run journal — also without the password
        for f in fs:
            assert PW not in open(os.path.join(dp, f), 'rb').read()


def test_dry_run_does_not_ask_password(tmp_path, monkeypatch):
    rel = C3.make_release(tmp_path / 'rel', seed=1)
    asked = []
    rc, outs, errs, r = run(['l3', 'install', '--port', '@PORT', '--name', 'MCP', '--src', rel, '--rollback-dir', str(tmp_path / 'rb'), '--dry-run'],
                            C3.new_fake(), tmp_path, monkeypatch, password=None, getpass_fn=lambda p: asked.append(p) or 'x')
    assert rc == 0 and asked == [] and r.connections == 0


def test_password_from_keyboard_when_no_env(tmp_path, monkeypatch):
    asked = []
    fake = C3.new_fake()
    rc, outs, errs, r = run(['l3', 'remove', '--port', '@PORT', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb')], fake, tmp_path, monkeypatch,
                            password=None, getpass_fn=lambda p: asked.append(p) or PW.decode())
    assert len(asked) == 1 and r.auth_failures == 0 and r.connections >= 1


def test_empty_env_password_is_the_module_without_a_password_and_is_not_asked(tmp_path, monkeypatch):
    asked = []
    rc, outs, errs, r = run(['l3', 'remove', '--port', '@PORT', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb')], C3.new_fake(), tmp_path, monkeypatch,
                            password='', getpass_fn=lambda p: asked.append(p) or 'typed', relay_pw=b'')
    assert asked == [] and r.auth_failures == 0 and r.connections >= 1 and set(r.open_lines) == {b'DPOSAUTH'}


def test_keyboard_question_says_what_enter_alone_means(tmp_path, monkeypatch):
    asked = []
    rc, outs, errs, r = run(['l3', 'remove', '--port', '@PORT', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb')], C3.new_fake(), tmp_path, monkeypatch,
                            password=None, getpass_fn=lambda p: asked.append(p) or '', relay_pw=b'')
    assert len(asked) == 1 and 'without a password' in asked[0] and r.auth_failures == 0 and set(r.open_lines) == {b'DPOSAUTH'}


def test_wrong_password_clear_message(tmp_path, monkeypatch):
    fake = C3.new_fake()
    rc, outs, errs, r = run(['l3', 'remove', '--port', '@PORT', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb')], fake, tmp_path, monkeypatch,
                            password='not-the-password')
    assert rc != 0 and r.seen == []
    assert 'not-the-password' not in '\n'.join(outs + errs) and PW.decode() not in '\n'.join(outs + errs)


def test_esp_state_over_wifi_and_usb_only_refused(tmp_path, monkeypatch):
    fake = FL2.FakeLoaderL2()
    rc, outs, errs, r = run(['esp', 'state', '--port', '@PORT'], fake, tmp_path, monkeypatch)
    assert rc == 0, (outs, errs)
    assert 0x0530 in r.cmds()
    for sub in ('net-forget', 'restart', 'fw-stat', 'probe', 'fw-cancel', 'net-set', 'ap-pass'):
        fake2 = FL2.FakeLoaderL2()
        rc, outs, errs, r = run(['esp', sub, '--port', '@PORT', '--rollback-dir', str(tmp_path / 'rb')], fake2, tmp_path, monkeypatch)
        assert rc == 1 and 'USB only' in '\n'.join(errs), sub
        assert r.connections == 0 and r.seen == []


def test_l1_first_and_zap6_usb_only(tmp_path, monkeypatch):
    for sub in ('first', 'zap6'):
        rc, outs, errs, r = run(['l1', sub, '--port', '@PORT', '--rollback-dir', str(tmp_path / 'rb')], C3.new_fake(), tmp_path, monkeypatch)
        assert rc == 1 and 'USB only' in '\n'.join(errs) and r.connections == 0


def test_l1_update_uses_wifi_link(tmp_path, monkeypatch):
    """l1 `update --port wifi`: the link constructor is replaced for the duration of the call and restored."""
    from mcpscope.tools.l1 import fake_loader as F1
    from mcpscope.tools.l1 import manifest as M
    new = F1.make_image('2.0.0-new', 9000, 2)
    f = tmp_path / 'new.bin'
    f.write_bytes(new)
    clock = F1.Clock()
    fake = F1.FakeLoader(F1.MemStorage({M.LOADER: F1.make_image('1.0.0-old', 6000, 1)}), clock, F1.Operator('confirm', 0.0))
    real = L.DposLink
    monkeypatch.setattr('time.sleep', lambda dt: clock.sleep(dt))        # l1 main sleeps with the real time.sleep → the fake loader clock
    monkeypatch.setattr('time.monotonic', lambda: clock())
    rc, outs, errs, r = run(['l1', 'update', '--port', '@PORT', '--new', str(f), '--rollback-dir', str(tmp_path / 'rb')], fake, tmp_path, monkeypatch,
                            relay_kw={})
    assert L.DposLink is real
    assert rc == 0, (rc, outs, errs)
    assert r.connections >= 1 and 0x0520 in r.cmds()


def test_non_wifi_port_not_handled(tmp_path, monkeypatch):
    rc, outs, errs, r = run(['l3', 'remove', '--port', 'usb', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb')], C3.new_fake(), tmp_path, monkeypatch)
    assert rc == 4 and r.connections == 0
