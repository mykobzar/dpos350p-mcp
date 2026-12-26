#!/usr/bin/env python3
"""M0-V: installer of the ESP module firmware via the current 0.13.11 path over Wi-Fi (rule 7a.9).

  python3 installer.py --image dposesp.bin --gate-record gate.json --host ADDRESS --rollback-dir /abs/folder [--target m0|return]
                       [--pass-file file] [--usb-port auto] [--go]

Without --go (default, same as `--dry-run`): ONLY checks on the PC and the list of actions; contacts neither the module nor the device.
Real sending - `--go` and DPOS_ROLLOUT_OK=1 (explicit confirmation). The control password is not on the command line: from a file
(`--pass-file`) or from the keyboard; it is never printed or written to the log.

Steps: 1 check (battery >= 40 % over the loader USB channel, version and hash of the running firmware, module not busy
loading an FPGA design, key not pressed, firmware not "on trial"); image - sha256 against the "pins" gate record (no record or different hash -
refusal), image parsing (project, chip, size); sending `POST /update`; waiting for the trial boot; CHECK BEFORE CONFIRMATION:
  (a) version and ELF hash of the running firmware - the ones that were installed;
  (c) the module is visible in the same network (same network name as before sending) and replies at the same address;
  (b') in the M0…L2 window instead of (b): the device is on and the loader replies to GET_INFO over USB; reset line = 1; `pins_driven 0`;
       for --target m0 - in the state "applying over Wi-Fi allowed" (for --target return - without this field).
Not met - does NOT confirm, waits for self-rollback (up to 5 min + margin) and reports what came back.
T8 (module firmware without compiled-in passwords, 0.16.0 and newer; the T8 specification §4): such an image is
sent only if the running firmware reports that the module is set up. A firmware older than 0.16.0 (the bridge 0.15.1): `cfg.admin_set:
true` and `cfg.seed` "ok" or "ap_kept" (both passwords stored). 0.16.0 and newer: `cfg.setup_state` "set_up" with the choice still
stored - a password (`cfg.admin_set`) or "no login" (`cfg.admin_none`; the user may choose no password, change note Ч-049 §7). On
trial the new firmware is confirmed only if it reports `cfg.setup_state` "set_up".
A module set up without a login: `--no-password` (nothing is asked and no login is sent).
Exit codes: 0 done and confirmed; 1 refusal - nothing changed on the module; 2 after the start: not confirmed / failure / unknown
(the message says what is known); 4 not started (arguments, no DPOS_ROLLOUT_OK) - did not contact the module or the device."""
import argparse
import getpass
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1.installer import Ctx, Refused, batt_tick, need_battery  # noqa: E402
from mcpscope.tools.m0 import gate as G  # noqa: E402
from mcpscope.tools.m0 import image as IM  # noqa: E402
from mcpscope.tools.m0 import modhttp as MH  # noqa: E402

LOADER_BUILDS = ('mcpscope-ldr3',)   # GET_INFO: only this one (L3); other loader builds are added deliberately
USB_VID_PID = (0x8888, 0x2222)
ROLLBACK_S = 300             # main.c:53 OTA_CONFIRM_S
WAIT_FLAG_S = 100.0          # after M0 starts, "CPU not responding" does not occur at once (N >= 60 s): wait for the flag, but not longer
WAIT_NEW_S = 150.0           # how long to wait for the new firmware to start after sending
SELF_RETURN_S = ROLLBACK_S + 150.0
POLL_S = 3.0
CONFIRM_MARGIN_S = 20        # less than this left before self-rollback - do not confirm (race with the rollback)
CONFIRM_TRIES = 3


class Fail(Exception):
    """Stop with an exit code."""

    def __init__(self, code, text):
        self.code = code
        super().__init__(text)


# ---------------------------------------------------------------- T8: firmware without compiled-in passwords
NO_PASSWORDS = (0, 16, 0)    # first version that takes both passwords only from the module settings (NVS)
SEED_OK = ('ok', 'ap_kept')  # bridge 0.15.1, main.c auth_seed_state_pair: both passwords are stored and are the ones in force


