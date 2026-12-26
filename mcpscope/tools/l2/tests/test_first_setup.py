"""First setup of the fitted module: from 0.15.0 straight to 0.16.0, no bridge 0.15.1.
REHEARSAL with the real logic of both firmware versions — `esp/main` of an earlier commit (0.15.0, `real_module.SRC_0150`) and of the working
copy (0.16.0; equal to the public sources apart from comments, checked below) — the stored settings carried over every start
(`tools/l2/real_module.py`), behind the model of loader 3.1.0 (`tools/l2/fake_loader.py`):
  esp_ctl net-forget on 0.15.0 → esp_installer --first-setup (trial starts NEVER SET UP, access point up, run stops with code 5) →
  a person sees the network → esp_installer --confirm-first-setup yes → confirmed; and every way this can go wrong."""
import os
import subprocess

import pytest

from mcpscope.tools.l2 import esp_ctl as EC
from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2 import real_module as RM
from mcpscope.tools.l2.tests.common import Rig
from mcpscope.tools.m0 import upd_model as UM

HOME = {('wifi', 'ssid'): 'HOME-NET', ('wifi', 'pass'): 'home-password-1', ('fan', 'pct'): '40'}   # the fitted module today: no access-point password
PUBLIC = UM.ROOT                                         # this repository
PUBLIC_COMMIT = 'a8955c4'                                # release/esp/release.json: the commit the published 0.16.0 image is built from
PUBLIC_IMAGE = os.path.join(PUBLIC, 'release', 'esp', 'dposesp.bin')
PUBLIC_SHA = 'f0071b6047292fb92288c3ce77c2bbaa8bfa3b12dadd375bd45fca813ef84c80'
REF = os.path.join(UM.ROOT, 'mcpscope', 'ref', 'esp0160')


@pytest.fixture(scope='session')
def sources(tmp_path_factory):
    old = RM.sources_of(RM.SRC_0150, str(tmp_path_factory.mktemp('esp-src')))
    if old is None:
        pytest.skip('commit %s (sources of 0.15.0) is not in git' % RM.SRC_0150)
    return {'0.15.0': old, '0.16.0': UM.esp_main_dir()}


class First(Rig):
    def __init__(self, tmp_path, sources, nv=HOME, operator=None, **kw):
        super().__init__(tmp_path, version='0.16.0', old='0.15.0', **kw)
        self.mod = RM.make('0.15.0', sources, nv=nv)
        # module_t8: nothing in the replies is rewritten — the real code of the running version answers
        self.loader = FL.FakeLoaderL2(module=self.mod, operator=operator or FL.Operator('confirm'), esp_setup=True, module_t8=True)
        self.loader.restart_ok = True

    def ctl(self, *args, getpass_pw=None):
        os.environ['DPOS_ROLLOUT_OK'] = '1'
        try:
            return EC.main(list(args) + ['--rollback-dir', str(self.tmp / 'rb'), '--go'], link_factory=lambda: self.loader, out=self.out.append,
                           err=self.err.append, sleep=self.loader.advance, now=lambda: self.loader.t, getpass_fn=lambda p: getpass_pw)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK', None)

    def first(self):
        return self.run('--first-setup')

    def reset(self):
        """A reset of the module (its power cut, a wake-up, a restart) and the time it takes to start."""
        self.mod.module_reset()
        self.loader.advance(self.mod.boot_s + 2)

    def answer(self, word):
        return self.run('--confirm-first-setup', word)

    def running(self):
        return self.mod.run['version'], self.mod.state_name(), self.mod.pending

    def home(self):
        return self.mod.stored().get(('wifi', 'ssid'))

    def sent(self):
        return P.ESP_FW_BEGIN in [c for c, _, _ in self.loader.cmd_log]


@pytest.fixture
def rig(tmp_path, sources):
    return lambda **kw: First(tmp_path / str(len(os.listdir(tmp_path))), sources, **kw)


def forgotten(rig, **kw):
    r = rig(**kw)
    assert r.ctl('net-forget') == 0, r.text()
    assert r.home() is None and r.running() == ('0.15.0', None, False)
    return r


