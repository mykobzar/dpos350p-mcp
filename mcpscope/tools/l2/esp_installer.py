#!/usr/bin/env python3
"""L2-V: installer of the ESP module firmware THROUGH THE LOADER over the device USB (USB path of the ESP update procedure; safety rules).

  python3 esp_installer.py --image dposesp.bin --gate-record gate_pins.json --rollback-dir /abs/folder [--usb-port usb] [--go]

Without --go (default, same as `--dry-run`): ONLY PC-side checks and the list of actions; the device is not accessed.
Execution — `--go` and DPOS_ROLLOUT_OK=1 (explicit confirmation). Port — only `usb` or an explicit port with VID:PID 8888:2222 (as in M0).
No passwords needed (the ESP module network is not configured here; for the network — `esp_ctl.py`).
T8 (image 0.16.0 and newer, without compiled-in passwords; the T8 specification §4): installed only if the running firmware
reports that the module is set up. A module 0.16.0+ says so in ESP_STATE (DSC1 flags 7…10: set up, with a stored admin password or with
the stored choice "no login" — the user may choose no password, change note Ч-049 §7).
The bridge 0.15.1 says it only in its HTTP status (`cfg.admin_set`, `cfg.seed`): then `--host ADDRESS [--pass-file FILE]` is required, the
status is read once (GET /api/status, the admin password — from a file or the keyboard, never on the command line). On trial such a firmware
is confirmed only if it started SET UP; a LOCKED one is not confirmed and returns by itself within 300 s.

Steps (ESP update procedure, USB path; step numbers are from there):
  1  check: the loader declared bit 19, battery ≥ 40 %, ESP_STATE (version and checksum of the running firmware, not on trial, not busy loading
     an FPGA design, key not pressed, line outputs not enabled, reset = 1);
  2  ESP_FW_BEGIN → 3 ESP_FW_DATA × n (by `rx_next`) → image received and verified by the ESP module (READY), not applied;
  4a ESP_FW_APPLY — only a REQUEST: a question on the device screen, "UPDATE" — hold for 2 s, 60 s, no answer — refusal; the PC waits for the outcome
     via ESP_FW_STAT and tells the operator what to do;
  5  the ESP module restarts into the new firmware "on trial" — we wait for it to come back (ESP_STATE);
  6  check before confirmation: (a) version and checksum of the running firmware — those that were installed; (b) the processor — ESP link works, THE FRAME 9 AND 10 PATH
     by a probe (ESP_FW_BEGIN with flag 1, ESP_FW_DATA, ESP_FW_CANCEL — no flash writes); (c) not applicable to the USB path;
  7  ESP_FW_CONFIRM — only if all checks pass; otherwise we do NOT confirm and wait for the self-rollback to the previous firmware (up to 5 min + margin).
FIRST SETUP (`--first-setup`): an image 0.16.0+ onto a firmware OLDER than 0.16.0 without the
bridge 0.15.1 — only when the running module has neither a home network nor an access-point password stored (ESP_STATE, DSC1 flags 0, 1; forget the
home network first: `esp_ctl.py net-forget`). The new firmware then starts NEVER SET UP and raises the access point DPOS-SETUP-XXXX with the published
password. This run does steps 1…6 and STOPS with the firmware on trial (exit code 5): a person looks for the network DPOS-SETUP-XXXX on a phone and the
answer is given by a second run with the same arguments and `--confirm-first-setup yes` (confirm) or `no` (do not confirm; the module returns to the
previous firmware by itself). The second run repeats every check — the image runs on trial, NEVER SET UP, the access point is up, lines, time left —
and confirms only then. No answer within the trial time (300 s from the start of the new firmware, 20 s of margin) — the module returns by itself.
The settings are made from the phone AFTER the confirmation (on trial the module answers 409 to the first setup).
Image — sha256 against the "pins" gate record (as M0-V): no record or a different checksum — refusal before accessing the device.
Exit codes: 0 done and confirmed; 1 refusal or link drop before the "apply" request — the previous firmware runs, nothing replaced;
2 after the "apply" request (the question may remain on the screen) or after "apply" itself: not confirmed / failure / unknown (the text says
what is known); 3 the operator refused or did not answer — nothing replaced (also `--confirm-first-setup no` once the previous firmware is
back); 4 not started (arguments, no DPOS_ROLLOUT_OK) — did not access the device; 5 (`--first-setup`) the new firmware runs ON TRIAL and waits for
the person's answer — nothing is confirmed, run `--confirm-first-setup yes|no`."""
import argparse
import os
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1.installer import Ctx, Refused, batt_tick, need_battery  # noqa: E402
from mcpscope.tools.l2 import esp_lib as EL  # noqa: E402
from mcpscope.tools.l2 import esp_proto as P  # noqa: E402
from mcpscope.tools.m0 import gate as G  # noqa: E402
from mcpscope.tools.m0 import image as IM  # noqa: E402
from mcpscope.tools.m0 import installer as I0  # noqa: E402
from mcpscope.tools.m0 import modhttp as MH  # noqa: E402
from mcpscope.tools.m0.installer import Fail, usb_port_ok  # noqa: E402

