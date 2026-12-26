"""T8 task A7 for the installer through the loader (esp_installer): an image without compiled-in passwords (0.16.0+) is sent only when
the running firmware reports the stored passwords — DSC1 of a module 0.16.0+, or the HTTP status of the bridge 0.15.1 (`--host`); on
trial it is confirmed only if it started SET UP. A LOCKED trial is not confirmed, not even tried twice, and returns by itself."""
import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2.tests.common import PW, Rig
from mcpscope.tools.m0 import modhttp as MH

T8 = dict(esp_setup=True, module_t8=True)


class Http:
    """What `GET /api/status` of the bridge answers (fields the guard reads)."""

    def __init__(self, version='0.15.1', **cfg):
        self.doc, self.calls, self.pw, self.fail = {'version': version, 'cfg': cfg}, 0, None, None

    def status(self):
        self.calls += 1
        if self.fail:
            raise self.fail
        return self.doc


def boots_as(r, state, **kw):
    """The new firmware starts in `state` (the logic model is new after the restart) and answers frame 11 as 0.16.0."""
    def hook():
        r.loader.module_t8 = True
        FL.module_setup(r.mod, state, **kw)
    r.mod.hook_on_boot = hook


def run_with_host(r, http, tmp_path, *extra):
    pwf = tmp_path / 'pw'
    pwf.write_text(PW + '\n')
    pwf.chmod(0o600)

    def factory(host, pw, port):
        http.pw = pw
        return http
    return r.run('--host', '192.0.2.7', '--pass-file', str(pwf), *extra, client_factory=factory)


def sent(r):
    return P.ESP_FW_BEGIN in [c for c, _, _ in r.loader.cmd_log]


# ---------------------------------------------------------------- from the bridge 0.15.1 (reports over HTTP only)
def test_bridge_without_host_refused(tmp_path):
    r = Rig(tmp_path, version='0.16.0', old='0.15.1', loader_kw=dict(esp_setup=True))
    assert r.run() == 1
    assert '--host' in r.text() and 'nothing changed' in r.text() and not sent(r)


@pytest.mark.parametrize('seed', ['ok', 'ap_kept'])
def test_bridge_with_seed_installed_and_confirmed(tmp_path, seed):
    r = Rig(tmp_path, version='0.16.0', old='0.15.1', loader_kw=dict(esp_setup=True))
    boots_as(r, 'set_up')
    h = Http(admin_set=True, seed=seed)
    assert run_with_host(r, h, tmp_path) == 0, r.text()
    assert r.mod.run['version'] == '0.16.0' and r.mod.confirms == 1 and h.calls == 1 and h.pw == PW
    assert PW not in r.text()


@pytest.mark.parametrize('cfg,word', [
    (dict(admin_set=True, seed='pending'), 'cfg.seed'), (dict(admin_set=True, seed='mismatch'), 'cfg.seed'),
    (dict(admin_set=False, seed='ok'), 'cfg.admin_set'), (dict(), 'cfg.admin_set')])
def test_bridge_that_did_not_store_refused(tmp_path, cfg, word):
    r = Rig(tmp_path, version='0.16.0', old='0.15.1', loader_kw=dict(esp_setup=True))
    assert run_with_host(r, Http(**cfg), tmp_path) == 1
    assert word in r.text() and not sent(r) and r.mod.run['version'] == '0.15.1'


def test_host_is_another_module_or_silent_refused(tmp_path):
    r = Rig(tmp_path / 'a', version='0.16.0', old='0.15.1', loader_kw=dict(esp_setup=True))
    assert run_with_host(r, Http(version='0.15.0', admin_set=True, seed='ok'), tmp_path / 'a') == 1
    assert 'not the same module' in r.text() and not sent(r)
    r = Rig(tmp_path / 'b', version='0.16.0', old='0.15.1', loader_kw=dict(esp_setup=True))
    h = Http(admin_set=True, seed='ok')
    h.fail = MH.ModuleLost('no route')
    assert run_with_host(r, h, tmp_path / 'b') == 1 and 'over HTTP' in r.text() and not sent(r)


def test_host_not_read_for_an_image_with_passwords(tmp_path):
    r = Rig(tmp_path, version='0.15.1', old='0.15.0')
    h = Http()
    assert run_with_host(r, h, tmp_path) == 0, r.text()
    assert h.calls == 0 and h.pw is None