def on_trial(rig, **kw):
    r = forgotten(rig, **kw)
    assert r.first() == 5, r.text()
    assert r.running() == ('0.16.0', 'never_set_up', True) and r.mod.confirms == 0
    return r


# ---------------------------------------------------------------- the sources are the real ones
def test_working_copy_logic_is_the_published_0160_apart_from_comments(tmp_path):
    """The 0.16.0 logic the rehearsal builds (working copy) against the commit the published image is built from."""
    r = subprocess.run(['git', '-C', PUBLIC, 'archive', PUBLIC_COMMIT, 'mcpscope/esp/main'], capture_output=True)
    if r.returncode:
        pytest.skip('no public repository with commit %s at %s' % (PUBLIC_COMMIT, PUBLIC))
    subprocess.run(['tar', '-x', '-C', str(tmp_path)], input=r.stdout, check=True)

    def code(path):
        return subprocess.run(['gcc', '-fpreprocessed', '-dD', '-E', '-P', path], capture_output=True, check=True).stdout
    for f in ('auth_logic.c', 'auth_logic.h', 'cfg_logic.c', 'cfg_logic.h', 'upd_logic.c', 'upd_logic.h', 'upd_esp.c', 'main.c'):
        assert code(str(tmp_path / 'mcpscope/esp/main' / f)) == code(os.path.join(UM.esp_main_dir(), f)), f


def test_0150_sources_have_no_password_keys(sources):
    """0.15.0 never writes what decides the state of 0.16.0 beside the home network: no admin password, no stored choice."""
    text = ''.join(open(os.path.join(sources['0.15.0'], f), encoding='utf-8').read() for f in ('cfg_logic.c', 'upd_esp.c', 'main.c'))
    assert 'admin_pass' not in text and 'admin_none' not in text and not os.path.exists(os.path.join(sources['0.15.0'], 'auth_logic.c'))
    assert 'cfg_port_erase("wifi", "ssid"), b = cfg_port_erase("wifi", "pass")' in text          # what net-forget erases


# ---------------------------------------------------------------- the whole way
def test_whole_way(rig):
    r = rig()
    assert r.first() == 1 and 'home network is stored' in r.text() and 'net-forget' in r.text() and not r.sent()     # net-forget forgotten
    assert r.ctl('net-forget') == 0, r.text()
    assert r.home() is None and r.mod.stored() == {('fan', 'pct'): '40'}
    assert r.first() == 5, r.text()
    t = r.text()
    assert 'DPOS-SETUP-XXXX' in t and '--confirm-first-setup yes' in t and 'NOT confirmed' in t and 'dpos-first-setup' in t
    assert r.running() == ('0.16.0', 'never_set_up', True) and r.mod.confirms == 0 and 'confirm' not in r.loader.events
    r.loader.advance(60)                                              # the person looks at the phone
    assert r.answer('yes') == 0, r.text()
    assert r.running() == ('0.16.0', 'never_set_up', False) and r.mod.confirms == 1
    assert 'NOW ON THE PHONE' in r.text() and 'http://192.168.4.1' in r.text()
    assert r.mod.starts == [('0.15.0', None), ('0.16.0', 'never_set_up')]
    r.reset()                                              # a power cut of the module after the confirmation: nothing is lost
    assert r.running() == ('0.16.0', 'never_set_up', False)
    # the way without a phone, over USB: both passwords through the loader, restart — set up
    assert r.ctl('ap-pass', getpass_pw='Access-Point#1') == 0 and r.ctl('admin-pass', getpass_pw='Admin-Pass#22') == 0, r.text()
    r.reset()
    assert r.running() == ('0.16.0', 'set_up', False)


def test_without_the_flag_nothing_changed(rig):
    """0.16.0 onto 0.15.0 without --first-setup is refused as before, with or without a home network."""
    for r in (rig(), forgotten(rig)):
        assert r.run() == 1
        assert '--host' in r.text() and not r.sent() and r.running() == ('0.15.0', None, False)


@pytest.mark.parametrize('nv,word', [
    (HOME, 'home network is stored'),
    ({('espcfg', 'ap_pass'): 'Access-Point#1'}, 'access-point password is stored'),
    ({**HOME, ('espcfg', 'ap_pass'): 'Access-Point#1'}, 'home network is stored')])
