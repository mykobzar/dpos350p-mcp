"""F1.4-G: remote power-off and power-on of the device with the button through ESP module 0.15.0 (HTTP). The firmware does not change.

Development mode (since 2026-12-02, Ch-012): the device buttons may be pressed remotely.
  POST /api/button?ms=N   press with the module key (main.c:231-248, 309-356); 409 — JTAG/hold busy, no action
  POST /api/stay?min=N    do not sleep for N min (up to 240, main.c:1830-1838), answer is the text "ok"; 0 — cancel
  GET  /api/status        pins.reset (1 — device on), stay_s, button_ms_left, key.hold (main.c:1413-1483)
Durations come from sources, not invented: power-off 400 ms on a switched-on device (measured 2026-11-08; safety rules), power-on 1000 ms
on a switched-off device (checked on the device: it switches on from a press of any length). A press on a switched-off device
SWITCHES IT ON, on a switched-on one it switches it off, so pins.reset is read before every press and the change is awaited after it; there is
never a blind repeated press: no change — refusal with a text, a person decides."""
import json

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l4 import keyrel as KR
from mcpscope.tools.l4 import wifi_link as W
from mcpscope.tools.m0 import modhttp as H
from mcpscope.tools.wifi import cmds as K
from mcpscope.tools.wifi import connect as C

OFF_PRESS_MS = 400            # measured power-off press
ON_PRESS_MS = 1000            # power-on press
OFF_WAIT_S = 10.0             # wait for pins.reset = 0 after the power-off press (as firstload.OFF_WAIT_S)
ON_WAIT_S = 10.0              # wait for pins.reset = 1 after the power-on press
CHANNEL_WAIT_S = 40.0         # loader channel after power-on (module spec: 20–25 s; measured in F1.2 — 32 s)
STAY_MAX_MIN = 240            # main.c:53
STAY_NEED_S = 120             # before power-off stay_s must be at least this: the module falls asleep 5 s after RESET = 0
STAY_OFF_DEFAULT_MIN = 30
STAY_ON_MIN = 2               # for the duration of the power-on itself, if the module could fall asleep
STAY_ON_NEED_S = 20
OFF_STABLE_READS = 5          # power-on: pins.reset = 0 steadily — 5 reads 1 s apart (4 s; the module considers the device "off" when zero > 5 s, main.c:2306)
OFF_STABLE_STEP_S = 1.0
LOADER_QUIET_START = ('loader menu is up', 'loader: Standard')   # GET_STATUS: menu idle / stock mode
BATT_STOP = 1                 # level ≤ 1 of 10 (≤ 10 %): safety rule — stop, charge switched off


class Refusal(Exception):
    def __init__(self, code, text):
        super().__init__(text)
        self.code, self.text = code, text


def _writes_allowed(ctx):
    return ctx.env.get('DPOS_ROLLOUT_OK') == '1'


def _need_rollout(ctx, what):
    if not _writes_allowed(ctx):
        ctx.err('DPOS_ROLLOUT_OK=1 is required (safety rules: actions on the device only on confirmation; 2026-12-02, Ch-012): %s; the module and the device were not contacted' % what)
        return True
    return False


def _status(ctx, c):
    try:
        return c.status()
    except H.ModuleRefused as e:
        if e.status == 401:
            raise C.ModuleAuth('the module did not accept the password (HTTP 401): %s' % H.auth_hint(bool(ctx.cfg.password))) from None
        raise Refusal(K.REFUSED, 'the module refused /api/status: HTTP %s' % e.status) from None
    except H.ModuleLost as e:
        raise Refusal(K.NOTREADY, 'the module does not answer over HTTP (%s): with the device off and no stay it sleeps — remote power-on is impossible; '
                                  'nothing pressed' % e) from None


def _reset(st):
    p = st.get('pins')
    r = p.get('reset') if isinstance(p, dict) else None
    return r if r in (0, 1) else None


def _stay_s(st):
    v = st.get('stay_s')
    return v if isinstance(v, (int, float)) and not isinstance(v, bool) else None