PIN_RESET, PIN_BTN = 0, 3        # mcpscope/esp/main/pins.h, ESP32-C5 (XIAO): levels and output enables in DLN1 — by GPIO numbers
ROLLBACK_S = 300                 # main.c: OTA_CONFIRM_S
WAIT_NEW_S = 150.0               # wait for the new firmware to start after "apply"
SELF_RETURN_S = ROLLBACK_S + 150.0
ASK_LIMIT_S = 60 + 45.0          # question: 60 s for the answer (loader spec) + waiting for a free screen and a margin
POLL_S = 3.0
CONFIRM_MARGIN_S = 20            # less than this until the self-rollback — do not confirm (race with the rollback)
CONFIRM_TRIES = 3
PROBE_LEN = 8192                 # probe of the frame 9 and 10 path (≤ 65 536; three chunks of 4064)


def probe_data():
    return bytes((i * 131 + 7) & 255 for i in range(PROBE_LEN))


# ---------------------------------------------------------------- PC-side checks
def pc_checks(a):
    """→ (image, gate record). Any violation — Fail(1) before accessing the device."""
    try:
        img = IM.load(a.image)
    except IM.ImageError as e:
        raise Fail(1, str(e)) from None
    if img.project != IM.PROJECT:
        raise Fail(1, 'image project %r, need %r' % (img.project, IM.PROJECT))
    if getattr(a, 'target', 'm0') == 'return' or img.version == IM.R8C_VERSION or img.sha256 == IM.R8C_SHA256:
        raise Fail(1, 'return to 0.13.11 is not done by this installer: 0.13.11 does not know frames 9–11, rule (b) cannot be met; the path is '
                      '`tools/m0/installer.py --target return` over Wi-Fi (2026-11-26)')
    if img.chip_id not in IM.CHIP_IDS.values():
        raise Fail(1, 'image chip %d is not one known to the installer' % img.chip_id)
    chip = next(k for k, v in IM.CHIP_IDS.items() if v == img.chip_id)
    if img.size > IM.SLOT_MAX[chip]:
        raise Fail(1, 'image of %d bytes is larger than the partition %d' % (img.size, IM.SLOT_MAX[chip]))
    if len(img.version) > 31 or not img.version:
        raise Fail(1, 'image version %r: 1…31 characters required' % img.version)
    if not a.gate_record:
        raise Fail(1, '--gate-record is required ("pins" gate record)')
    try:
        entry = G.check(G.load(a.gate_record), img, need_model=False)
    except G.GateError as e:
        raise Fail(1, str(e)) from None
    return img, entry


# ---------------------------------------------------------------- work with the ESP module
def lines_problems(st):
    """Line and key conditions by ESP_STATE: key not pressed, outputs not enabled, reset = 1. → list of problems."""
    bad = []
    dln, dsf = st.get('dln'), st.get('dsf')
    if dsf is None:
        bad.append('key state (DSF1) not read')
    elif dsf['key_pressed']:
        bad.append('button key pressed')
    if dln is None:
        bad.append('lines block (DLN1) not read')
    else:
        if dln['outputs']:
            bad.append('line outputs to the device are enabled (mask %#x): the ESP module "drives" the lines' % dln['outputs'])
        if not dln['levels'] >> PIN_RESET & 1:
            bad.append('reset line = 0')
        if dln['levels'] >> PIN_BTN & 1 and dsf is None:
            bad.append('key line = 1')
    return bad


def read_state(esp):
    try:
        return esp.state()
    except L.DeviceError as e:
        raise Fail(1, 'ESP_STATE refused: %s (nothing changed)' % P.explain(e)) from None
    except (L.LinkLost, ValueError) as e:
        raise Fail(1, 'ESP_STATE not read: %s (nothing changed)' % type(e).__name__) from None


def first_setup_refusal(img_version, run_version, c):
    """`--first-setup`: may an image 0.16.0+ go onto this running firmware without the bridge? → None, or the reason of the refusal.
    c — DSC1 of the running firmware (dict) or None. Only a firmware older than 0.16.0 with NO home network and NO access-point password
    stored: 0.16.0 then finds nothing that decides its state and starts NEVER SET UP (esp/main/auth_logic.c auth_state_decide)."""
    new, run = I0.version_tuple(img_version), I0.version_tuple(run_version)
    if new is None or new < I0.NO_PASSWORDS:
        return '--first-setup is for an image 0.16.0 or newer; image %s is installed without it' % img_version
    if run is None:
        return '--first-setup: the version of the running firmware (%r) is not three numbers' % run_version
    if run >= I0.NO_PASSWORDS:
        return '--first-setup is for a module older than 0.16.0; the running firmware %s is updated without it' % run_version
    if c is None:
        return '--first-setup: the ESP module gave no settings state (DSC1)'
    if c['setup_state'] is not None or c['admin_set'] or c['admin_none'] or c['ap_none']:
        return '--first-setup: the running firmware %s reports the settings of 0.16.0 (DSC1 flags 7…11): not a module older than 0.16.0' % run_version
    if c['home']:
        return ('--first-setup: a home network is stored in the module. With it 0.16.0 starts LOCKED and cannot be confirmed. Forget it first: '
                '`esp_ctl.py net-forget --rollback-dir … --go`, then run this again')
    if c['ap_pass_set']:
        return '--first-setup: an access-point password is stored in the module; this path is for a module with neither a home network nor that password'
    return None