def version_tuple(text):
    """'0.16.0' -> (0, 16, 0); None when the text does not start with three numbers."""
    import re
    m = re.match(r'^(\d+)\.(\d+)\.(\d+)', text or '')
    return tuple(int(x) for x in m.groups()) if m else None


def setup_guard(new_version, run_version, cfg):
    """May an image `new_version` be sent to a module that runs `run_version` and reports `cfg` (the object "cfg" of /api/status, or
    the same fields taken from DSC1)? -> None, or the reason of the refusal. An image older than 0.16.0 is never refused here.
    Without this guard 0.16.0 on a module that has a home network and no stored admin password starts LOCKED: nobody can log in,
    it cannot be confirmed and returns by itself after 300 s."""
    new = version_tuple(new_version)
    if new is None:
        return 'image version %r is not three numbers: cannot tell whether it needs the passwords stored in the module' % new_version
    if new < NO_PASSWORDS:
        return None
    cfg = cfg if isinstance(cfg, dict) else {}
    run = version_tuple(run_version)
    if run is not None and run >= NO_PASSWORDS:
        # 0.16.0 and newer: "set up" is the sign, with a password or with the stored choice "no login" (Ч-049 §7). The state is decided
        # at the start of the module; the choice must still be stored now (after a reset without a restart it is not).
        if cfg.get('setup_state') != 'set_up':
            return 'the running firmware %s is not set up (cfg.setup_state is %r): do the first setup before an update' % (run_version, cfg.get('setup_state'))
        if cfg.get('admin_set') is not True and cfg.get('admin_none') is not True:
            return ('the running firmware %s started set up, but reports neither a stored admin password nor the stored choice "no login" (cfg.admin_set '
                    'is %r, cfg.admin_none is %r): its settings were erased - restart the module and do the first setup before an update'
                    % (run_version, cfg.get('admin_set'), cfg.get('admin_none')))
        return None
    if cfg.get('admin_set') is not True:
        return ('image %s has no compiled-in passwords, and the running firmware %s does not report a stored admin password '
                '(cfg.admin_set is %r): install the bridge 0.15.1 first, confirm it, restart the module' % (new_version, run_version, cfg.get('admin_set')))
    if cfg.get('seed') not in SEED_OK:
        return ('image %s has no compiled-in passwords, and the running firmware %s has not stored both passwords (cfg.seed is %r, '
                '"ok" or "ap_kept" required): after confirming 0.15.1 restart the module and read the state again' % (new_version, run_version, cfg.get('seed')))
    return None


def trial_guard(new_version, cfg):
    """A firmware 0.16.0+ on trial is confirmed only when it started SET UP - with a password or with the stored choice "no login".
    -> None, or the reason not to confirm."""
    new = version_tuple(new_version)
    if new is not None and new < NO_PASSWORDS:
        return None
    state = cfg.get('setup_state') if isinstance(cfg, dict) else None
    if state == 'locked':
        return ('the new firmware is LOCKED (cfg.setup_state "locked": a home network and no valid stored admin password): it is NOT confirmed and '
                'returns to the previous firmware by itself within 300 s; do not confirm again')
    if state != 'set_up':
        return 'the new firmware is not set up (cfg.setup_state is %r, "set_up" required): the stored settings were not taken over' % (state,)
    return None


def usb_port_ok(spec, ports_fn=None):
    """To the device - only `usb` or an explicit port with VID:PID 8888:2222. `auto`, `wifi`, `tcp:…` - refusal: through the module on 0.13.11 a new
    client turns off the generator and withdraws the FPGA design permission (review finding S-1). -> None if usable, otherwise the reason."""
    if spec == 'usb':
        return None
    if spec in ('auto', 'usb2', 'usb2-pyusb') or spec.startswith(('wifi', 'tcp')) or not spec.startswith('/'):
        return 'USB port %r is not allowed: `usb` or an explicit device port (VID:PID 8888:2222) required' % spec

    def default_ports():
        from serial.tools import list_ports
        return [p.device for p in list_ports.comports() if (p.vid, p.pid) == USB_VID_PID]
    try:
        ok = spec in (ports_fn or default_ports)()
    except Exception:                                    # noqa: BLE001
        ok = False
    return None if ok else 'port %s is not recognized as the device (VID:PID 8888:2222)' % spec