# ---------------------------------------------------------------- from 0.16.0 (reports in DSC1)
def test_set_up_module_updated_without_host(tmp_path):
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, 'set_up', home=b'HOME')
    boots_as(r, 'set_up', home=b'HOME')
    assert r.run() == 0, r.text()
    assert r.mod.run['version'] == '0.16.1' and r.mod.confirms == 1


@pytest.mark.parametrize('home', [b'HOME', None])
def test_module_set_up_without_a_password_updated(tmp_path, home):
    """The user chose no password (change note Ч-049 §7): DSC1 flag 10 instead of flag 7. Set up all the same — sent and confirmed."""
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, 'set_up', home=home, admin=None, ap=None)
    boots_as(r, 'set_up', home=home, admin=None, ap=None)
    assert r.run() == 0, r.text()
    assert r.mod.run['version'] == '0.16.1' and r.mod.confirms == 1 and 'NO LOGIN by the stored choice' in r.text()


def test_trial_of_a_module_without_a_password_that_lost_the_choice_not_confirmed(tmp_path):
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, 'set_up', admin=None, ap=None)
    boots_as(r, 'never_set_up', home=None, ap=None)
    assert r.run() == 2
    assert 'not set up' in r.text() and 'confirm' not in r.loader.events and r.mod.confirms == 0


@pytest.mark.parametrize('state', ['never_set_up', 'locked'])
def test_module_that_is_not_set_up_refused(tmp_path, state):
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, state)
    assert r.run() == 1
    assert ('cfg.setup_state' in r.text() or 'cfg.admin_set' in r.text()) and not sent(r)


# ---------------------------------------------------------------- the trial
@pytest.mark.parametrize('loader_kw', [T8, dict(esp_setup=False, module_t8=True)], ids=['loader-3.1.0', 'loader-3.0.0'])
def test_locked_trial_not_confirmed_and_returns(tmp_path, loader_kw):
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=loader_kw)
    FL.module_setup(r.mod, 'set_up', home=b'HOME')
    boots_as(r, 'locked')
    assert r.run() == 2
    t = r.text()
    assert 'LOCKED' in t and 'NOT confirmed' in t and 'within 300 s' in t and 'do not confirm again' in t
    assert 'confirm' not in r.loader.events and r.mod.confirms == 0
    assert 'self-rollback happened' in t and r.mod.run['version'] == '0.16.0' and not r.mod.pending


def test_never_set_up_trial_not_confirmed(tmp_path):
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, 'set_up', home=b'HOME')
    boots_as(r, 'never_set_up', home=None)
    assert r.run() == 2
    assert 'not set up' in r.text() and 'confirm' not in r.loader.events and r.mod.confirms == 0


def test_confirm_refused_as_locked_is_not_repeated(tmp_path, monkeypatch):
    """The check before the confirmation is switched off: the loader itself (detail 29) refuses, once."""
    r = Rig(tmp_path, version='0.16.1', old='0.16.0', loader_kw=T8)
    FL.module_setup(r.mod, 'set_up', home=b'HOME')
    boots_as(r, 'locked')
    monkeypatch.setattr(EI, 'pre_confirm_checks', lambda esp, img, first=False: ([], esp.state()))
    assert r.run() == 2
    assert [c for c in r.loader.cmd_log if c[0] == P.ESP_FW_CONFIRM] == [(P.ESP_FW_CONFIRM, L.E_STATE, 29)]
    assert 'do not confirm again' in r.text() and r.mod.confirms == 0 and 'confirm' not in r.loader.events


# ---------------------------------------------------------------- 0.15.x without a home network (review of bc7113a8)
@pytest.mark.parametrize('host', [False, True])
def test_0150_without_home_network_refused_before_sending(tmp_path, host):
    """0.15.0 with no home network would start 0.16.0 as NEVER SET UP (not LOCKED): the processor may confirm such a trial, and the
    module would stay with the public access point. So the refusal comes BEFORE the image is sent, home network or not."""
    r = Rig(tmp_path, version='0.16.0', old='0.15.0', loader_kw=dict(esp_setup=True))
    boots_as(r, 'never_set_up', home=None)                          # what would happen if the image were sent
    rc = run_with_host(r, Http(version='0.15.0', home_configured=False), tmp_path) if host else r.run()
    assert rc == 1 and not sent(r) and r.mod.run['version'] == '0.15.0' and not r.mod.pending
    assert ('cfg.admin_set' if host else '--host') in r.text() and r.loader.events == []