def setup_check(ctx, st, img, http_status, first_setup=False):
    """T8 guard (tools/m0/installer.py setup_guard) with what the running firmware reports: DSC1 for 0.16.0+, the HTTP status for older.
    first_setup — the explicit other path (first_setup_refusal): nothing else is asked then."""
    d, c = st['dsu'], st['dsc']
    if first_setup:
        why = first_setup_refusal(img.version, d['run_version'], c)
        if why:
            raise Fail(1, why + ' (nothing changed)')
        ctx.log('first setup: running firmware %s, no home network and no access-point password stored (DSC1)' % d['run_version'])
        return
    new = I0.version_tuple(img.version)
    if new is not None and new < I0.NO_PASSWORDS:
        return
    run = I0.version_tuple(d['run_version'])
    if c is not None and (c['setup_state'] is not None or (run is not None and run >= I0.NO_PASSWORDS)):
        cfg = dict(admin_set=c['admin_set'], admin_none=c['admin_none'], setup_state=c['setup_state'])
        ctx.log('ESP module settings (DSC1): %s, setup state %s' % (P.login_words(c), c['setup_state']))
        why = I0.setup_guard(img.version, d['run_version'] if run and run >= I0.NO_PASSWORDS else '0.16.0', cfg)
    elif http_status is None:
        why = ('image %s has no compiled-in passwords, and the running firmware %s reports the stored passwords only in its HTTP status (cfg.admin_set, '
               'cfg.seed): give --host ADDRESS of the module (and --pass-file), or use tools/m0/installer.py' % (img.version, d['run_version']))
    else:
        hs = http_status()
        if hs.get('version') != d['run_version']:
            why = 'the module at --host runs %r, the module in the device runs %r: not the same module' % (hs.get('version'), d['run_version'])
        else:
            cfg = hs.get('cfg') if isinstance(hs.get('cfg'), dict) else {}
            ctx.log('ESP module settings (HTTP status): admin_set %r, seed %r' % (cfg.get('admin_set'), cfg.get('seed')))
            why = I0.setup_guard(img.version, d['run_version'], cfg)
    if why:
        raise Fail(1, why + ' (nothing changed)')


def step1(ctx, esp, img, http_status=None, first_setup=False):
    info = L.get_info(esp.link)
    esp.info = info
    ctx.log('loader: %s, version %#x; %s' % (info.build, info.version, P.caps_text(info)))
    if info.build == M.R7J_BUILD:
        raise Fail(1, 'the current r7j loader answers: it does not know ESP module commands')
    if info.proto[0] != 1:
        raise Fail(1, 'loader protocol %d.%d, need 1.x' % info.proto)
    if not info.caps & P.CAP_ESP:
        raise Fail(1, 'the loader did not declare bit 19 (ESP_*): replacing the ESP module firmware through it is impossible')
    need_battery(ctx, 'before the start')
    st = read_state(esp)
    d = st['dsu']
    if d is None:
        raise Fail(1, 'the ESP module gave no firmware state (DSU1): nothing changed')
    ctx.log('ESP module: version %s, length %d, CRC-32 %08x%s' % (d['run_version'], d['run_len'], d['run_crc'], '' if d['run_crc_known'] else ' (not computed)'))
    if d['on_trial']:
        raise Fail(1, 'ESP module firmware on trial (not confirmed): receiving an image is forbidden')
    if d['busy_fpga']:
        raise Fail(1, 'the ESP module is busy loading an FPGA design')
    if d['state'] == P.M_APPLYING:
        raise Fail(1, 'the ESP module is applying another image')
    if d['run_crc_known'] and (d['run_len'], d['run_crc']) == (img.size, img.crc32):
        raise Fail(1, 'image already installed (length and CRC-32 equal to the running firmware)')
    bad = lines_problems(st)
    if bad:
        raise Fail(1, 'lines/key: ' + '; '.join(bad))
    setup_check(ctx, st, img, http_status, first_setup)
    return d


def poll_state(ctx, esp, pred, limit_s):
    """ESP_STATE every POLL_S until pred(st) is true. Device refusals and empty blocks — "not yet". → st or None."""
    t_end = ctx.now() + limit_s
    while True:
        try:
            st = esp.state()
            if pred(st):
                return st
        except (L.DeviceError, ValueError):
            pass
        if ctx.now() >= t_end:
            return None
        ctx.sleep(POLL_S)


def confirmed_same(st, img):
    """Does this state say that the image `img` runs and is confirmed (not on trial)?"""
    d = st and st.get('dsu')
    return bool(d and not d['on_trial'] and d['run_crc_known'] and (d['run_len'], d['run_crc']) == (img.size, img.crc32))


ALREADY = 'the ESP module reports this image CONFIRMED and running (version %s, not on trial)'


def wait_self_return(ctx, esp, old, img=None):
    """Waits until the previous firmware runs again. → (text, True when the NEW image was found confirmed instead). old — DSU1 of the previous
    firmware, or (length, CRC-32) of the new image when the previous one is not known."""
    ctx.log('waiting for the self-rollback to the previous firmware (up to %d s)…' % SELF_RETURN_S)
    seen = {}

    def back(st):
        seen['st'] = st
        d = st['dsu']
        if d is None or d['on_trial'] or not d['run_crc_known']:
            return False
        if img is not None and confirmed_same(st, img):
            return True                                       # nothing to wait for: the image is confirmed
        if isinstance(old, dict):
            return (d['run_len'], d['run_crc']) == (old['run_len'], old['run_crc'])
        return (d['run_len'], d['run_crc']) != old           # (length, CRC-32) of the NEW image: any other confirmed firmware is "the previous one"
    try:
        st = poll_state(ctx, esp, back, SELF_RETURN_S)
    except L.LinkLost as e:
        return ('link to the device lost (%s): STATE UNKNOWN — read it (`esp_ctl.py state`); a firmware that is still on trial returns to the previous one '
                'by itself no later than 5 min after its start' % type(e).__name__), False
    if st is not None and img is not None and confirmed_same(st, img):
        return ALREADY % st['dsu']['run_version'], True
    if st is not None:
        return 'self-rollback happened: the previous firmware %s is running' % st['dsu']['run_version'], False
    d = (seen.get('st') or {}).get('dsu')
    what = 'the ESP module did not answer' if d is None else 'the new firmware is still on trial' if d['on_trial'] else 'firmware %s runs' % d['run_version']
    return ('self-rollback within %d s NOT observed (%s): STATE UNKNOWN — read it (`esp_ctl.py state`) before doing anything else' % (SELF_RETURN_S, what)), False


