"""T8 task A5, PC side (loader 3.1.0, module 0.16.0): esp_ctl admin-pass and factory-reset against the fake loader with the REAL logic of
the module (cfg_logic.c, auth_logic.c). The password never reaches the command line, the output or the journal; both commands end with
the hint that the module has to be restarted; refusals name what to do next."""
import os

import pytest

from mcpscope.tools.l2 import esp_ctl as EC
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2.tests.test_ctl import Rig

NEW = 'New-Admin#Pass-4711'
AP = b'model access point'
OLD = b'model-admin-0160'


def rig(tmp_path, state='set_up', home=b'HOME', ap=AP, operator=None, version='0.16.0', admin=OLD, open_ap=False, **kw):
    kw.setdefault('esp_setup', True)
    kw.setdefault('module_t8', True)
    r = Rig(tmp_path, module=FL.make_module(version), operator=operator or FL.Operator('confirm'), **kw)
    r.ld.restart_ok = True
    if kw['module_t8']:
        FL.module_setup(r.ld.mod, state, home=home, ap=ap, admin=admin, open_ap=open_ap)
    with open(r.pwfile, 'w') as f:
        f.write(NEW + '\n')
    return r


def nv(r, key, ns=b'espcfg'):
    return FL.module_nv(r.ld.mod, ns, key)


def no_password(r, pw=NEW):
    assert pw not in r.text() and pw not in repr(r.ld.cmd_log) and pw not in ' '.join(os.listdir(r.tmp))


# ---------------------------------------------------------------- admin-pass
def test_admin_pass_from_file_stored_and_restart_hint(tmp_path):
    r = rig(tmp_path)
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 0, r.text()
    assert nv(r, b'admin_pass') == NEW.encode() and r.ld.seen_passwords == [NEW.encode()]
    t = r.text()
    assert 'admin password stored' in t and 'takes effect after the ESP module restarts' in t and 'esp_ctl.py restart' in t
    assert r.getpass_calls == [] and (P.ESP_NET_SET, 0, 0) in r.ld.cmd_log
    no_password(r)


def test_admin_pass_from_keyboard_typed_twice(tmp_path):
    r = rig(tmp_path)
    assert r.run('admin-pass', getpass_pw=NEW) == 0, r.text()
    assert len(r.getpass_calls) == 2 and nv(r, b'admin_pass') == NEW.encode()
    no_password(r)


def test_admin_pass_two_different_entries_refused_before_the_device(tmp_path):
    r = rig(tmp_path)
    answers = iter([NEW, NEW + 'x'])
    rc = EC.main(['admin-pass', '--rollback-dir', str(tmp_path / 'rb'), '--go'], link_factory=lambda: r.ld, out=r.out.append, err=r.err.append,
                 getpass_fn=lambda prompt: next(answers)) if _env() else None
    assert rc == 1 and 'differ' in r.text() and r.ld.cmd_log == [] and nv(r, b'admin_pass') == OLD
    no_password(r)


def _env():
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    return True


def test_admin_pass_never_on_the_command_line(tmp_path):
    r = rig(tmp_path)
    for extra in (['--password', NEW], ['--pass', NEW], [NEW]):
        assert r.run('admin-pass', *extra) == 4
    assert r.ld.cmd_log == [] and nv(r, b'admin_pass') == OLD


@pytest.mark.parametrize('pw,word', [('short77', '8…63'), ('with space 1', 'without spaces'), ('x' * 64, '8…63')])
def test_admin_pass_bad_value_refused_before_the_device(tmp_path, pw, word):
    r = rig(tmp_path)
    assert r.run('admin-pass', getpass_pw=pw) == 1
    assert word in r.text() and r.ld.cmd_log == [] and nv(r, b'admin_pass') == OLD
    no_password(r, pw)


def test_admin_pass_dry_run_and_no_rollout_env(tmp_path):
    r = rig(tmp_path)
    assert r.run('admin-pass', go=False) == 0 and 'ESP_NET_SET op 4' in r.text()
    assert r.run('admin-pass', env=False) == 4
    assert r.ld.cmd_log == [] and r.getpass_calls == []


def test_admin_pass_old_loader_has_no_bit_22(tmp_path):
    r = rig(tmp_path, esp_setup=False)
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'bit 22' in r.text() and P.ESP_NET_SET not in [c for c, _, _ in r.ld.cmd_log] and r.ld.seen_passwords == []
    no_password(r)