def _post(c, path, what, code=K.NOTREADY):
    try:
        return c.request('POST', path, body=b'')
    except H.ModuleLost as e:
        raise Refusal(code, '%s: connection to the module lost (%s); the press may have gone through — re-read the device state with power-state, not repeating' % (what, e)) from None


def set_stay(ctx, c, minutes):
    minutes = max(0, min(int(minutes), STAY_MAX_MIN))
    st, body = _post(c, '/api/stay?min=%d' % minutes, 'stay')
    if st == 401:
        raise C.ModuleAuth('the module did not accept the password (HTTP 401): %s' % H.auth_hint(bool(ctx.cfg.password)))
    if st != 200 or body.strip() != b'ok':                      # the answer is the text "ok", not JSON (main.c:1839)
        raise Refusal(K.REFUSED, 'stay: the module answered HTTP %d "%s"' % (st, body.decode('utf-8', 'replace')[:80]))
    return minutes


def _press(ctx, c, ms):
    """One press, no repeats. 409 — the module did not press (busy/hold); this is a refusal without changes."""
    st, body = _post(c, '/api/button?ms=%d' % ms, 'press', K.FAILED)
    if st == 401:
        raise C.ModuleAuth('the module did not accept the password (HTTP 401): %s' % H.auth_hint(bool(ctx.cfg.password)))
    if st == 409:
        raise Refusal(K.REFUSED, 'the module did not press the button (409: %s); device untouched' % body.decode('utf-8', 'replace')[:100])
    if st != 200:
        raise Refusal(K.FAILED, 'press: the module answered HTTP %d; whether a press happened is unknown, read power-state, not repeating' % st)
    try:
        j = json.loads(body)
    except ValueError:
        j = {}
    ctx.out('press of %d ms sent (presses counted by the module: %s)' % (ms, j.get('presses', '?')))


def _wait_reset(ctx, c, want, wait_s):
    """Wait for pins.reset = want. → True/False; None — the module stopped answering."""
    t0 = ctx.now()
    last_lost = False
    while True:
        try:
            r = _reset(c.status())
            last_lost = False
            if r == want:
                return True
        except H.ModuleLost:
            last_lost = True
        except H.ModuleRefused:
            pass
        if ctx.now() - t0 >= wait_s:
            return None if last_lost else False
        ctx.sleep(0.5)


def _precheck(ctx, c, want_on):
    st = _status(ctx, c)
    r = _reset(st)
    if r is None:
        raise Refusal(K.REFUSED, 'the module answer has no pins.reset: device state unknown, not pressing')
    if (r == 1) != want_on:
        if not want_on:
            raise Refusal(K.REFUSED, 'the device is already on (pins.reset = 1): a press would switch it off; not pressing')
        raise Refusal(K.REFUSED, 'the device is already off (pins.reset = 0): a press would switch it on; not pressing')
    key = st.get('key')
    if isinstance(key, dict) and key.get('hold'):
        raise Refusal(K.REFUSED, 'the module key is held (key.hold): release it with /api/button/release, then retry; not pressing')
    left = st.get('button_ms_left')
    if isinstance(left, (int, float)) and left > 0:
        raise Refusal(K.REFUSED, 'the previous press is still in progress (button_ms_left = %s ms): not pressing blindly' % left)
    return st


def _stable_off(ctx, c):
    """power-on: pins.reset = 0 on all OFF_STABLE_READS reads in a row; a single zero (dip, line restart) — refusal."""
    for i in range(OFF_STABLE_READS):
        if i:
            ctx.sleep(OFF_STABLE_STEP_S)
        st = _status(ctx, c)
        if _reset(st) != 0:
            raise Refusal(K.REFUSED, 'pins.reset = 0 is unstable (read %d of %d: %s): the device may be on or switching on; not pressing' % (
                i + 1, OFF_STABLE_READS, _reset(st)))
    ctx.out('pins.reset = 0 steadily (%d reads over %.0f s)' % (OFF_STABLE_READS, (OFF_STABLE_READS - 1) * OFF_STABLE_STEP_S))