def unconfirmed(ctx, esp, old, img, why):
    ctx.log('NOT confirming: ' + why)
    text, done = wait_self_return(ctx, esp, old, img)
    if done:                                                  # an earlier confirmation went through and its reply was lost
        return Fail(2, '%s; the last check said: %s. Nothing more was sent. Read state (`esp_ctl.py state`)' % (text, why))
    return Fail(2, 'not confirmed: %s. %s' % (why, text))


def ask_texts(s, img, out):
    """Texts for the operator by the question state (loader spec)."""
    st, phase = s['state'], s['phase']
    if st == P.FW_WAITING and phase == 0:
        out('DEVICE: take your finger off the screen — the question will appear on a free screen')
    elif st == P.FW_WAITING:
        out('DEVICE, SCREEN: "MODULE FIRMWARE UPDATE", version %s. To replace the ESP module firmware — hold "UPDATE" for 2 seconds '
            '(touches are not accepted during the first second); refuse — "CANCEL". Answer within 60 s, no answer = refusal. Do not switch the device off.' % img.version)
    elif st == P.FW_APPLYING:
        out('DEVICE: "apply" is being sent to the ESP module. DO NOT SWITCH OFF the device while the ESP module restarts')


def request_apply(ctx, esp, img):
    """ESP_FW_APPLY. Link drop: the request may have arrived — read ESP_FW_STAT; a question is on the screen (or "applying") — continue; no question — the request
    did not arrive, repeat ONCE (this is not a blind repeat: the state was read; the repeat only puts the question to the operator, only the operator applies)."""
    for attempt in range(2):
        try:
            return esp.fw_apply(img.size, img.crc32)
        except EL.Unsure:
            ctx.log('the link dropped during the apply request: reading the question state')
            esp.link.reconnect()
            s = esp.fw_stat()
            if s['state'] in (P.FW_WAITING, P.FW_APPLYING) and (s['len'], s['crc']) == (img.size, img.crc32):
                return s
            ctx.log('no question (state: %s): the request did not arrive' % P.FW_NAMES[s['state']])
    raise L.LinkLost('the apply request did not arrive in two attempts')