class ReadOnlyLink(L.Link):
    """To the device - only GET_INFO and BATTERY (read). Any other command - refusal before sending."""
    OK = {L.GET_INFO, L.BATTERY}

    def __init__(self, link):
        self.link = link

    def request(self, cmd, payload=b'', timeout=None):
        if cmd not in self.OK:
            raise Refused('command %#06x is not allowed for the module installer (only GET_INFO, BATTERY)' % cmd)
        return self.link.request(cmd, payload, timeout)

    def reconnect(self, wait_s=30.0):
        return self.link.reconnect(wait_s)

    def close(self):
        return self.link.close()


# ---------------------------------------------------------------- checks on the PC
RETURN_NOTICE = ('return to 0.13.11 - exception from rule 7a.9 (2026-11-26); '
                 'the TMS pull-up with the device off will come back')


def pc_checks(a):
    """-> (image, gate record or None for return). Any violation - Fail(1)."""
    try:
        img = IM.load(a.image)
    except IM.ImageError as e:
        raise Fail(1, str(e)) from None
    if img.project != IM.PROJECT:
        raise Fail(1, 'image project %r, expected %r' % (img.project, IM.PROJECT))
    if a.target == 'return':
        # Exception from rule 7a.9: exactly the r8c image, without a "pins" gate record; any other image - refusal.
        if img.sha256 != IM.R8C_SHA256 or img.version != IM.R8C_VERSION:
            raise Fail(1, '--target return: only the 0.13.11 r8c image with hash %s is accepted (the file has %s, version %s)' % (
                IM.R8C_SHA256, img.sha256, img.version))
        return img, None
    if img.version == IM.R8C_VERSION or img.sha256 == IM.R8C_SHA256:
        raise Fail(1, 'the 0.13.11 image is installed only with --target return')
    if not a.gate_record:
        raise Fail(1, '--gate-record is required ("pins" gate record)')
    try:
        entry = G.check(G.load(a.gate_record), img, need_model=True)
    except G.GateError as e:
        raise Fail(1, str(e)) from None
    return img, entry


NO_PASSWORD_HINT = 'for a module that is set up without a login give --no-password'


def read_password(a, getpass_fn):
    """The control password; '' only by the explicit `--no-password` (a module 0.16.0+ set up without a login, Ч-049 §7). An empty
    file or an empty line from the keyboard is never taken for that choice."""
    if getattr(a, 'no_password', False):      # tools/l2/esp_installer.py has no such option: its --host is the bridge 0.15.1
        if a.pass_file:
            raise Fail(1, '--no-password and --pass-file exclude each other')
        return ''
    if a.pass_file:
        try:
            if os.stat(a.pass_file).st_mode & 0o077:
                sys.stderr.write('warning: the password file is accessible to other users\n')
            with open(a.pass_file) as f:
                pw = f.read().rstrip('\r\n')
        except OSError as e:
            raise Fail(1, 'password file cannot be read: %s' % type(e).__name__) from None
    else:
        pw = getpass_fn('Module control password: ')
    if not pw:
        raise Fail(1, 'password is empty' + ('; ' + NO_PASSWORD_HINT if hasattr(a, 'no_password') else ''))   # the hint only where the option exists
    return pw


# ---------------------------------------------------------------- work with the module
def get_status(mod):
    try:
        return mod.status()
    except MH.ModuleLost as e:
        raise Fail(1, 'module does not respond: %s (nothing changed)' % e) from None
    except MH.ModuleRefused as e:
        if e.status == 401:
            raise Fail(1, 'module did not accept the login (HTTP 401): %s (nothing changed)' % (
                'wrong password' if getattr(mod, 'has_login', True) else '--no-password was given, but this module asks for a password')) from None
        raise Fail(1, 'module refused the state request: %s (nothing changed)' % e) from None