def test_admin_pass_old_module_not_supported_nothing_sent(tmp_path):
    r = rig(tmp_path, module_t8=False, version='0.15.0')
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'not supported by this module firmware (0.15.0)' in r.text() and r.ld.seen_passwords == []
    assert (11, 4) not in r.ld.frames
    no_password(r)


def test_admin_pass_unreadable_version_and_bad_arg_names_both_reasons(tmp_path):
    """Neither the flags nor the version say which module it is: detail 28 with the text that is true for both."""
    r = rig(tmp_path, module_t8=False, version='dev-build')
    r.ld.module_t8 = True
    FL.module_setup(r.ld.mod, 'set_up')
    assert r.run('factory-reset') == 0 and r.run('ap-pass', getpass_pw='Another-One#55') == 0
    r.ld.value_refused = 1
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'it refused the value of the new admin password' in r.text() and (P.ESP_NET_SET, P.E_UNSUPPORTED, 28) in r.ld.cmd_log


def test_admin_pass_refused_by_the_module_after_reset_is_a_value_refusal(tmp_path):
    """Return 1 of A5 (N-2): reset, no restart, then an admin password the module answers BAD_ARG to (`value_refused`: 0.16.0 as it
    is refuses no value the loader lets through) — a refusal of the value, not "needs 0.16.0"."""
    r = rig(tmp_path)
    assert r.run('factory-reset') == 0 and r.run('ap-pass', getpass_pw='Another-One#55') == 0
    r.ld.value_refused = 1
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'refused the value' in r.err[-1] and 'needs' not in r.err[-1] and nv(r, b'admin_pass') is None


def test_admin_pass_busy_other_says_try_again(tmp_path):
    r = rig(tmp_path)
    r.ld.settings_busy = 1
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'BUSY_OTHER' in r.text() and 'try again' in r.text() and nv(r, b'admin_pass') == OLD
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 0 and nv(r, b'admin_pass') == NEW.encode()
    no_password(r)


def test_admin_pass_without_ap_password_says_ap_pass_first(tmp_path):
    r = rig(tmp_path, state='never_set_up', home=None, ap=None)
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert '`ap-pass`' in r.text() and 'first' in r.text() and nv(r, b'admin_pass') is None
    no_password(r)


def test_admin_pass_second_change_before_restart_is_not_verified(tmp_path):
    r = rig(tmp_path)
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 0
    assert r.run('admin-pass', getpass_pw='Second-One!99') == 2
    assert 'OUTCOME NOT VERIFIED' in r.text() and 'log in with the new password' in r.text()
    no_password(r, 'Second-One!99')


def test_admin_pass_refused_by_the_module_names_the_rule(tmp_path):
    r = rig(tmp_path)
    r.ld.value_refused = 1
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1
    assert 'refused the value of the password' in r.text() and nv(r, b'admin_pass') == OLD


def test_admin_pass_equal_to_the_ap_password_is_stored(tmp_path):
    """The module no longer asks the two passwords to differ (FRAMES 1.7 §4): no text of the tool may promise that refusal."""
    r = rig(tmp_path, ap=b'Same-For-Both#1')
    assert r.run('admin-pass', getpass_pw='Same-For-Both#1') == 0, r.text()
    assert nv(r, b'admin_pass') == b'Same-For-Both#1' and 'must differ' not in r.text()


def test_state_shows_setup_state(tmp_path):
    for state, word in (('set_up', 'setup: set up; admin password stored'), ('never_set_up', 'NEVER SET UP'), ('locked', 'LOCKED')):
        r = rig(tmp_path / state, state=state, home=None if state == 'never_set_up' else b'HOME')
        assert r.run('state', go=False, rb=False) == 0 and word in r.text()
        assert 'NO LOGIN' not in r.text() and 'OPEN' not in r.text()
    r = rig(tmp_path / 'old', module_t8=False, version='0.15.0')
    assert r.run('state', go=False, rb=False) == 0 and 'setup:' not in r.text()


