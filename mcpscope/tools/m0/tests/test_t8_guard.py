"""T8 task A7 (the T8 specification §4): the installer does not move a module to a firmware without compiled-in
passwords (0.16.0 and newer) unless the running firmware reports that the passwords are stored in the module, and does not confirm
such a firmware on trial unless it started SET UP. Fake module over HTTP (virtual time), fake loader over "USB"."""
import pytest

from mcpscope.tools.m0 import installer as I
from mcpscope.tools.m0.tests.common import Rig

BRIDGE_OK = {'admin_set': True, 'seed': 'ok', 'setup_state': None}          # what 0.15.1 reports after its restart
SET_UP = {'admin_set': True, 'setup_state': 'set_up'}
NO_LOGIN = {'admin_set': False, 'admin_none': True, 'ap_none': True, 'setup_state': 'set_up'}   # set up, the user chose no password (Ч-049 §7)
ERASED = {'admin_set': False, 'admin_none': False, 'setup_state': 'set_up'}                       # started set up, reset since, not restarted
LOCKED = {'admin_set': False, 'setup_state': 'locked'}


# ---------------------------------------------------------------- the rule itself
@pytest.mark.parametrize('new,run,cfg,ok', [
    ('0.15.1', '0.15.0', None, True),                                      # an image with compiled-in passwords: no rule
    ('0.15.1', '0.15.0', {}, True),
    ('0.16.0', '0.15.0', None, False),                                     # 0.15.0 reports nothing
    ('0.16.0', '0.15.0', {'home_configured': True}, False),
    ('0.16.0', '0.15.1', {'admin_set': True, 'seed': 'ok'}, True),
    ('0.16.0', '0.15.1', {'admin_set': True, 'seed': 'ap_kept'}, True),
    ('0.16.0', '0.15.1', {'admin_set': True, 'seed': 'pending'}, False),
    ('0.16.0', '0.15.1', {'admin_set': True, 'seed': 'mismatch'}, False),
    ('0.16.0', '0.15.1', {'admin_set': True, 'seed': 'invalid'}, False),
    ('0.16.0', '0.15.1', {'admin_set': True}, False),
    ('0.16.0', '0.15.1', {'admin_set': False, 'seed': 'ok'}, False),
    ('0.16.0', '0.15.1', {'admin_set': 'true', 'seed': 'ok'}, False),      # a string is not true
    ('0.16.0', '0.15.1', {'admin_set': 1, 'seed': 'ok'}, False),
    ('0.16.0', '0.15.1', {'admin_set': True, 'setup_state': 'set_up'}, False),   # an old firmware needs the seed report
    ('0.16.1', '0.16.0', SET_UP, True),                                    # set up already: the seed is not asked for
    ('0.16.1', '0.16.0', {'admin_set': True, 'setup_state': 'never_set_up'}, False),
    ('0.16.1', '0.16.0', LOCKED, False),
    ('0.16.1', '0.16.0', {'admin_set': True}, False),
    ('0.16.1', '0.16.0', {'admin_set': False, 'setup_state': 'set_up'}, False),   # set up at the start, no stored choice now
    ('0.16.1', '0.16.0', ERASED, False),
    ('0.16.1', '0.16.0', NO_LOGIN, True),                                  # set up without a password: the user's choice
    ('0.16.1', '0.16.0', {'admin_none': True, 'setup_state': 'set_up'}, True),
    ('0.16.1', '0.16.0', {'admin_none': 'yes', 'setup_state': 'set_up'}, False),   # a string is not true
    ('0.16.1', '0.16.0', {'admin_none': True, 'setup_state': 'never_set_up'}, False),
    ('0.16.1', '0.16.0', {'admin_none': True, 'setup_state': 'locked'}, False),
    ('0.16.1', '0.16.0', {'admin_none': True}, False),
    ('0.16.0', '0.15.1', {'admin_none': True, 'seed': 'ok'}, False),       # the bridge has compiled-in passwords: "no login" is not its word
    ('0.16.0', '0.15.1', {'admin_none': True, 'setup_state': 'set_up'}, False),
    ('0.16.0', 'weird', NO_LOGIN, False),
    ('0.17.0', '0.16.3', SET_UP, True),
    ('1.0.0', '0.15.1', {'admin_set': True, 'seed': 'ok'}, True),
    ('0.16.0', 'weird', {'admin_set': True, 'seed': 'ok'}, True),          # an unreadable running version is judged as an old one
    ('0.16.0', 'weird', SET_UP, False),
    ('sixteen', '0.15.1', {'admin_set': True, 'seed': 'ok'}, False),       # an unreadable image version is not sent
])
def test_setup_guard(new, run, cfg, ok):
    why = I.setup_guard(new, run, cfg)
    assert (why is None) == ok, why