def test_first_setup_refused_while_something_is_stored(rig, nv, word):
    r = rig(nv=nv)
    assert r.first() == 1
    assert word in r.text() and 'nothing changed' in r.text() and not r.sent() and r.running() == ('0.15.0', None, False)


def test_first_setup_refusal_rule():
    c = dict(home=False, ap_pass_set=False, admin_set=False, admin_none=False, ap_none=False, setup_state=None)
    f = EI.first_setup_refusal
    assert f('0.16.0', '0.15.0', c) is None and f('0.17.1', '0.14.3', c) is None
    assert 'image 0.15.1' in f('0.15.1', '0.15.0', c)
    assert 'older than 0.16.0' in f('0.16.1', '0.16.0', c) and 'not three numbers' in f('0.16.0', 'dev', c)
    assert 'no settings state' in f('0.16.0', '0.15.0', None)
    for k, v in (('home', True), ('ap_pass_set', True)):
        assert f('0.16.0', '0.15.0', dict(c, **{k: v})) is not None, k
    for k, v in (('admin_set', True), ('admin_none', True), ('ap_none', True), ('setup_state', 'never_set_up'), ('setup_state', 'set_up')):
        assert 'DSC1 flags 7…11' in f('0.16.0', '0.15.0', dict(c, **{k: v})), k


def test_flag_on_a_0160_module_refused(rig, sources):
    r = rig()
    r.mod.run['version'] = '0.16.0'
    r.reset()                                              # the same settings read by 0.16.0: home network and no login — LOCKED
    assert r.first() == 1 and 'older than 0.16.0' in r.text() and not r.sent()


# ---------------------------------------------------------------- the answer
def test_no_is_not_confirmed_and_the_module_returns(rig):
    r = on_trial(rig)
    assert r.answer('no') == 3
    assert r.mod.confirms == 0 and 'confirm' not in r.loader.events
    assert 'self-rollback happened' in r.text() and r.running() == ('0.15.0', None, False) and r.home() is None
    assert r.mod.starts[-1] == ('0.15.0', None)


def test_no_answer_and_the_module_returns_by_itself(rig):
    r = on_trial(rig)
    r.settle()
    assert r.running() == ('0.15.0', None, False) and r.mod.confirms == 0
    assert r.answer('yes') == 2 and 'too late' in r.text() and 'already back on the previous firmware 0.15.0' in r.text()
    assert r.mod.confirms == 0 and 'confirm' not in r.loader.events
    assert r.first() == 5 and r.answer('yes') == 0, r.text()          # and the whole thing can be done again


def test_yes_too_late_is_not_sent(rig):
    """Less than 20 s before the self-rollback: the confirm frame could meet the rollback — not sent."""
    r = on_trial(rig)
    left = EI.ROLLBACK_S - (r.loader.t - r.mod.pending_since)
    r.loader.advance(left - EI.CONFIRM_MARGIN_S + 2)
    assert r.answer('yes') == 2
    assert 'too late to confirm' in r.text() and r.mod.confirms == 0 and 'confirm' not in r.loader.events
    assert r.running() == ('0.15.0', None, False)


def test_yes_just_in_time_is_confirmed(rig):
    r = on_trial(rig)
    left = EI.ROLLBACK_S - (r.loader.t - r.mod.pending_since)
    r.loader.advance(left - EI.CONFIRM_MARGIN_S - 10)
    assert r.answer('yes') == 0, r.text()
    assert r.running() == ('0.16.0', 'never_set_up', False)


def test_the_person_has_at_least_three_minutes(rig):
    """Time from the stop of the first run to the last moment a "yes" is taken (20 KB model image; the real one takes longer to send,
    not to start)."""
    r = on_trial(rig)
    assert EI.ROLLBACK_S - (r.loader.t - r.mod.pending_since) - EI.CONFIRM_MARGIN_S >= 180