# ---------------------------------------------------------------- a module set up without a password (change note Ч-049 §7)
def test_state_names_no_login_and_open_access_point_in_words(tmp_path):
    r = rig(tmp_path / 'both', admin=None, ap=None)                        # DSC1 flags 10 and 11
    assert r.run('state', go=False, rb=False) == 0
    t = r.text()
    assert 'setup: set up; NO LOGIN by the stored choice (anyone on the same network can control the instrument)' in t
    assert 'own access point password none: OPEN by the stored choice (no password)' in t
    r = rig(tmp_path / 'login-only', admin=None)                           # no login, the access point keeps its password: flag 10 alone
    assert r.run('state', go=False, rb=False) == 0
    assert 'setup: set up; NO LOGIN' in r.text() and 'own access point password set' in r.text() and 'OPEN' not in r.text()
    r = rig(tmp_path / 'ap-only', ap=None, open_ap=True)                   # a login and an open access point: flag 11 alone
    assert r.run('state', go=False, rb=False) == 0
    assert 'setup: set up; admin password stored' in r.text() and 'none: OPEN by the stored choice' in r.text() and 'NO LOGIN' not in r.text()


def test_admin_pass_on_a_module_without_a_login(tmp_path):
    """Such a module shows none of the DSC1 flags 7…9: it is told from an old one by its version, and the password is stored."""
    r = rig(tmp_path, admin=None, ap=None)
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 0, r.text()
    assert nv(r, b'admin_pass') == NEW.encode() and nv(r, b'admin_none') is None
    no_password(r)


@pytest.mark.parametrize('home', [b'HOME', None])
def test_factory_reset_of_a_module_without_a_password(tmp_path, home):
    """Without a home network such a module shows none of the flags 0, 1, 7: the loader proves the reset by the flags 10, 11."""
    r = rig(tmp_path, admin=None, ap=None, home=home)
    assert r.run('factory-reset') == 0, r.text()
    assert stored(r) == [None] * 3 and nv(r, b'admin_none') is None and nv(r, b'ap_none') is None
    assert 'the ESP module erased its settings' in r.text() and 'Restart the module now' in r.text() and 'PUBLISHED password' in r.text()


def test_admin_pass_may_be_the_published_first_setup_password(tmp_path):
    """FRAMES 1.7 §4: the user chooses; neither the tool, the loader nor the module refuses it."""
    r = rig(tmp_path)
    assert r.run('admin-pass', getpass_pw='dpos-first-setup') == 0, r.text()
    assert nv(r, b'admin_pass') == b'dpos-first-setup'


# ---------------------------------------------------------------- factory-reset
def stored(r):
    return [FL.module_nv(r.ld.mod, b'wifi', b'ssid'), nv(r, b'admin_pass'), nv(r, b'ap_pass')]


def test_factory_reset_confirmed_on_the_screen(tmp_path):
    r = rig(tmp_path)
    assert r.run('factory-reset') == 0, r.text()
    assert stored(r) == [None] * 3 and r.ld.events == ['reset:req', 'reset:sent']
    t = r.text()
    assert 'DEVICE, SCREEN: "Reset the module?"' in t and 'hold "Reset" for 2 seconds' in t
    assert 'Restart the module now' in t and 'PUBLISHED password' in t and 'anyone nearby' in t
    assert {c for c, _, _ in r.ld.cmd_log} <= set(EL.RESET_CMDS)


@pytest.mark.parametrize('action,word', [('cancel', 'declined'), ('none', 'did not answer')])
def test_factory_reset_declined_or_unanswered_changes_nothing(tmp_path, action, word):
    r = rig(tmp_path, operator=FL.Operator(action))
    assert r.run('factory-reset') == 1
    assert word in r.text() and 'nothing changed' in r.text() and None not in stored(r)
    assert (11, 5) not in r.ld.frames
    assert r.run('factory-reset') == 1 and P.DETAIL[3] in r.text()         # not again for 60 s


def test_factory_reset_dry_run_touches_nothing(tmp_path):
    r = rig(tmp_path)
    assert r.run('factory-reset', go=False) == 0
    assert 'QUESTION ON THE DEVICE SCREEN' in r.text() and 'published password' in r.text() and r.ld.cmd_log == []
    assert r.run('factory-reset', env=False) == 4 and r.ld.cmd_log == []


def test_factory_reset_old_module_and_old_loader(tmp_path):
    r = rig(tmp_path / 'm', module_t8=False, version='0.15.0')
    assert r.run('factory-reset') == 1 and 'not supported by this module firmware (0.15.0)' in r.text() and r.ld.events == []
    r = rig(tmp_path / 'l', esp_setup=False)
    assert r.run('factory-reset') == 1 and 'bit 22' in r.text() and r.ld.events == []
    r = rig(tmp_path / 'x', module_t8=False, version='0.16.0')              # the question is asked, the module answers BAD_ARG
    assert r.run('factory-reset') == 1 and 'not supported by this module firmware' in r.text() and r.ld.rs['reason'] == 15