def _loader_state(ctx):
    """→ ('none', reason) | ('app', None) | ('loader', (text, detail, battery level 0…10 or None)). Read only."""
    try:
        ctx.ready(5)
        lk = ctx.link()
        info = L.get_info(lk)
        k = K.who(info)
        if k != 'loader':
            return k, None
        detail, text = KR.status_detail(lk)
        return k, (text, detail, L.battery(lk, wait=ctx.sleep))
    except (C.NotReady, L.LinkLost, L.DeviceError, W.Evicted, OSError) as e:
        return 'none', str(e)


def _loader_gate(ctx):
    """Safety rule before power-off (no power-off during a disk write): the loader is not busy (GET_STATUS). → None (allowed) or a refusal text."""
    k, v = _loader_state(ctx)
    if k == 'app':
        ctx.out('the loader state check does not apply: the app (C1TEST) answers, it does not write to the disk; the no-power-off-during-write safety rule is the caller\'s responsibility')
        return None
    if k == 'loader':
        text, detail, b = v
        ctx.out('loader: "%s"; battery: %s' % (text, '%d %%' % (b * 10) if b is not None else 'not read'))
        if not text.startswith(LOADER_QUIET_START):
            return 'the loader is busy or in an intermediate state (GET_STATUS: "%s", reason %s): a write or a question on the screen — not switching off (safety rule: no power-off during a write)' % (text, detail)
        return None
    return 'loader state not read (%s): it cannot be confirmed that no disk write is in progress (safety rule: no power-off during a write); not switching off. Deliberately without the check: --no-loader-check' % v


def cmd_power_state(ctx, a):
    def run():
        try:
            st = _status(ctx, ctx.cfg.http(4.0))
        except Refusal as e:
            ctx.err('REFUSED: %s' % e.text)
            return e.code
        r = _reset(st)
        ctx.out('device: %s (pins.reset = %s); stay_s = %s; key: %s; button_ms_left = %s' % (
            {1: 'on', 0: 'off'}.get(r, 'unknown'), r, _stay_s(st), 'held' if (st.get('key') or {}).get('hold') else 'not pressed',
            st.get('button_ms_left')))
        return K.OK
    return K.handle(ctx, run)


def cmd_stay(ctx, a):
    def run():
        if a.min < 0 or a.min > STAY_MAX_MIN:
            ctx.err('--min: 0…%d (0 — release stay); the module was not contacted' % STAY_MAX_MIN)
            return K.ARGS
        if a.min > 0 and _need_rollout(ctx, 'stay keeps the module awake and drains the battery of the switched-off device'):
            return K.ARGS
        c = ctx.cfg.http(6.0)
        try:
            _status(ctx, c)
            set_stay(ctx, c, a.min)
            st = _status(ctx, c)
        except Refusal as e:
            ctx.err('REFUSED: %s' % e.text)
            return e.code
        s = _stay_s(st)
        if a.min == 0:
            if s:
                ctx.err('stay released by the command, but the module shows stay_s = %s: check power-state' % s)
                return K.FAILED
            ctx.out('stay released (stay_s = 0): the module falls asleep 5 s after the device is switched off')
        else:
            if not s:
                ctx.err('stay sent, but stay_s = %s: not accepted' % s)
                return K.FAILED
            ctx.out('stay %d min accepted (stay_s = %d); release at the end of the series: stay --min 0' % (a.min, s))
        return K.OK
    return K.handle(ctx, run)


def _ensure_stay(ctx, c, st, need_s, minutes):
    """stay_s ≥ need_s; otherwise set `minutes` min and re-read. → (st, whether we set it ourselves)."""
    s = _stay_s(st)
    if s is not None and s >= need_s:
        ctx.out('stay already set: stay_s = %d' % s)
        return st, False
    ctx.out('stay %s: setting %d min' % ('not set or expiring (stay_s = %s)' % s, minutes))
    set_stay(ctx, c, minutes)
    st = _status(ctx, c)
    s = _stay_s(st)
    if not s or s < need_s:
        raise Refusal(K.REFUSED, 'stay not set (stay_s = %s after the command): the module will fall asleep and remote power-on will be impossible; not pressing' % s)
    return st, True