def test_second_run_sends_nothing_but_the_confirmation(rig):
    r = on_trial(rig)
    n = len(r.loader.cmd_log)
    assert r.answer('yes') == 0
    assert {c for c, _, _ in r.loader.cmd_log[n:]} <= {EI.L.GET_INFO, EI.L.BATTERY, P.ESP_STATE, P.ESP_FW_STAT, P.ESP_FW_CONFIRM}
    r = on_trial(rig)
    n = len(r.loader.cmd_log)
    assert r.answer('no') == 3
    assert {c for c, _, _ in r.loader.cmd_log[n:]} <= {EI.L.GET_INFO, EI.L.BATTERY, P.ESP_STATE, P.ESP_FW_STAT}


def test_answer_without_a_trial_or_for_another_image(rig):
    r = forgotten(rig)
    assert r.answer('yes') == 2 and r.mod.confirms == 0 and 'confirm' not in r.loader.events      # nothing on trial: 0.15.0 runs
    assert 'already back on the previous firmware' in r.text()


def test_yes_with_a_low_battery_says_what_really_runs(rig):
    """Not confirmed for the battery: the firmware on trial is 0.16.0, not "the previous firmware"."""
    r = on_trial(rig)
    r.loader.batt = 3
    assert r.answer('yes') == 2
    t = '\n'.join(r.err)
    assert 'NOT confirmed' in t and 'battery 30 %' in t and 'The new firmware 0.16.0 is ON TRIAL and returns to the previous firmware by itself in' in t
    assert 'previous ESP module firmware runs' not in t and r.mod.confirms == 0 and 'confirm' not in r.loader.events
    assert r.running() == ('0.16.0', 'never_set_up', True)
    r.loader.batt = 8
    assert r.answer('yes') == 0, r.text()                              # charged in time: the same answer goes through


def test_answer_given_again_after_the_confirmation(rig):
    """The image is confirmed already: said at once, nothing sent, no wait for a self-rollback that will not come."""
    r = on_trial(rig)
    assert r.answer('yes') == 0
    t0 = r.loader.t
    assert r.answer('yes') == 0 and 'is already confirmed: nothing sent' in r.text()
    assert r.answer('no') == 2 and 'CONFIRMED and running (version 0.16.0, not on trial): it stays' in r.text()
    assert r.loader.events.count('confirm') == 1 and r.mod.confirms == 1 and r.loader.t - t0 < 30
    assert 'device case' not in '\n'.join(r.err)


def test_confirmation_whose_reply_and_next_state_are_lost(rig):
    """The confirm request reaches the module, its reply is lost and so is the state read that follows; the link comes back. The
    tool finds the image confirmed and says so — no "not confirmed", no wait of 450 s."""
    r = on_trial(rig)
    n0 = r.loader.n
    assert r.answer('yes') == 0
    total, hit = r.loader.n - n0, 0
    for k, more in [(k, m) for k in range(1, total + 1) for m in (1, 2)]:           # one or two requests lost after it
        r = on_trial(rig)
        t0 = r.loader.t
        r.loader.drops = [(r.loader.n + k, 'after')] + [(r.loader.n + k + j, 'before') for j in range(1, more + 1)]
        rc = r.answer('yes')
        if r.mod.confirms:
            hit += 1
            assert rc == 0 and 'confirmed' in r.out[-1], (k, more, r.text())
            assert r.loader.t - t0 < 60 and 'not confirmed' not in '\n'.join(r.err), (k, more)
    assert hit >= 2


def test_state_not_known_is_said_so_without_the_case(rig):
    """The link is gone for good at every request of the answer: whatever happened, the text names the unknown state and how to read
    it; it never tells to open the case."""
    r = on_trial(rig)
    n0 = r.loader.n
    assert r.answer('yes') == 0
    for k in range(1, r.loader.n - n0 + 1):
        r = on_trial(rig)
        r.loader.drops = [(r.loader.n + k, 'after')]
        r.loader.reconnect_fail = None
        assert r.answer('yes') in (1, 2), k
        t = '\n'.join(r.err)
        t = r.err[-1]                                                      # the text of this run
        assert 'UNEXPECTED' not in t, (k, t)
        assert 'device case' not in t and 'previous ESP module firmware runs' not in t, (k, t)
        assert 'STATE UNKNOWN' in t or 'read state' in t or 'ON TRIAL and returns to the previous firmware by itself' in t, (k, t)