@pytest.mark.parametrize('new,cfg,ok', [
    ('0.15.1', None, True), ('0.15.1', {'setup_state': 'locked'}, True),
    ('0.16.0', SET_UP, True), ('0.16.0', {'setup_state': 'set_up'}, True),
    ('0.16.0', NO_LOGIN, True), ('0.16.0', {'admin_none': True, 'setup_state': 'never_set_up'}, False), ('0.16.0', {'admin_none': True}, False),
    ('0.16.0', LOCKED, False), ('0.16.0', {'admin_set': True, 'setup_state': 'never_set_up'}, False),
    ('0.16.0', {'admin_set': True}, False), ('0.16.0', None, False), ('0.16.0', 'set_up', False),
])
def test_trial_guard(new, cfg, ok):
    assert (I.trial_guard(new, cfg) is None) == ok


def test_trial_guard_names_a_locked_module():
    """The "locked" branch only chooses the words (the next check refuses a locked trial as well): they say what happens next."""
    why = I.trial_guard('0.16.0', LOCKED)
    assert 'LOCKED' in why and 'within 300 s' in why and 'do not confirm again' in why
    assert 'LOCKED' not in I.trial_guard('0.16.0', {'admin_set': True, 'setup_state': 'never_set_up'})


def test_version_tuple():
    assert I.version_tuple('0.16.0') == (0, 16, 0) and I.version_tuple('0.9.12-rc1') == (0, 9, 12)
    assert I.version_tuple('') is None and I.version_tuple(None) is None and I.version_tuple('0.16') is None
    assert I.version_tuple('0.9.0') < I.NO_PASSWORDS <= I.version_tuple('0.16.0') < I.version_tuple('0.100.0')


# ---------------------------------------------------------------- the installer with a module
def rig_for(tmp_path, new, run, report):
    r = Rig(tmp_path, version=new, run_version=run, m0_running=True)
    r.mod.cfg_report = dict(report)
    return r


@pytest.mark.parametrize('run,report,word', [
    ('0.15.0', {}, 'cfg.admin_set'),                                       # the model module: no stored admin password
    ('0.15.0', {'admin_set': None, 'setup_state': None}, 'cfg.admin_set'),  # 0.15.0 as it is: the fields do not exist
    ('0.15.1', {'admin_set': True, 'seed': 'pending', 'setup_state': None}, 'cfg.seed'),
    ('0.15.1', {'admin_set': True, 'seed': 'mismatch', 'setup_state': None}, 'cfg.seed'),
    ('0.16.0', {'admin_set': True, 'setup_state': 'never_set_up'}, 'cfg.setup_state'),
    ('0.16.0', LOCKED, 'cfg.setup_state'),
    ('0.16.0', ERASED, 'cfg.admin_none'),
    ('0.16.0', {'admin_none': True, 'setup_state': 'never_set_up'}, 'cfg.setup_state'),
])
def test_image_without_passwords_refused_before_sending(tmp_path, run, report, word):
    r = rig_for(tmp_path, '0.16.1', run, report)
    try:
        assert r.run() == 1, r.text()
        assert r.mod.updates == [] and r.mod.run['version'] == run and not r.mod.pending
        assert word in r.text() and 'nothing changed' in r.text()
    finally:
        r.stop()


@pytest.mark.parametrize('run,report', [('0.15.1', BRIDGE_OK), ('0.15.1', dict(BRIDGE_OK, seed='ap_kept')), ('0.16.0', SET_UP)])
def test_installed_and_confirmed_when_the_passwords_are_stored(tmp_path, run, report):
    r = rig_for(tmp_path, '0.16.1', run, report)
    r.mod.on_boot = {'cfg_report': SET_UP}                               # the new firmware reads the stored password: SET UP
    try:
        assert r.run() == 0, r.text()
        assert r.mod.run['version'] == '0.16.1' and r.mod.confirms == 1
    finally:
        r.stop()


# ---------------------------------------------------------------- a module set up without a password (Ч-049 §7)
def no_login_rig(tmp_path, password=''):
    r = rig_for(tmp_path, '0.16.1', '0.16.0', NO_LOGIN)
    r.mod.password = password                                            # '' - the model module asks for no login
    return r


def test_module_without_a_password_updated_with_no_password_option(tmp_path):
    r = no_login_rig(tmp_path)
    r.mod.on_boot = {'cfg_report': NO_LOGIN}                             # the new firmware reads the stored choice: SET UP
    try:
        assert r.run('--no-password', pass_file=False) == 0, r.text()
        assert r.mod.run['version'] == '0.16.1' and r.mod.confirms == 1
        assert r.mod.auth_seen and not any(r.mod.auth_seen)              # no login was sent
    finally:
        r.stop()