def step1(ctx, usb, mod, img, a):
    """Step 1 (read only). -> module state."""
    try:
        info = L.get_info(usb)
        ctx.log('loader responds: %r' % (info,))
        if info.build not in LOADER_BUILDS:
            raise Fail(1, 'over USB %r responds, but loader %s is required (M0-V): stop' % (info.build, '/'.join(LOADER_BUILDS)))
        need_battery(ctx, 'before start')
    except Refused as e:
        raise Fail(1, str(e)) from None
    except (L.LinkLost, L.DeviceError, ValueError) as e:
        raise Fail(1, 'device does not respond over USB: %s (nothing changed)' % type(e).__name__) from None
    st = get_status(mod)
    ctx.log('module: version %s, elf %s…, network %s' % (st.get('version'), str(st.get('elf_sha256'))[:12], (st.get('sta') or {}).get('ssid')))
    ota = st.get('ota') or {}
    if ota.get('state') == 'pending':
        raise Fail(1, 'module firmware is on trial (not confirmed): receiving an image is forbidden; wait for confirmation or self-rollback')
    errs = IM.check_for_chip(img, st.get('chip'))
    if errs:
        raise Fail(1, '; '.join(errs))
    if img.elf_sha256 == st.get('elf_sha256'):
        raise Fail(1, 'image already installed (ELF hash matches the running firmware)')
    why = setup_guard(img.version, st.get('version'), st.get('cfg'))     # T8: no 0.16.0+ without the passwords stored in the module
    if why:
        raise Fail(1, why)
    if not (st.get('sta') or {}).get('connected'):
        raise Fail(1, 'module is not in the home network (sta.connected is false)')
    if st.get('pins_driven') != 0 or (st.get('pins') or {}).get('reset') != 1:
        raise Fail(1, 'before installation: pins_driven=%r, reset=%r (0 and 1 required): stop' % (st.get('pins_driven'), (st.get('pins') or {}).get('reset')))
    if st.get('button_ms_left') != 0:
        raise Fail(1, 'button key is pressed (button_ms_left=%r)' % st.get('button_ms_left'))
    upd = st.get('upd')
    if isinstance(upd, dict) and (upd.get('on_trial') is not False or upd.get('fpga_busy') is not False):
        raise Fail(1, 'M0 module: on trial or busy loading an FPGA design (upd.on_trial=%r, upd.fpga_busy=%r)' % (upd.get('on_trial'), upd.get('fpga_busy')))
    if upd is not None and MH.wifi_apply_allowed(st) is not True:
        raise Fail(1, 'applying over Wi-Fi is not allowed now (the CPU responds or the build has no exception): not sending the image')
    try:
        g = mod.spi_stat().get('fpga_guard') or {}
    except (MH.ModuleLost, MH.ModuleRefused) as e:
        raise Fail(1, 'FPGA design loading busy state not read: %s' % e) from None
    if g.get('busy') is not False or g.get('button_held') is not False:
        raise Fail(1, 'module is busy loading an FPGA design or the key is held: fpga_guard=%r' % (g,))
    return st


def get_status_after(mod):
    try:
        return mod.status()
    except (MH.ModuleLost, MH.ModuleRefused) as e:
        raise Fail(2, 'after sending the image the module did not answer the state request: %s; apply not issued' % e) from None


def poll_until(ctx, mod, pred, limit_s):
    """Poll the state every POLL_S s until pred(st) is true or time runs out. -> st or None."""
    t_end = ctx.now() + limit_s
    while True:
        try:
            st = mod.status()
            if pred(st):
                return st
        except (MH.ModuleLost, MH.ModuleRefused):
            pass
        if ctx.now() >= t_end:
            return None
        ctx.sleep(POLL_S)


def wait_self_return(ctx, mod, old_elf):
    """Wait for self-rollback to the previous firmware. -> outcome text."""
    ctx.log('waiting for self-rollback to the previous firmware (up to %d s)…' % SELF_RETURN_S)
    st = poll_until(ctx, mod, lambda s: s.get('elf_sha256') == old_elf and (s.get('ota') or {}).get('state') != 'pending', SELF_RETURN_S)
    if st is not None:
        return 'self-rollback happened: the previous firmware %s is running' % st.get('version')
    return ('self-rollback within %d s NOT observed: the module did not respond or is still on the new firmware; not confirmed, wait and check '
            'the state manually; if it stays silent - only opening the device' % SELF_RETURN_S)