def run(a, esp, img, ctx, out, http_status=None):
    first = getattr(a, 'first_setup', False)
    try:
        old = step1(ctx, esp, img, http_status, first)
    except (L.LinkLost, L.DeviceError, ValueError) as e:
        raise Fail(1, 'the device does not answer over USB or refused: %s (nothing changed)' % type(e).__name__) from None
    # ---- 2-4: BEGIN, DATA
    ctx.log('sending image %s (%d bytes, version %s)' % (img.sha256, img.size, img.version))
    try:
        batt_tick(ctx, 'before sending')
        blk = esp.send_image(img.data, img.crc32, img.version, False, log=ctx.log)
    except Refused as e:
        raise Fail(1, str(e)) from None
    except L.DeviceError as e:
        _cancel_quiet(ctx, esp)
        raise Fail(1, 'the device or the ESP module refused during the image transfer: %s; image discarded, the previous firmware runs' % P.explain(e)) from None
    except L.LinkLost as e:
        # L2-S merge (review "update"): before "apply" nothing is replaced — code 1, as in the exit code description
        raise Fail(1, 'the link dropped during the image transfer (%s): nothing replaced, the previous firmware runs; an incomplete image is discarded by the ESP module itself '
                      'after 60 s, while a fully received one (READY) waits without a timeout — discard it: `esp_ctl.py fw-cancel`' % type(e).__name__) from None
    d = blk['dsu']
    if d['state'] != P.M_READY or (d['len'], d['crc']) != (img.size, img.crc32):
        _cancel_quiet(ctx, esp)
        raise Fail(1, 'image received incorrectly: state %s, length %d, CRC-32 %08x; discarded' % (P.M_NAMES[d['state']], d['len'], d['crc']))
    ctx.log('image received by the ESP module and verified (READY); not applied')
    # ---- 4a: apply request
    try:
        batt_tick(ctx, 'before the apply request')
        blk = request_apply(ctx, esp, img)
    except Refused as e:
        _cancel_quiet(ctx, esp)
        raise Fail(1, str(e)) from None
    except L.DeviceError as e:
        _cancel_quiet(ctx, esp)
        raise Fail(1, 'the loader refused the apply request: %s; image discarded, the previous firmware runs' % P.explain(e)) from None
    except L.LinkLost as e:
        raise Fail(2, 'link lost during the apply request (%s): the question may not be on the screen, the firmware is not replaced without the operator answer; '
                      'check the state (esp_ctl.py fw-stat, state)' % type(e).__name__) from None
    ctx.log('apply request accepted: question on the device screen')
    shown = {'s': None}

    def on_state(s):
        ctx.log('question: %s' % P.FW_NAMES[s['state']] + (' (phase %d)' % s['phase'] if s['state'] == P.FW_WAITING else ''))
        shown['s'] = s
        ask_texts(s, img, out)
    try:
        if blk is not None:
            on_state(blk)
        s = EL.poll_terminal(ctx, esp.fw_stat, P.FW_TERMINAL, ASK_LIMIT_S, on_state=on_state)
    except L.LinkLost as e:
        raise Fail(2, 'link lost while waiting for the operator answer (%s): outcome unknown; the previous firmware runs until the operator confirms; '
                      'check the device state and ESP_STATE' % type(e).__name__) from None
    except L.DeviceError as e:
        raise Fail(2, 'ESP_FW_STAT refused: %s; outcome unknown' % P.explain(e)) from None
    if s is None:
        raise Fail(2, 'operator answer not received within %d s (the loader should have refused itself after 60 s): outcome unknown; do not switch the device off' % ASK_LIMIT_S)
    if s['state'] in (P.FW_DECLINED, P.FW_TIMEOUT):
        dropped = bool(s['flags'] & 4)
        if not dropped:
            _cancel_quiet(ctx, esp)
        msg = 'the operator refused' if s['state'] == P.FW_DECLINED else 'the operator did not answer within 60 s'
        raise Fail(3, '%s: ESP module firmware not replaced, image discarded (%s)' % (msg, 'confirmed by the ESP module' if dropped else 'ESP_FW_CANCEL sent'))
    if s['state'] in (P.FW_REFUSED, P.FW_COND):
        _cancel_quiet(ctx, esp)
        why = ('the ESP module did not accept "apply" (reason %d)' % s['reason']) if s['state'] == P.FW_REFUSED else (
            'the condition changed after confirmation (reason %d: %s)' % (s['reason'], P.DETAIL.get(s['reason'], '?')))
        raise Fail(1, 'apply not performed — %s; image discarded, the previous firmware runs' % why)
    if s['state'] == P.FW_SENT_UNKNOWN:
        ctx.log('"apply" sent, outcome not verified — waiting for the ESP module to come back')
        out('DEVICE: "apply" sent, no reply from the ESP module — it may already have restarted into the new firmware; waiting')
    else:
        out('the ESP module accepted "apply": restart into the new firmware "on trial" (confirm within 5 min, otherwise the previous one comes back)')
    # ---- 5: coming back on trial
    ctx.log('waiting for the trial start of the new firmware…')

    def new_on_trial(st):
        dd = st['dsu']
        return dd is not None and dd['on_trial'] and dd['run_crc_known'] and (dd['run_len'], dd['run_crc']) == (img.size, img.crc32)
    try:
        st = poll_state(ctx, esp, new_on_trial, WAIT_NEW_S)
    except L.LinkLost as e:
        raise Fail(2, 'link to the device lost after "apply" (%s): not confirmed; the ESP module will return to the previous firmware by itself no later than 5 min '
                      'after the start' % type(e).__name__) from None
    if st is None:
        raise unconfirmed(ctx, esp, old, img, 'the new firmware did not appear on trial within %d s' % WAIT_NEW_S)
    ctx.log('new firmware on trial: %s' % st['dsu']['run_version'])
    # ---- 6: probe of the frame 9 and 10 path
    probe = probe_data()
    try:
        pb = esp.send_image(probe, zlib.crc32(probe) & 0xffffffff, '', True, log=None)
        if pb['dsu']['state'] != P.M_PROBE_OK:
            raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'the probe did not reach PROBE_OK', 18)
        cb = esp.fw_cancel()
        if cb['dsu'] is None or cb['dsu']['state'] != P.M_IDLE:
            raise L.DeviceError(P.ESP_FW_CANCEL, L.E_STATE, 'after cancelling the probe the ESP module is not in IDLE', 18)
    except (L.DeviceError, L.LinkLost, ValueError) as e:
        why = P.explain(e) if isinstance(e, L.DeviceError) else type(e).__name__
        raise unconfirmed(ctx, esp, old, img, '(b) probe of the frame 9 and 10 path failed: %s' % why) from None
    ctx.log('(b) probe of the frame 9 and 10 path passed: BEGIN(probe) → DATA × %d → PROBE_OK → CANCEL; nothing written to flash' % -(-PROBE_LEN // esp.max_data()))
    if first:
        # ---- first setup: the answer of a person is needed; this run confirms nothing
        bad, st = pre_confirm_checks(esp, img, True)
        if bad:
            raise unconfirmed(ctx, esp, old, img, '; '.join(bad))
        left = st['dsu']['trial_left']
        out(FIRST_ASK % (left, max(left - CONFIRM_MARGIN_S, 0)))
        raise Fail(5, 'new firmware %s ON TRIAL, never set up, access point up; NOT confirmed — waiting for the answer (%d s until the self-rollback)'
                   % (img.version, left))
    return confirm(ctx, esp, img, old)


FIRST_ASK = ('LOOK ON A PHONE: is the Wi-Fi network DPOS-SETUP-XXXX in the list? (XXXX — four characters; password of that network: dpos-first-setup.) '
             'Do not set anything up yet: on trial the module refuses it.\n'
             '  seen     → run this command again with `--confirm-first-setup yes` instead of `--first-setup`\n'
             '  not seen → the same with `--confirm-first-setup no`, or do nothing\n'
             'The module returns to the previous firmware by itself in %d s; a "yes" is accepted during the next %d s.')


def confirm(ctx, esp, img, old, first=False):
    """Step 7: confirmation; conditions — re-checked before EACH attempt. old — DSU1 of the previous firmware, or None when it is not
    known (the second run of a first setup)."""
    try:
        batt_tick(ctx, 'before confirmation')
    except Refused as e:
        raise unconfirmed(ctx, esp, old, img, 'after sending the image: %s' % e) from None
    last = ''
    for k in range(CONFIRM_TRIES):
        bad, st = pre_confirm_checks(esp, img, first)
        if bad and confirmed_same(st, img):                   # the confirmation went through, its reply and the state after it were lost
            ctx.log('found confirmed: version %s' % st['dsu']['run_version'])
            return 'version %s confirmed%s' % (img.version, ' (previous %s)' % old['run_version'] if isinstance(old, dict) else '')
        if bad:
            raise unconfirmed(ctx, esp, old, img, '; '.join(bad))
        ctx.log('confirming (attempt %d)' % (k + 1))
        try:
            esp.fw_confirm()
        except EL.Unsure:
            last = 'the link dropped during confirmation'
            try:
                esp.link.reconnect()
            except L.LinkLost:
                raise Fail(2, 'the link dropped during the confirmation and did not come back: STATE UNKNOWN — the confirmation may have gone through. '
                              'Read state (`esp_ctl.py state`): confirmed — version %s runs, not on trial; not confirmed — the previous firmware comes '
                              'back by itself within 300 s of the start of the new one' % img.version) from None
        except L.DeviceError as e:
            last = P.explain(e)
            if e.detail == 25:
                raise Fail(2, 'ESP_FW_CONFIRM: %s. The previous firmware runs; the new one is not confirmed' % P.explain(e)) from None
            if e.detail in (29, 0x100 | 11):         # T8: LOCKED trial (loader 3.1.0: 29; the module itself: STATE) — never repeated
                raise unconfirmed(ctx, esp, old, img, LOCKED_TEXT) from None
        except L.LinkLost as e:
            last = type(e).__name__
        try:
            st = esp.state()
        except (L.DeviceError, L.LinkLost, ValueError):
            st = None
        dd = st and st['dsu']
        if dd and not dd['on_trial'] and dd['run_crc_known'] and (dd['run_len'], dd['run_crc']) == (img.size, img.crc32):
            ctx.log('confirmed: version %s' % dd['run_version'])
            return 'version %s confirmed%s' % (img.version, ' (previous %s)' % old['run_version'] if isinstance(old, dict) else '')
        ctx.sleep(POLL_S)
    raise unconfirmed(ctx, esp, old, img, 'confirmation not accepted in %d attempts (last reply: %s)' % (CONFIRM_TRIES, last))


def pre_confirm_checks(esp, img, first_setup=False):
    """Confirmation rule of the ESP update procedure for the USB path: (a) what was installed is running; (b) the link answers (a fresh ESP_STATE with valid blocks);
    lines and key; margin until the self-rollback. first_setup — the firmware must have started NEVER SET UP with its access point up (instead of
    SET UP). → (list of unmet conditions, state or None)."""
    try:
        st = esp.state()
    except (L.DeviceError, L.LinkLost, ValueError) as e:
        return ['(b) the ESP module did not answer the state request before confirmation (%s)' % type(e).__name__], None
    bad, d = [], st['dsu']
    if d is None:
        return ['(b) no DSU1 block in the reply'], st
    if (d['run_len'], d['run_crc']) != (img.size, img.crc32) or d['run_version'] != img.version or not d['run_crc_known']:
        bad.append('(a) the wrong firmware runs: version %r, length %d, CRC-32 %08x (installed %s, %d, %08x)' % (
            d['run_version'], d['run_len'], d['run_crc'], img.version, img.size, img.crc32))
    if not d['on_trial']:
        bad.append('(a) the firmware is not "on trial"')
    if d['busy_fpga']:
        bad.append('the ESP module is busy loading an FPGA design')
    bad += ['(b) ' + x for x in lines_problems(st)]
    new = I0.version_tuple(img.version)                 # T8: a firmware without compiled-in passwords is confirmed only when SET UP
    if new is None or new >= I0.NO_PASSWORDS:
        c = st['dsc']
        if c is None:
            bad.append('(a) no DSC1 block in the reply: the setup state of the new firmware is not known')
        elif c['setup_state'] == 'locked':
            bad.append('(a) ' + LOCKED_TEXT)
        elif first_setup:
            if c['setup_state'] != 'never_set_up':
                bad.append('(a) first setup: the new firmware did not start "never set up" (setup state %s)' % (c['setup_state'] or 'not reported'))
            elif not c['ap_on']:
                bad.append('(a) first setup: the new firmware reports that its access point DPOS-SETUP-XXXX is NOT up')
        elif c['setup_state'] != 'set_up':
            bad.append('(a) the new firmware is not set up (setup state %s): the stored settings were not taken over' % (c['setup_state'] or 'not reported'))
    if d['on_trial'] and d['trial_left'] < CONFIRM_MARGIN_S:
        bad.append('%d s left until the self-rollback: too late to confirm' % d['trial_left'])
    return bad, st


LOCKED_TEXT = ('the ESP module is LOCKED (it found a home network and no valid stored admin password): the new firmware is NOT confirmed, the module returns '
               'to the previous firmware by itself within 300 s; do not confirm again')


def _cancel_quiet(ctx, esp):
    try:
        esp.fw_cancel()
        ctx.log('ESP_FW_CANCEL sent: the received image discarded')
    except (L.DeviceError, L.LinkLost, ValueError, Refused) as e:
        ctx.log('ESP_FW_CANCEL failed (%s): the ESP module discards the reception by itself after 60 s' % type(e).__name__)


# ---------------------------------------------------------------- command line
class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Fail(4, 'argument error: ' + message)


def build_parser():
    ap = _Parser(description=__doc__.split('\n')[0], allow_abbrev=False)
    ap.add_argument('--image', required=True)
    ap.add_argument('--gate-record', help='"pins" gate record (`gate_pins.json`): the image checksum must be in it, pins_gate pass, 0 mismatches')
    ap.add_argument('--usb-port', default='usb', help='`usb` or an explicit port with VID:PID 8888:2222 (auto, wifi, tcp — refused)')
    ap.add_argument('--target', choices=('m0', 'return'), default='m0', help='return — refusal naming the path (tools/m0/installer.py --target return)')
    ap.add_argument('--rollback-dir', required=True, help='journal folder on the PC (absolute path)')
    ap.add_argument('--host', help='T8: address of the module in the network — only to read its status when an image 0.16.0+ goes onto a firmware older than 0.16.0')
    ap.add_argument('--http-port', type=int, default=80)
    ap.add_argument('--pass-file', help='with --host: file with the admin password of the module (otherwise — from the keyboard); no password on the command line')
    g1 = ap.add_mutually_exclusive_group()
    g1.add_argument('--first-setup', action='store_true', help='image 0.16.0+ onto a module older than 0.16.0 that has no home network and no access-point password '
                                                               'stored: install, stop ON TRIAL (exit code 5) and wait for --confirm-first-setup')
    g1.add_argument('--confirm-first-setup', choices=('yes', 'no'), help='second run of a first setup, after a person looked for the network DPOS-SETUP-XXXX: '
                                                                         'yes — check everything again and confirm; no — do not confirm (self-rollback)')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--dry-run', action='store_true', help='(default) only PC-side checks')
    g.add_argument('--go', action='store_true', help='execute; needs DPOS_ROLLOUT_OK=1')
    return ap


PLAN = ['USB: GET_INFO (bit 19), battery ≥ 40 %, ESP_STATE (read): version and checksum of the running firmware, not on trial, not busy, key, lines',
        'USB: ESP_FW_BEGIN → ESP_FW_DATA × n (the ESP module receives into the second partition, verifies CRC-32; does not apply)',
        'USB: ESP_FW_APPLY — request; ON THE DEVICE SCREEN the question "MODULE FIRMWARE UPDATE": a person at the device is needed (hold "UPDATE" for 2 s, 60 s)',
        'waiting for the ESP module to come back on trial (ESP_STATE); do not switch the device off',
        'check of the frame 9 and 10 path by a probe (ESP_FW_BEGIN with flag 1 → DATA → ESP_FW_CANCEL, no flash writes)',
        'checks (a) version and checksum, (b) link and lines; ESP_FW_CONFIRM — only if all pass, otherwise self-rollback (up to %d s of waiting)' % SELF_RETURN_S]


PLAN_FIRST = ['checks (a) version and checksum, the firmware started NEVER SET UP with its access point up, (b) link and lines; then STOP with the firmware on trial '
              '(exit code 5): a person looks for the network DPOS-SETUP-XXXX; the answer — a second run with --confirm-first-setup yes|no']
PLAN_CONFIRM = ['USB: GET_INFO (bit 19), battery ≥ 40 %, ESP_STATE (read)',
                'yes: checks (a) the image runs on trial, NEVER SET UP, access point up, (b) link and lines, time left; ESP_FW_CONFIRM — only if all pass',
                'no: nothing is sent to the ESP module; waiting for its self-rollback to the previous firmware (up to %d s)' % SELF_RETURN_S]


TRIAL_STAYS = ('Nothing was sent to the ESP module. If the new firmware is on trial it is NOT confirmed and returns to the previous firmware by itself '
               'within 300 s of its start; read state (`esp_ctl.py state`)')
PHONE_NOW = ('NOW ON THE PHONE: join DPOS-SETUP-XXXX (password dpos-first-setup), open http://192.168.4.1 and do the first setup — the passwords of your choice '
             'and the home network. Until then anyone nearby can do it.')


def run_confirm(a, esp, img, ctx, out):
    """Second run of a first setup: the answer of the person. Nothing is sent but ESP_FW_CONFIRM, and that only for "yes" with every check passed.
    No refusal here says "the previous firmware runs": what runs is read, or named as not known."""
    try:
        info = L.get_info(esp.link)
        esp.info = info
        ctx.log('loader: %s, version %#x; %s' % (info.build, info.version, P.caps_text(info)))
        if not info.caps & P.CAP_ESP:
            raise Fail(2, 'the loader did not declare bit 19 (ESP_*). ' + TRIAL_STAYS)
        st = esp.state()
    except (L.LinkLost, L.DeviceError, ValueError) as e:
        raise Fail(2, 'the device does not answer over USB or refused (%s). %s' % (type(e).__name__, TRIAL_STAYS)) from None
    new = (img.size, img.crc32)
    if confirmed_same(st, img):                              # a repeated answer, or the reply to the first "yes" was lost
        text = ALREADY % st['dsu']['run_version']
        ctx.log(text)
        if a.confirm_first_setup == 'no':
            raise Fail(2, 'the answer is "no", but %s: it stays. Nothing was sent' % text)
        out(PHONE_NOW)
        return 'version %s is already confirmed: nothing sent' % img.version
    if a.confirm_first_setup == 'no':
        ctx.log('the answer is "no": nothing is confirmed')
        text, done = wait_self_return(ctx, esp, new, img)
        raise Fail(2 if done else 3, 'the answer is "no" — nothing sent. %s' % text)
    try:
        need_battery(ctx, 'before confirmation')
    except Refused as e:
        d = st['dsu']
        raise Fail(2, 'NOT confirmed: %s. Nothing was sent. The new firmware %s is %s; charge the device and answer again in time, or start over with --first-setup'
                   % (e, img.version, 'ON TRIAL and returns to the previous firmware by itself in %d s' % d['trial_left'] if d and d['on_trial']
                      else 'not on trial (running: %s)' % (d['run_version'] if d else 'not read'))) from None
    bad, st = pre_confirm_checks(esp, img, True)
    if bad:
        d = st and st['dsu']
        if d and not d['on_trial'] and d['run_crc_known'] and (d['run_len'], d['run_crc']) != new:
            raise Fail(2, 'too late: the ESP module is already back on the previous firmware %s (self-rollback); nothing confirmed. To try again — '
                          'the first run with --first-setup' % d['run_version'])
        raise unconfirmed(ctx, esp, new, img, '; '.join(bad))
    ctx.log('the answer is "yes"; the image runs on trial, never set up, access point up; %d s until the self-rollback' % st['dsu']['trial_left'])
    r = confirm(ctx, esp, img, new, True)
    out(PHONE_NOW)
    return r


def main(argv=None, link_factory=None, out=print, err=None, sleep=None, now=None, ports_fn=None, client_factory=None, getpass_fn=None):
    err = err or (lambda s: print(s, file=sys.stderr))
    try:
        a = build_parser().parse_args(argv)
        if not os.path.isabs(a.rollback_dir):
            raise Fail(4, '--rollback-dir: an absolute path is required')
        img, entry = pc_checks(a)
        why = usb_port_ok(a.usb_port, ports_fn)
        if why:
            raise Fail(1, why)
    except Fail as e:
        err(('REFUSED before accessing the device: %s' if e.code == 1 else '%s (did not access the device)') % e)
        return e.code
    out('image: %s, version %s, %d bytes, sha256 %s' % (os.path.basename(a.image), img.version, img.size, img.sha256))
    out('"pins" gate record: found (%s)' % entry.get('report', 'no report given'))
    out('LIST OF ACTIONS:')
    for i, t in enumerate(PLAN_CONFIRM if a.confirm_first_setup else PLAN[:5] + PLAN_FIRST if a.first_setup else PLAN, 1):
        out('  %d. %s' % (i, t))
    if not a.go:
        out('--dry-run: PC-side checks passed, did not access the device')
        return 0
    if os.environ.get('DPOS_ROLLOUT_OK') != '1':
        err('DPOS_ROLLOUT_OK=1 is required as explicit confirmation (safety rules): did not access the device')
        return 4
    http_status = None
    new = I0.version_tuple(img.version)
    if a.host and (new is None or new >= I0.NO_PASSWORDS):   # T8: the password is read before the device is accessed, and only when it can be needed
        import getpass
        try:
            pw = I0.read_password(a, getpass_fn or getpass.getpass)
        except Fail as e:
            err('REFUSED before accessing the device: %s' % e)
            return e.code
        mod = client_factory(a.host, pw, a.http_port) if client_factory else MH.Client(a.host, pw, a.http_port)

        def http_status():
            try:
                return mod.status()
            except (MH.ModuleLost, MH.ModuleRefused) as e:
                raise Fail(1, 'the module status over HTTP (--host) was not read: %s' % e) from None
    os.makedirs(a.rollback_dir, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    # the second run of a first setup may only read and confirm
    link = EL.AllowLink(link_factory() if link_factory else L.DposLink(a.usb_port),
                        EL.FW_READ + (P.ESP_FW_CONFIRM,) if a.confirm_first_setup else EL.INSTALL_CMDS)
    ctx = Ctx(link, a.rollback_dir, log=out, sleep=sleep, now=now, stamp=stamp,
              journal=os.path.join(a.rollback_dir, '%s-esp-install-journal.log' % stamp))
    out('run journal: %s' % ctx.journal)
    esp = EL.Esp(link)
    try:
        r = run_confirm(a, esp, img, ctx, out) if a.confirm_first_setup else run(a, esp, img, ctx, out, http_status)
    except Fail as e:
        err(('REFUSED (the previous ESP module firmware runs): %s' if e.code == 1 and not a.confirm_first_setup else 'WAITING: %s' if e.code == 5 else 'RESULT: %s') % e)
        ctx.log('result (code %d): %s' % (e.code, e))
        return e.code
    except Refused as e:
        err(('REFUSED: %s. ' + TRIAL_STAYS if a.confirm_first_setup else 'REFUSED (the previous ESP module firmware runs): %s') % e)
        ctx.log('refusal: %s' % e)
        return 1
    except L.LinkLost as e:                      # a link drop no step has named: nothing is claimed about the firmware
        err('RESULT: link to the device lost (%s): STATE UNKNOWN — read it (`esp_ctl.py state`) before doing anything else' % type(e).__name__)
        ctx.log('link lost %s' % type(e).__name__)
        return 2
    except Exception as e:                       # noqa: BLE001
        err('UNEXPECTED ERROR %s; ESP module state unknown, no confirmation given' % type(e).__name__)
        ctx.log('unexpected error %s' % type(e).__name__)
        return 2
    finally:
        link.close()
    out('result: %s' % r)
    ctx.log('result: %s' % r)
    return 0


if __name__ == '__main__':
    sys.exit(main())