def test_trial_without_a_password_that_is_not_set_up_is_not_confirmed(tmp_path):
    """The stored choice was not taken over (the new firmware came up NEVER SET UP): no confirmation, it returns."""
    r = no_login_rig(tmp_path)
    r.mod.on_boot = {'cfg_report': {'admin_set': False, 'admin_none': False, 'setup_state': 'never_set_up'}}
    try:
        assert r.run('--no-password', pass_file=False) == 2, r.text()
        assert r.mod.confirms == 0 and 'cfg.setup_state' in r.text()
        r.settle()
        assert r.mod.run['version'] == '0.16.0' and not r.mod.pending
    finally:
        r.stop()


def test_empty_password_is_not_taken_for_no_password(tmp_path):
    """Without --no-password an empty line from the keyboard or an empty file is refused before the module is contacted."""
    r = no_login_rig(tmp_path)
    try:
        assert r.run(pass_file=False, getpass_fn=lambda p: '') == 1
        assert '--no-password' in r.text() and r.factory_calls == [] and r.mod.auth_seen == []
        open(r.pwfile, 'w').close()
        assert r.run() == 1 and r.factory_calls == [] and r.mod.auth_seen == []
        assert r.run('--no-password') == 1 and 'exclude each other' in r.text() and r.factory_calls == []
    finally:
        r.stop()


def test_no_password_option_on_a_module_that_asks_for_one(tmp_path):
    r = no_login_rig(tmp_path, password='the-module-has-one')
    try:
        assert r.run('--no-password', pass_file=False) == 1
        assert 'this module asks for a password' in r.text() and 'nothing changed' in r.text() and r.mod.updates == []
    finally:
        r.stop()


@pytest.mark.parametrize('after', [LOCKED, {'admin_set': True, 'setup_state': 'never_set_up'}, {'admin_set': True, 'setup_state': None}])
def test_trial_that_is_not_set_up_is_not_confirmed(tmp_path, after):
    """The new firmware came up, answers with the right version and hash, but did not start SET UP: no confirmation, it returns."""
    r = rig_for(tmp_path, '0.16.1', '0.15.1', BRIDGE_OK)
    r.mod.on_boot = {'cfg_report': after}
    try:
        assert r.run() == 2, r.text()
        assert r.mod.confirms == 0 and 'cfg.setup_state' in r.text()
        r.settle()
        assert r.mod.run['version'] == '0.15.1' and not r.mod.pending
        assert r.mod.cfg_report == BRIDGE_OK                               # the model went back with what it reported before
    finally:
        r.stop()


def test_older_images_are_not_touched_by_the_rule(tmp_path):
    r = rig_for(tmp_path, '0.15.1', '0.15.0', {'admin_set': None, 'setup_state': None})
    try:
        assert r.run() == 0, r.text()
        assert r.mod.run['version'] == '0.15.1' and r.mod.confirms == 1
    finally:
        r.stop()


def test_0150_without_home_network_refused_before_sending(tmp_path):
    """Review of bc7113a8: 0.15.0 with NO home network would start 0.16.0 as NEVER SET UP, where a confirmation is possible; the
    module would stay with the public access point. Refused before the image is sent, whatever the network state."""
    r = rig_for(tmp_path, '0.16.0', '0.15.0', {'admin_set': None, 'setup_state': None, 'home_configured': False})
    r.mod.on_boot = {'cfg_report': {'admin_set': False, 'setup_state': 'never_set_up'}}
    try:
        assert r.run() == 1, r.text()
        assert r.mod.updates == [] and r.mod.run['version'] == '0.15.0' and not r.mod.pending and r.mod.confirms == 0
        assert 'cfg.admin_set' in r.text()
    finally:
        r.stop()


def test_never_set_up_trial_of_0150_is_not_confirmed_even_if_sent(tmp_path, monkeypatch):
    """The second barrier of the same case: with the check before sending switched off the trial comes up NEVER SET UP and is not
    confirmed; it returns to 0.15.0 by itself."""
    monkeypatch.setattr(I, 'setup_guard', lambda *a: None)
    r = rig_for(tmp_path, '0.16.0', '0.15.0', {'admin_set': None, 'setup_state': None})
    r.mod.on_boot = {'cfg_report': {'admin_set': False, 'setup_state': 'never_set_up'}}
    try:
        assert r.run() == 2, r.text()
        assert r.mod.confirms == 0 and 'cfg.setup_state' in r.text()
        r.settle()
        assert r.mod.run['version'] == '0.15.0' and not r.mod.pending
    finally:
        r.stop()