def pre_confirm_checks(ctx, usb, mod, img, a, ssid_before):
    """Confirmation rule (a), (c), (b'). -> (list of unmet conditions, fresh state or None)."""
    bad = []
    try:
        st = mod.status()
    except (MH.ModuleLost, MH.ModuleRefused) as e:
        new = version_tuple(img.version)
        hint = '' if new is not None and new < NO_PASSWORDS else (
            '; a firmware without compiled-in passwords that started LOCKED or not set up answers no status request: it is not confirmed and returns to the '
            'previous firmware by itself within 300 s')
        return ['module did not answer the state request before confirmation (%s)%s' % (e, hint)], None
    # (a)
    if st.get('version') != img.version or st.get('elf_sha256') != img.elf_sha256:
        bad.append('(a) the wrong firmware is running: version %r, elf %s… (installed %s, %s…)' % (
            st.get('version'), str(st.get('elf_sha256'))[:12], img.version, img.elf_sha256[:12]))
    if (st.get('ota') or {}).get('state') != 'pending':
        bad.append('(a) firmware is not "on trial": state %r' % ((st.get('ota') or {}).get('state'),))
    why = trial_guard(img.version, st.get('cfg'))                         # T8
    if why:
        bad.append('(a) ' + why)
    # (c)
    sta = st.get('sta') or {}
    if not sta.get('connected') or sta.get('ssid') != ssid_before:
        bad.append('(c) module is not in the same network: connected=%r, network %r (was %r)' % (sta.get('connected'), sta.get('ssid'), ssid_before))
    # (b')
    try:
        info = L.get_info(usb)
        if info.build not in LOADER_BUILDS:
            bad.append("(b') GET_INFO is answered by %r, not %s" % (info.build, '/'.join(LOADER_BUILDS)))
    except (L.LinkLost, L.DeviceError, ValueError) as e:
        bad.append("(b') the loader did not answer GET_INFO over USB (%s): the device is off or the channel is lost" % type(e).__name__)
    if (st.get('pins') or {}).get('reset') != 1:
        bad.append("(b') reset line = %r, 1 required" % ((st.get('pins') or {}).get('reset'),))
    if st.get('pins_driven') != 0:
        bad.append("(b') pins_driven = %r, 0 required" % (st.get('pins_driven'),))
    if a.target == 'm0' and MH.wifi_apply_allowed(st) is not True:
        bad.append("(b') the state lacks \"applying over Wi-Fi allowed\" (upd.flags bit 1: %r)" % (MH.wifi_apply_allowed(st),))
    left = (st.get('ota') or {}).get('rollback_in_s')
    if isinstance(left, (int, float)) and left < CONFIRM_MARGIN_S:
        bad.append('%d s left before self-rollback: too late to confirm' % left)
    return bad, st


def unconfirmed(ctx, mod, old_elf, why):
    ctx.log('NOT confirming: ' + why)
    return Fail(2, 'not confirmed: %s. %s' % (why, wait_self_return(ctx, mod, old_elf)))