# ---------------------------------------------------------------- what the new firmware must show before the question
def test_locked_trial_is_never_confirmed(rig, monkeypatch):
    """net-forget forgotten and the check before sending switched off: 0.16.0 starts LOCKED — no question, no confirmation by either run."""
    r = rig()
    monkeypatch.setattr(EI, 'first_setup_refusal', lambda *a: None)
    monkeypatch.setattr(EI, 'wait_self_return', lambda *a: 'not waited (test)')
    assert r.first() == 2
    assert 'LOCKED' in r.text() and 'LOOK ON A PHONE' not in r.text() and r.running() == ('0.16.0', 'locked', True)
    assert r.answer('yes') == 2 and r.mod.confirms == 0 and 'confirm' not in r.loader.events
    r.settle()
    assert r.running() == ('0.15.0', None, False) and r.home() == 'HOME-NET'


def test_trial_without_the_access_point_is_not_offered(rig, monkeypatch):
    r = forgotten(rig)
    sync = RM.RealModule._sync

    def no_ap(self, m):
        sync(self, m)
        if self.run['version'] == '0.16.0':
            m.set('ap_on', 0)
    monkeypatch.setattr(RM.RealModule, '_sync', no_ap)
    assert r.first() == 2
    assert 'access point DPOS-SETUP-XXXX is NOT up' in r.text() and 'self-rollback happened' in r.text()
    assert r.mod.confirms == 0 and r.running() == ('0.15.0', None, False)


def test_set_up_trial_is_not_a_first_setup(rig, monkeypatch):
    """A trial that came up SET UP (somebody stored a login meanwhile) is not confirmed by the first-setup answer."""
    r = on_trial(rig)
    r.mod.put('espcfg', 'admin_none', 'yes')
    r.mod.upd.L.auth_start(True)
    assert r.mod.state_name() == 'set_up'
    monkeypatch.setattr(EI, 'wait_self_return', lambda *a: 'not waited (test)')
    assert r.answer('yes') == 2 and 'did not start "never set up"' in r.text() and r.mod.confirms == 0


# ---------------------------------------------------------------- power and USB cuts at every step
def test_module_reset_between_the_steps(rig):
    r = forgotten(rig)
    r.reset()                                              # after net-forget: 0.15.0 starts with no network at all
    assert r.running() == ('0.15.0', None, False)
    assert r.first() == 5, r.text()
    r.reset()                                              # on trial, before the answer: the previous firmware starts
    assert r.running() == ('0.15.0', None, False) and r.home() is None
    assert r.answer('yes') == 2 and 'already back' in r.text() and r.mod.confirms == 0
    assert r.first() == 5 and r.answer('yes') == 0, r.text()
    r.reset()                                              # after the confirmation
    assert r.running() == ('0.16.0', 'never_set_up', False)


def test_module_reset_at_the_start_of_the_trial(rig):
    r = forgotten(rig)
    r.mod.hook_on_boot = lambda: (setattr(r.mod, 'hook_on_boot', None), r.mod.module_reset())
    assert r.first() == 2
    assert 'did not appear on trial' in r.text() and r.running() == ('0.15.0', None, False) and r.mod.confirms == 0


def test_home_network_put_back_on_0150_after_a_failed_try(rig):
    """The way back to where it started: 0.15.0 returned by itself; the home network is given again over USB."""
    r = on_trial(rig)
    assert r.answer('no') == 3
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    try:
        rc = EC.main(['net-set', '--ssid', 'HOME-NET', '--rollback-dir', str(r.tmp / 'rb'), '--go'], link_factory=lambda: r.loader, out=r.out.append,
                     err=r.err.append, sleep=r.loader.advance, now=lambda: r.loader.t, getpass_fn=lambda p: 'home-password-1')
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK', None)
    assert rc == 0, r.text()
    r.reset()
    assert r.home() == 'HOME-NET' and r.running() == ('0.15.0', None, False)


