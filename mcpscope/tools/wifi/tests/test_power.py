"""F1.4-G: stay / power-state / power-off / power-on on a model of the module HTTP, no network (address 192.0.2.1 — documentation range, TEST-NET-1).
Time is virtual: sleep advances the model clock."""
import json

import pytest

from mcpscope.tools.m0 import modhttp as H
from mcpscope.tools.wifi import cli
from mcpscope.tools.wifi import cmds as K
from mcpscope.tools.wifi import connect as C
from mcpscope.tools.wifi import power as P

PW = 'p-secret-Zq7!pass'


class FakeMod:
    """Module 0.15.0 per main.c: status (pins.reset, stay_s, key.hold, button_ms_left), button?ms (409 when busy), stay?min (text "ok")."""

    def __init__(self, on=True, stay_s=0, press='toggle', ready_after_s=25.0, lost=False, stay_ok=True, hold=False, left=0, press409=False,
                 reset_seq=(), after_stay=None):
        self.t = 0.0
        self.on, self.stay_until = on, (stay_s or 0)
        self.press, self.ready_after_s, self.lost, self.stay_ok, self.hold = press, ready_after_s, lost, stay_ok, hold
        self.presses, self.stays, self.on_t = [], [], None
        self.stay_rel = 0.0 if stay_s == 0 else stay_s       # stay_until = t + stay_s
        self.left, self.press409, self.reset_seq, self.after_stay = left, press409, list(reset_seq), after_stay

    # --- client (what the tool calls)
    def request(self, method, path, body=None, timeout=None):
        if self.lost:
            raise H.ModuleLost('%s %s: ConnectionRefusedError' % (method, path))
        if path == '/api/status':
            return 200, json.dumps(self._status()).encode()
        if path.startswith('/api/stay'):
            m = int(path.split('=')[1])
            self.stays.append(m)
            if self.stay_ok:
                self.stay_rel = m * 60.0 + self.t
            if self.after_stay:
                self.after_stay(self)
            return 200, b'ok'
        if path.startswith('/api/button'):
            ms = int(path.split('ms=')[1])
            if self.press409:
                return 409, b'busy: FPGA load, JTAG or restart'
            if self.hold:
                return 409, b'key held for power (S3 5.3): release with /api/button/release'
            self.presses.append((ms, self.on))
            if self.press == 'toggle':
                self.on = not self.on
                self.on_t = self.t if self.on else None
            return 200, json.dumps(dict(ms=ms, hold=0, presses=len(self.presses), instrument_on=int(self.on))).encode()
        return 404, b''

    def _status(self):
        left = max(0, int(self.stay_rel - self.t))
        r = self.reset_seq.pop(0) if self.reset_seq else int(self.on)
        return dict(version='0.15.0', pins=dict(reset=r), stay_s=left, key=dict(hold=self.hold), button_ms_left=self.left)

    def status(self):
        st, b = self.request('GET', '/api/status')
        return json.loads(b)

    def spi_stat(self):
        if self.lost:
            raise H.ModuleLost('x')
        up = self.on and self.on_t is not None and self.t - self.on_t >= self.ready_after_s
        return dict(running=bool(up), starts=1, frames=1, bad_crc=0)


@pytest.fixture
def env(monkeypatch):
    monkeypatch.setenv('DPOS_ESP_HOST', '192.0.2.1')
    box = {}

    def mk(mod=None, rollout=True, **kw):
        m = mod or FakeMod(**kw)
        monkeypatch.setattr(C.Cfg, 'http', lambda self, timeout=4.0: m)
        infos = []
        box['loader'] = ('loader', ('loader menu is up: APP_LIST / APP_START / LOADER_UPDATE', 0, 8))
        monkeypatch.setattr(P, '_loader_state', lambda ctx: box['loader'])
        monkeypatch.setattr(K, 'cmd_info', lambda ctx, a: infos.append(1) or K.OK)
        e = {'DPOS_WIFI_PASS': PW, 'DPOS_ESP_HOST': '192.0.2.1'}
        if rollout:
            e['DPOS_ROLLOUT_OK'] = '1'
        out, err = [], []

        def run(*args):
            def sleep(dt):
                m.t += dt
            rc = cli.main(list(args), env=e, out=out.append, err=err.append, sleep=sleep, now=lambda: m.t)
            return rc
        box.update(m=m, out=out, err=err, infos=infos)
        return m, run, out, err, infos
    mk.box = box
    return mk