def run(a, usb, mod, img, ctx):
    st0 = step1(ctx, usb, mod, img, a)
    old_elf, old_ver, ssid = st0.get('elf_sha256'), st0.get('version'), (st0.get('sta') or {}).get('ssid')
    try:
        batt_tick(ctx, 'before sending')
    except Refused as e:
        raise Fail(1, str(e)) from None
    ctx.log('sending image %s (%d bytes, version %s) to the module' % (img.sha256, img.size, img.version))
    # --- sending
    try:
        code, text = mod.update(img.data, img.crc32, img.version)
        lost = False
    except MH.ModuleLost as e:
        code, text, lost = None, str(e), True
    ready = False                                  # M0 build: the image is received and verified (state ready), not applied yet
    if lost:
        ctx.log('connection dropped while sending: %s; finding out the state' % text)
        st = poll_until(ctx, mod, lambda s: True, WAIT_NEW_S)
        if st is None:
            raise unconfirmed(ctx, mod, old_elf, 'after a drop while sending the module does not respond; its state is unknown')
        if st.get('elf_sha256') != img.elf_sha256 or (st.get('ota') or {}).get('state') != 'pending':
            upd = st.get('upd') or {}
            if upd.get('state') == 'ready' and upd.get('len') == img.size and upd.get('crc') == '%08x' % img.crc32:
                ready = True                       # the image was received before the drop, waits for apply
            else:
                raise Fail(2, 'sending was cut off, the module runs the previous firmware %s (the new one did not start); repeat' % st.get('version'))
    else:
        rep = MH.parse_reply(text)
        if code == 200 and rep is not None:
            if rep.get('result') != 'OK' or rep.get('state') != 'ready':
                raise Fail(2, 'module answered 200, but not "accepted": result=%r state=%r' % (rep.get('result'), rep.get('state')))
            ready = True
        elif code != 200:
            st = poll_until(ctx, mod, lambda s: True, 30.0)
            same = bool(st) and st.get('elf_sha256') == old_elf
            why = ('result=%s' % rep.get('result')) if rep else text[:80]
            raise Fail(1 if same else 2, 'module refused to receive: HTTP %s %s; %s' % (
                code, why, 'the previous firmware is running' if same else 'module state not read'))
    if ready:
        # apply over HTTP - only by exception (the CPU is silent, development build)
        st = get_status_after(mod)
        if MH.wifi_apply_allowed(st) is not True:
            try:
                mod.cancel()
            except MH.ModuleLost:
                pass
            raise Fail(2, 'image received by the module, but applying over Wi-Fi is not allowed (waits to be applied on the device); cancelled (cancel), '
                          'the module runs the previous firmware %s' % st.get('version'))
        try:
            code2, text2 = mod.apply(img.size, img.crc32)
        except MH.ModuleLost as e:
            ctx.log('connection dropped during "apply": %s' % e)
            code2, text2 = None, ''
        rep2 = MH.parse_reply(text2) if code2 is not None else None
        if code2 is not None and (code2 != 200 or (rep2 or {}).get('result') != 'OK'):
            try:
                mod.cancel()                       # do not leave the image "waiting for apply"
            except MH.ModuleLost:
                pass
            raise Fail(2, 'module refused "apply": HTTP %s result=%s; cancel sent, the previous firmware is running' % (
                code2, (rep2 or {}).get('result', text2[:60])))
    # --- waiting for the trial boot
    ctx.log('waiting for the trial boot of the new firmware…')
    st = poll_until(ctx, mod, lambda s: s.get('elf_sha256') == img.elf_sha256 and (s.get('ota') or {}).get('state') == 'pending', WAIT_NEW_S)
    if st is None:
        raise unconfirmed(ctx, mod, old_elf, 'the new firmware did not appear on trial within %d s' % WAIT_NEW_S)
    if a.target == 'm0':
        # the Wi-Fi exception turns on after N >= 60 s of CPU silence after the module starts: give it time without spending the self-rollback
        ctx.log('waiting for the state "applying over Wi-Fi allowed" (up to %d s)…' % WAIT_FLAG_S)
        poll_until(ctx, mod, lambda s: MH.wifi_apply_allowed(s) is True, WAIT_FLAG_S)
    try:
        batt_tick(ctx, 'before confirmation')
    except Refused as e:
        raise unconfirmed(ctx, mod, old_elf, 'after sending the image: %s' % e) from None
    # --- confirmation: before EACH attempt the conditions are checked again
    for k in range(CONFIRM_TRIES):
        bad, st = pre_confirm_checks(ctx, usb, mod, img, a, ssid)
        if bad:
            raise unconfirmed(ctx, mod, old_elf, '; '.join(bad))
        ctx.log('confirming (attempt %d)' % (k + 1))
        try:
            code, text = mod.confirm()
        except MH.ModuleLost:
            code, text = None, ''
        try:
            st = mod.status()
        except (MH.ModuleLost, MH.ModuleRefused):
            st = None
        if st and (st.get('ota') or {}).get('state') != 'pending' and st.get('elf_sha256') == img.elf_sha256:
            ctx.log('confirmed: version %s' % st.get('version'))
            return 'version %s confirmed (previous %s)' % (img.version, old_ver)
        ctx.sleep(POLL_S)
    raise unconfirmed(ctx, mod, old_elf, 'confirmation not accepted in %d attempts (last reply: HTTP %s %s)' % (CONFIRM_TRIES, code, text[:60]))


# ---------------------------------------------------------------- command line
class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Fail(4, 'argument error: ' + message)