def test_factory_reset_busy_other_and_write_error(tmp_path):
    r = rig(tmp_path / 'b')
    r.ld.settings_busy = 1
    assert r.run('factory-reset') == 1 and 'busy (BUSY_OTHER)' in r.text() and 'try again' in r.text() and None not in stored(r)
    r = rig(tmp_path / 'w')
    r.ld.mod.upd.set('flash_ok_nvs', 1)                                    # the storage refuses writes
    assert r.run('factory-reset') == 2 and 'still holds settings' in r.text()


def test_factory_reset_module_silent_after_the_question(tmp_path):
    r = rig(tmp_path)
    orig = r.ld._confirm_reset

    def mute():
        r.ld.mute = True
        return orig()
    r.ld._confirm_reset = mute
    assert r.run('factory-reset') == 1 and 'reason 16' in r.text() and None not in stored(r)


def test_after_reset_before_restart_the_hints(tmp_path):
    """Return 2 of A2: reset done, module not restarted. admin-pass — "ap-pass first"; net-set — "restart the module first"."""
    r = rig(tmp_path)
    assert r.run('factory-reset') == 0
    assert r.run('admin-pass', '--pass-file', r.pwfile) == 1 and '`ap-pass`' in r.err[-1]
    assert r.run('net-set', '--ssid', 'HomeNet', getpass_pw='home-password-1') == 1
    assert 'restart the module first' in r.err[-1] and stored(r) == [None] * 3
    no_password(r)
    no_password(r, 'home-password-1')


# ---------------------------------------------------------------- return 1 of A5 (C-1): the reply to the request is lost
def lost_reply(tmp_path, when, wait_s, **kw):
    r = rig(tmp_path, **kw)
    r.ld.drops = [(r.ld.n + 3, when)]                                      # 1 GET_INFO, 2 ESP_STATE, 3 ESP_FACTORY_RESET
    orig = r.ld.reconnect

    def reconnect(wait=30.0):
        r.ld.advance(wait_s)                                               # the PC waited for the reply; the person at the device answered meanwhile
        return orig(wait)
    r.ld.reconnect = reconnect
    return r, r.run('factory-reset')


def test_reset_reply_lost_and_operator_confirmed_is_not_nothing_changed(tmp_path):
    r, rc = lost_reply(tmp_path, 'after', 20.0)
    assert rc == 2 and stored(r) == [None] * 3
    t = '\n'.join(r.err)
    assert 'RESULT NOT CONFIRMED' in t and 'ERASED' in t and 'restart' in t and 'nothing changed' not in t


def test_reset_reply_lost_question_still_on_the_screen_goes_on(tmp_path):
    r, rc = lost_reply(tmp_path, 'after', 0.0)
    assert rc == 0 and stored(r) == [None] * 3 and 'Restart the module now' in r.text()


def test_reset_request_lost_before_the_loader_is_nothing_changed(tmp_path):
    r, rc = lost_reply(tmp_path, 'before', 20.0)
    assert rc == 1 and 'nothing changed' in r.text() and None not in stored(r) and r.ld.events == []


def test_reset_reply_lost_and_operator_declined(tmp_path):
    r, rc = lost_reply(tmp_path, 'after', 20.0, operator=FL.Operator('cancel'))
    assert rc == 1 and 'declined' in r.text() and None not in stored(r) and (11, 5) not in r.ld.frames


def test_reset_reply_lost_and_module_did_not_answer(tmp_path):
    r = rig(tmp_path)
    orig = r.ld._confirm_reset
    r.ld.frame_drops = []

    def confirm():
        r.ld.reply_drops = list(range(r.ld.nframes + 5, r.ld.nframes + 2000))   # the reset frame arrives, every reply after it is lost
        return orig()
    r.ld._confirm_reset = confirm
    r.ld.drops = [(r.ld.n + 3, 'after')]
    o = r.ld.reconnect
    r.ld.reconnect = lambda wait=30.0: (r.ld.advance(20.0), o(wait))[1]
    rc = r.run('factory-reset')
    assert rc == 2 and 'nothing changed' not in '\n'.join(r.err)