def cmd_power_off(ctx, a):
    def run():
        if _need_rollout(ctx, 'a button press switches the device off'):
            return K.ARGS
        if a.stay_min < 1 or a.stay_min > STAY_MAX_MIN:
            ctx.err('--stay-min: 1…%d; the module was not contacted' % STAY_MAX_MIN)
            return K.ARGS
        c = ctx.cfg.http(6.0)
        try:
            st = _precheck(ctx, c, want_on=True)
            ctx.out('the device is on (pins.reset = 1): switching off')
            if not a.no_loader_check:
                why = _loader_gate(ctx)
                if why:
                    raise Refusal(K.REFUSED, why)
            _ensure_stay(ctx, c, st, STAY_NEED_S, a.stay_min)
            _precheck(ctx, c, want_on=True)             # the last module answer — after stay, right before the press
            _press(ctx, c, OFF_PRESS_MS)
        except Refusal as e:
            ctx.err('REFUSED: %s' % e.text)
            return e.code
        ok = _wait_reset(ctx, c, 0, OFF_WAIT_S)
        if ok:
            ctx.out('the device is off (pins.reset = 0); the module stays awake by stay — to switch on: power-on; at the end of the series: stay --min 0')
            return K.OK
        if ok is None:
            ctx.err('POWER-OFF NOT CONFIRMED: the module does not answer after the press (asleep? then the device switched off, but remote power-on is impossible). Not pressing again.')
            return K.NOTREADY
        ctx.err('POWER-OFF NOT CONFIRMED: pins.reset stayed 1 for %d s. Not pressing again — check power-state and the screen.' % OFF_WAIT_S)
        return K.FAILED
    return K.handle(ctx, run)


def cmd_power_on(ctx, a):
    def run():
        if _need_rollout(ctx, 'a button press switches the device on'):
            return K.ARGS
        c = ctx.cfg.http(6.0)
        try:
            _precheck(ctx, c, want_on=False)
            _stable_off(ctx, c)
            ctx.out('the device is off (pins.reset = 0): switching on')
            st = _status(ctx, c)
            st, mine = _ensure_stay(ctx, c, st, STAY_ON_NEED_S, STAY_ON_MIN)
            _precheck(ctx, c, want_on=False)            # the last module answer — after stay, right before the press
            _press(ctx, c, ON_PRESS_MS)
        except Refusal as e:
            ctx.err('REFUSED: %s' % e.text)
            return e.code
        ok = _wait_reset(ctx, c, 1, ON_WAIT_S)
        if not ok:
            ctx.err('POWER-ON NOT CONFIRMED: pins.reset did not become 1 within %d s%s. Not pressing again — check power-state.' % (
                ON_WAIT_S, ' (the module does not answer)' if ok is None else ''))
            return K.FAILED
        ctx.out('the device is on (pins.reset = 1); waiting for the loader channel up to %d s' % CHANNEL_WAIT_S)
        t0 = ctx.now()
        while True:                                  # 'unknown' (SPI not read) — channel not up
            code, text, _st, _spi = C.module_state(ctx.cfg)
            if code == 'ready':
                break
            if ctx.now() - t0 >= CHANNEL_WAIT_S:
                ctx.err('DEVICE ON, CHANNEL DID NOT COME UP within %d s: %s' % (CHANNEL_WAIT_S, text))
                return K.NOTREADY
            ctx.sleep(1.0)
        ctx.out('loader channel is up %.0f s after power-on' % (ctx.now() - t0))
        ctx._ready = True
        k, v = _loader_state(ctx)
        if k == 'loader' and v[2] is not None and v[2] <= BATT_STOP:
            ctx.err('BATTERY %d %%: stop (safety rule) — start nothing, switch off (power-off) and charge switched off (QC 12 V). Before power-on the battery cannot be read: the module does not have it' % (v[2] * 10))
            return K.REFUSED
        if mine:                                    # stay was set only for the press; the device is on — the module will not fall asleep anyway
            try:
                set_stay(ctx, c, 0)
                ctx.out('stay set by this command released')
            except Refusal as e:
                ctx.err('stay not released: %s' % e.text)
        return K.cmd_info(ctx, a)
    return K.handle(ctx, run)