def build_parser():
    ap = _Parser(description=__doc__.split('\n')[0], allow_abbrev=False)
    ap.add_argument('--image', required=True)
    ap.add_argument('--gate-record', help='"pins" gate record (gate.py): the image hash must be in it; not needed for --target return')
    ap.add_argument('--host', required=True, help='module address in the network')
    ap.add_argument('--http-port', type=int, default=80)
    ap.add_argument('--usb-port', default='usb', help='`usb` or an explicit port with VID:PID 8888:2222 (auto, wifi, tcp - refused)')
    ap.add_argument('--rollback-dir', required=True, help='log folder on the PC (absolute path)')
    ap.add_argument('--target', choices=('m0', 'return'), default='m0', help='m0 - the M0 build and its replacements; return - return to 0.13.11 r8c')
    ap.add_argument('--pass-file', help='file with the control password (otherwise - from the keyboard); no password on the command line')
    ap.add_argument('--no-password', action='store_true', help='the module is set up without a login (0.16.0+): nothing is asked, no login is sent')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--dry-run', action='store_true', help='(default) only checks on the PC')
    g.add_argument('--go', action='store_true', help='execute; requires DPOS_ROLLOUT_OK=1')
    return ap


def main(argv=None, link_factory=None, client_factory=None, out=print, err=None, sleep=None, now=None, getpass_fn=None, ports_fn=None):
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
        err(('REFUSED before contacting the module and the device: %s' if e.code == 1 else '%s (did not contact the module or the device)') % e)
        return e.code
    out('image: %s, version %s, %d bytes, sha256 %s' % (os.path.basename(a.image), img.version, img.size, img.sha256))
    if entry is None:
        out('WARNING: ' + RETURN_NOTICE)
    else:
        out('"pins" gate record: found (%s)' % entry.get('report', 'no report given'))
    plan = ['USB: loader GET_INFO, battery >= 40 %% (read)',
            'module: /api/status (version, ELF hash, network, lines, key), /api/spi/stat (FPGA design loading busy state) - read',
            'module: POST /update with the image -> trial boot',
            "check before confirmation: (a) version and ELF hash, (c) same network, (b') GET_INFO over USB, reset = 1, pins_driven 0" +
            (', "applying over Wi-Fi allowed"' if a.target == 'm0' else ''),
            'module: POST /api/ota/confirm - only if everything is met; otherwise self-rollback (up to %d s of waiting)' % SELF_RETURN_S]
    out('LIST OF ACTIONS:')
    for i, t in enumerate(plan, 1):
        out('  %d. %s' % (i, t))
    if not a.go:
        out('--dry-run: checks on the PC passed, did not contact the module or the device')
        return 0
    if os.environ.get('DPOS_ROLLOUT_OK') != '1':
        err('DPOS_ROLLOUT_OK=1 is required as explicit confirmation: did not contact the module or the device')
        return 4
    try:
        pw = read_password(a, getpass_fn or getpass.getpass)
    except Fail as e:
        err('REFUSED before contacting the module and the device: %s' % e)
        return e.code
    os.makedirs(a.rollback_dir, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    usb = ReadOnlyLink(link_factory() if link_factory else L.DposLink(a.usb_port))
    mod = client_factory(a.host, pw, a.http_port) if client_factory else MH.Client(a.host, pw, a.http_port)
    ctx = Ctx(usb, a.rollback_dir, log=out, sleep=sleep, now=now, stamp=stamp,
              journal=os.path.join(a.rollback_dir, '%s-m0-install-journal.log' % stamp))
    out('run log: %s' % ctx.journal)
    try:
        r = run(a, usb, mod, img, ctx)
    except Fail as e:
        err(('REFUSED (nothing changed on the module): %s' if e.code == 1 else 'RESULT: %s') % e)
        ctx.log('result (code %d): %s' % (e.code, e))
        return e.code
    except Exception as e:                       # noqa: BLE001
        err('UNEXPECTED ERROR %s; module state unknown, confirmation not given' % type(e).__name__)
        ctx.log('unexpected error %s' % type(e).__name__)
        return 2
    finally:
        usb.close()
    out('result: %s' % r)
    return 0


if __name__ == '__main__':
    sys.exit(main())