def text(*ls):
    return '\n'.join(x for l in ls for x in l)


def test_off_ok_sets_stay_then_presses_400(env):
    m, run, out, err, _ = env(on=True)
    assert run('power-off') == K.OK
    assert m.stays == [30] and m.presses == [(400, True)] and not m.on
    assert 'device is off' in out[-1] and not err


def test_off_keeps_existing_stay(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    assert run('power-off') == K.OK
    assert m.stays == [] and m.presses == [(400, True)]


def test_off_stay_expiring_is_renewed(env):
    m, run, *_ = env(on=True, stay_s=30)             # less than STAY_NEED_S
    assert run('power-off', '--stay-min', '10') == K.OK
    assert m.stays == [10]


def test_off_refused_if_already_off_no_press(env):
    m, run, out, err, _ = env(on=False, stay_s=3000)
    assert run('power-off') == K.REFUSED
    assert m.presses == [] and 'already off' in text(err) and 'would switch it on' in text(err)


def test_off_refused_if_stay_not_accepted_no_press(env):
    m, run, out, err, _ = env(on=True, stay_ok=False)
    assert run('power-off') == K.REFUSED
    assert m.presses == [] and 'stay not set' in text(err)


def test_off_state_not_changed_after_press_no_second_press(env):
    m, run, out, err, _ = env(on=True, stay_s=3000, press='ignore')
    assert run('power-off') == K.FAILED
    assert len(m.presses) == 1 and 'NOT CONFIRMED' in text(err) and 'Not pressing again' in text(err)


def test_off_module_lost_after_press(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    orig = m.request

    def req(method, path, *a, **k):
        r = orig(method, path, *a, **k)
        if path.startswith('/api/button'):
            m.lost = True
        return r
    m.request = req
    assert run('power-off') == K.NOTREADY
    assert len(m.presses) == 1 and 'does not answer' in text(err)


def test_off_no_channel_to_module(env):
    m, run, out, err, _ = env(on=True, lost=True)
    assert run('power-off') == K.NOTREADY
    assert m.presses == [] and 'nothing pressed' in text(err)


def test_off_key_held_refused(env):
    m, run, out, err, _ = env(on=True, stay_s=3000, hold=True)
    assert run('power-off') == K.REFUSED
    assert m.presses == [] and 'key.hold' in text(err)


def test_on_ok_waits_channel_then_info(env):
    m, run, out, err, infos = env(on=False, stay_s=3000)
    assert run('power-on') == K.OK
    assert m.presses == [(1000, False)] and m.on and infos == [1] and not err
    assert 'loader channel is up' in text(out)


def test_on_without_stay_sets_short_stay_and_clears_it(env):
    m, run, out, err, _ = env(on=False)
    assert run('power-on') == K.OK
    assert m.stays == [2, 0] and m.presses == [(1000, False)]


def test_on_refused_if_already_on_no_press(env):
    m, run, out, err, _ = env(on=True)
    assert run('power-on') == K.REFUSED
    assert m.presses == [] and 'already on' in text(err) and m.stays == []


def test_on_state_not_changed(env):
    m, run, out, err, infos = env(on=False, stay_s=3000, press='ignore')
    assert run('power-on') == K.FAILED
    assert len(m.presses) == 1 and not infos and 'POWER-ON NOT CONFIRMED' in text(err)


def test_on_no_channel_within_40s(env):
    m, run, out, err, infos = env(on=False, stay_s=3000, ready_after_s=1000.0)
    assert run('power-on') == K.NOTREADY
    assert len(m.presses) == 1 and not infos and 'CHANNEL DID NOT COME UP' in text(err)
    assert m.t < 70                                    # waited ≈40 s, not forever


def test_on_module_asleep_refused_no_press(env):
    m, run, out, err, _ = env(on=False, lost=True)
    assert run('power-on') == K.NOTREADY and m.presses == [] and 'sleeps' in text(err)


def test_writes_need_rollout_flag(env):
    for cmd in (('power-off',), ('power-on',), ('stay', '--min', '5')):
        m, run, out, err, _ = env(on=True, rollout=False)
        assert run(*cmd) == K.ARGS
        assert m.presses == [] and m.stays == [] and 'DPOS_ROLLOUT_OK' in text(err) and 'not contacted' in text(err)


def test_stay_zero_and_state_need_no_flag(env):
    m, run, out, err, _ = env(on=True, stay_s=600, rollout=False)
    assert run('power-state') == K.OK and 'device: on' in out[-1]
    assert run('stay', '--min', '0') == K.OK
    assert m.stays == [0] and 'stay released' in out[-1]


def test_stay_set_and_range(env):
    m, run, out, err, _ = env(on=True)
    assert run('stay', '--min', '60') == K.OK and m.stays == [60]
    assert run('stay', '--min', '241') == K.ARGS and m.stays == [60]
    m2, run2, *_ = env(on=True, stay_ok=False)
    assert run2('stay', '--min', '5') == K.FAILED


def test_password_not_in_output_or_argv(env):
    m, run, out, err, _ = env(on=True)
    run('power-off')
    assert PW not in text(out, err)
    assert run('stay', '--min', '1', '--pass', 'x') == K.ARGS


def test_press_409_is_refusal_no_repeat(env):
    m, run, out, err, _ = env(on=True, stay_s=3000, press409=True)
    assert run('power-off') == K.REFUSED
    assert m.presses == [] and '409' in text(err)
    m2, run2, out2, err2, _ = env(on=False, stay_s=3000, press409=True)
    assert run2('power-on') == K.REFUSED and m2.presses == []


def test_button_ms_left_refused(env):
    for on, cmd in ((True, 'power-off'), (False, 'power-on')):
        m, run, out, err, _ = env(on=on, stay_s=3000, left=300)
        assert run(cmd) == K.REFUSED
        assert m.presses == [] and 'button_ms_left' in text(err)


def test_on_unstable_reset_zero_refused(env):
    m, run, out, err, _ = env(on=False, stay_s=3000, reset_seq=[0, 0, 1])   # zero, zero, then one
    assert run('power-on') == K.REFUSED
    assert m.presses == [] and 'unstable' in text(err)


def test_on_flap_in_first_read_refused(env):
    m, run, out, err, _ = env(on=False, stay_s=3000, reset_seq=[0, 0, 0, 0, 1])
    assert run('power-on') == K.REFUSED and m.presses == []


def test_recheck_after_stay_before_press(env):
    # the state changed between the first read and the press (after the stay request): no press
    m, run, out, err, _ = env(on=True, after_stay=lambda mod: setattr(mod, 'on', False))
    assert run('power-off') == K.REFUSED and m.presses == [] and 'already off' in text(err)
    m, run, out, err, _ = env(on=False, after_stay=lambda mod: setattr(mod, 'hold', True))
    assert run('power-on') == K.REFUSED and m.presses == [] and 'key.hold' in text(err)


def test_off_loader_busy_refused_unless_flag(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    env.box['loader'] = ('loader', ('loader: app start in progress', 0, 8))
    assert run('power-off') == K.REFUSED and m.presses == [] and 'busy' in text(err)
    assert run('power-off', '--no-loader-check') == K.OK and len(m.presses) == 1


def test_off_loader_unreadable_refused(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    env.box['loader'] = ('none', 'channel not up')
    assert run('power-off') == K.REFUSED and m.presses == [] and 'no power-off during a write' in text(err)


def test_off_app_answers_check_not_applicable(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    env.box['loader'] = ('app', None)
    assert run('power-off') == K.OK and 'does not apply' in text(out)


def test_on_battery_10pct_stops(env):
    m, run, out, err, infos = env(on=False, stay_s=3000)
    env.box['loader'] = ('loader', ('loader menu is up', 0, 1))
    assert run('power-on') == K.REFUSED and 'BATTERY 10 %' in text(err) and not infos


def test_press_post_lost_is_code_2(env):
    m, run, out, err, _ = env(on=True, stay_s=3000)
    orig = m.request

    def req(method, path, *a, **k):
        if path.startswith('/api/button'):
            raise H.ModuleLost('POST: timeout')
        return orig(method, path, *a, **k)
    m.request = req
    assert run('power-off') == K.FAILED and 'not repeating' in text(err)


def test_on_channel_unknown_is_not_ready(env, monkeypatch):
    m, run, out, err, infos = env(on=False, stay_s=3000)
    monkeypatch.setattr(m, 'spi_stat', lambda: (_ for _ in ()).throw(H.ModuleLost('x')))   # SPI not readable → 'unknown'
    assert run('power-on') == K.NOTREADY and not infos and 'CHANNEL DID NOT COME UP' in text(err)