def _after(r):
    """Invariant after any cut: confirmed only as 0.16.0 never set up; otherwise, once the trial time is over, 0.15.0 without a home
    network — from where the whole way works."""
    r.loader.drops = []
    r.loader.reconnect_fail = 0
    if r.mod.confirms:
        assert r.mod.confirms == 1 and r.running() == ('0.16.0', 'never_set_up', False)
        return True
    r.settle()
    assert r.running() == ('0.15.0', None, False) and r.home() is None and r.mod.confirms == 0
    return False


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_usb_cut_at_every_request_of_the_first_run(rig, mode):
    r = on_trial(rig)
    total = r.loader.n
    r.answer('no')
    for k in range(1, total + 1):
        r = forgotten(rig)
        r.loader.drops = [(r.loader.n + k, mode)]
        rc = r.first()
        assert rc in (1, 2, 5), (k, rc, r.text())
        assert r.mod.confirms == 0 and 'confirm' not in r.loader.events, k          # the first run never confirms
        if rc == 5:
            assert r.running() == ('0.16.0', 'never_set_up', True), k
        if rc == 1:
            assert not r.mod.pending, k                                             # "refused": the previous firmware runs
        assert _after(r) is False


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_usb_cut_at_every_request_of_the_answer(rig, mode):
    r = on_trial(rig)
    n0 = r.loader.n
    assert r.answer('yes') == 0
    total = r.loader.n - n0
    for k in range(1, total + 1):
        r = on_trial(rig)
        r.loader.drops = [(r.loader.n + k, mode)]
        rc = r.answer('yes')
        done = _after(r)
        assert rc in (0, 1, 2), (k, rc)
        assert (rc == 0) <= done, (k, rc, r.text())                                 # "confirmed" is never said without it
        if done and rc != 0:
            assert 'confirm' in r.loader.events, k                                  # the frame went out, the reply was lost
            assert 'device case' not in '\n'.join(r.err), k


def test_usb_gone_for_good_during_the_answer(rig):
    r = on_trial(rig)
    r.loader.drops = [(r.loader.n + 3, 'before')]
    r.loader.reconnect_fail = None
    assert r.answer('yes') in (1, 2)
    assert _after(r) is False


# ---------------------------------------------------------------- the published image and its gate record
def test_published_image_and_its_gate_record(tmp_path):
    """The published image against ref/esp0160/gate_pins.json. The record of the author ("pass-author") is refused by the installer
    until an independent pin re-check sets "pass"; with "pass" the PC checks of a first setup go through (the device is not accessed)."""
    import json
    if not os.path.exists(PUBLIC_IMAGE):
        pytest.skip('no published image at %s' % PUBLIC_IMAGE)
    doc = json.load(open(os.path.join(REF, 'gate_pins.json'), encoding='utf-8'))
    e, = doc['entries']
    assert e['sha256'] == PUBLIC_SHA and e['version'] == '0.16.0' and e['discrepancies'] == 0 and e['pins_gate'] in ('pass-author', 'pass')
    sums = dict(line.split()[::-1] for line in open(os.path.join(REF, 'SHA256SUMS')))
    assert sums['dposesp.bin'] == PUBLIC_SHA
    assert '0 mismatches' in open(os.path.join(REF, 'check_lines.txt')).read()
    assert 'refused on 12 of 12 insertions' in open(os.path.join(REF, 'check_lines_insertions.txt')).read()
    assert 'scenarios: 190, failures: 0' in open(os.path.join(REF, 'test_lines_0.16.0.txt')).read()

    def pc_checks(record):
        out, err = [], []
        rc = EI.main(['--image', PUBLIC_IMAGE, '--gate-record', record, '--rollback-dir', str(tmp_path / 'rb'), '--first-setup'], out=out.append, err=err.append)
        return rc, '\n'.join(out + err)
    rc, t = pc_checks(os.path.join(REF, 'gate_pins.json'))
    if e['pins_gate'] == 'pass-author':
        assert rc == 1 and 'pass-author' in t and 'before accessing the device' in t
        e['pins_gate'] = 'pass'
        copy = tmp_path / 'gate_pass.json'
        copy.write_text(json.dumps(doc))
        rc, t = pc_checks(str(copy))
    assert rc == 0, t
    assert PUBLIC_SHA in t and 'version 0.16.0' in t and 'did not access the device' in t and 'exit code 5' in t
