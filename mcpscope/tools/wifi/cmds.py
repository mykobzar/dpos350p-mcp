"""W1: tool commands. Each takes a `Ctx` and returns an exit code. The device and the module are touched only from here and only through
the ready-made means of the earlier stages (`tools/l4` — Wi-Fi channel and policy, `tools/l3|l1|l2` — installers, `tools/c1/firstload` — FPGA design loading).

Exit codes: 0 done · 1 refused, nothing changed on the device · 2 failure after a write started (read the outcome with `apps`/`status`) · 3 the operator at the device
refused or did not answer · 4 argument/environment error, the device was not contacted · 5 password not accepted · 6 module or channel not ready, no connection ·
7 not available over Wi-Fi (no such command in the loader/module; USB — only with an explicit `--port usb`) · 8 a person is needed: the device may be on with an unchecked
FPGA design and the key pressed (only `fpga-load`, firstload code 6)."""
import os
import struct
import sys
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
for _p in (_ROOT, os.path.join(_ROOT, 'host')):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1.installer import Refused  # noqa: E402
from mcpscope.tools.l3 import appinf as A  # noqa: E402
from mcpscope.tools.l3 import applist as AL  # noqa: E402
from mcpscope.tools.l4 import cli as L4CLI  # noqa: E402
from mcpscope.tools.l4 import keyrel as KR  # noqa: E402
from mcpscope.tools.l4 import wifi_link as W  # noqa: E402
from mcpscope.tools.m0 import modhttp as H  # noqa: E402
from mcpscope.tools.wifi import connect as C  # noqa: E402
from mcpscope.tools.wifi import texts as T  # noqa: E402

OK, REFUSED, FAILED, DECLINED, ARGS, AUTH, NOTREADY, NOT_OVER_WIFI, HUMAN = 0, 1, 2, 3, 4, 5, 6, 7, 8
STOCK_USERCODE = 0x000084D0                       # stock FPGA design (firstload.STOCK_USERCODE)
NOT_STOCK_AL = (9, 8, 12)                          # AL_IDENT, AL_LOCK, AL_LOCK_PENDING: the design in the chip is possibly ours
APP_START = 0x0511
MEM_READ = 0x0F10


class Ctx:
    def __init__(self, cfg, port='wifi', env=None, out=print, err=None, sleep=time.sleep, now=time.monotonic):
        self.cfg, self.port, self.env = cfg, port, os.environ if env is None else env
        self.out = out
        self.err = err or (lambda s: print(s, file=sys.stderr))
        self.sleep, self.now = sleep, now
        self._ready = False
        self.links = []

    # ---- channel
    def usb(self):
        return self.port == 'usb'

    def ready(self, wait_s=None):
        """Wi-Fi: wait for the module channel to be ready (once per run). Exceptions — NotReady, ModuleAuth."""
        if self.usb() or self._ready:
            return
        C.wait_ready(self.cfg, self.out, self.sleep, self.now, wait_s)
        self._ready = True

    def link(self):
        if self.usb():
            lk = L.DposLink('usb')
        else:
            self.ready()
            kw = dict(sleep=self.sleep, now=self.now)
            lk = W.WifiPolicy(W.WifiLink(self.cfg.host, self.cfg.tcp_port, self.cfg.password, **kw), **kw)
        self.links.append(lk)
        return lk

    def close(self):
        for lk in self.links:
            try:
                lk.close()
            except Exception:                       # noqa: BLE001
                pass
        self.links = []

    def inst_env(self):
        return {'DPOS_WIFI_PASS': self.cfg.password.decode('utf-8')}


def handle(ctx, fn):
    """Single handling of refusals: connection, password, readiness, device answer. The password never gets into texts."""
    try:
        return fn()
    except C.ModuleAuth as e:
        ctx.err('REFUSED: %s' % e)
        return AUTH
    except C.NotReady as e:
        ctx.err('MODULE NOT READY: %s. Nothing was sent to the device.' % e)
        return NOTREADY
    except W.AuthFailed as e:
        ctx.err('REFUSED: %s. The same password as for the module HTTP: %s.' % (e, H.auth_hint(bool(ctx.cfg.password))))
        return AUTH
    except W.OnlyUsb as e:
        ctx.err('NOT ALLOWED OVER WI-FI: %s' % e)
        return NOT_OVER_WIFI
    except Refused as e:
        ctx.err('REFUSED (nothing changed on the device): %s' % e)
        return REFUSED
    except KR.KeyHeld as e:
        ctx.err('REFUSED: %s' % T.al_text(KR.KEY_HELD_DETAIL, e.text))
        return REFUSED
    except L.DeviceError as e:
        ctx.err('LOADER REFUSED: %s' % T.device_error_text(e))
        return REFUSED
    except W.Evicted as e:
        ctx.err('CHANNEL TAKEN BY ANOTHER CLIENT: %s' % e)
        return NOTREADY
    except L.LinkLost as e:
        ctx.err('NO CONNECTION: %s. The device state is unknown: read `status` and `apps` when the channel is back.' % e)
        return NOTREADY
    except C.ConfigError as e:
        ctx.err('ERROR: %s' % e)
        return ARGS


def fmt_version(v):
    return '%d.%d.%d (0x%08X)' % (v >> 24, v >> 16 & 255, v >> 8 & 255, v)


def who(info):
    b = info.build
    if info.proto[0] == 1 and b.startswith('mcpscope-ldr'):
        return 'loader'
    if info.proto[0] == 2:
        return 'app'
    return 'unidentified responder'


NOT_STOCK_TEXT = 'the chip does not hold the stock FPGA design: switch the device off with the button'


def require_stock(ctx, lk=None, what=''):
    """Before anything that leads to REBOOT or to the stock firmware (Ch-009): the chip holds the stock FPGA design (USERCODE over JTAG through the module HTTP, read only)
    and the loader does not report that after loading the design was not identified / the 0x6C lock was not released. Not read — refusal. Writes nothing."""
    from mcpscope.tools.c1.firstload import module as M
    ctx.ready()
    try:
        uc = M.Module(ctx.cfg.host, ctx.cfg.password.decode('utf-8'), port=ctx.cfg.http_port).jtag32(M.USERCODE_OP)
    except (H.ModuleLost, H.ModuleRefused) as e:
        raise Refused('%s: USERCODE over JTAG not read (%s) — the FPGA design in the chip is unknown; %s' % (what or 'refused', e, NOT_STOCK_TEXT)) from None
    if uc != STOCK_USERCODE:
        raise Refused('%s: USERCODE 0x%08X (stock 0x%08X): %s' % (what or 'refused', uc, STOCK_USERCODE, NOT_STOCK_TEXT))
    if lk is not None:
        try:
            detail, text = KR.status_detail(lk)
        except L.DeviceError:                       # loader without the GET_STATUS state (fake L1): USERCODE decides
            detail, text = 0, ''
        if detail in NOT_STOCK_AL:
            raise Refused('%s: the loader reports %s: %s' % (what or 'refused', T.al_text(detail, text), NOT_STOCK_TEXT))


# ---------------------------------------------------------------- info
def cmd_info(ctx, a):
    def run():
        lk = ctx.link()
        info = L.get_info(lk)
        k = who(info)
        ctx.out('answering: %s; build "%s"; protocol %d.%d; version %s' % (k, info.build, info.proto[0], info.proto[1], fmt_version(info.version)))
        if k == 'loader':
            caps = [T.CAPS[b] for b in sorted(T.CAPS) if info.caps >> b & 1]
            ctx.out('capabilities (GET_INFO +8 = 0x%X): %s' % (info.caps, '; '.join(caps) or '—'))
            b = L.battery(lk, wait=ctx.sleep)
            ctx.out('battery: %s' % ('%d %% (level %d of 10; while charging the reading is the voltage under charge, not the level)' % (b * 10, b)
                                      if b is not None else 'not read (the measurement is not fresh)'))
            try:
                st = lk.request(KR.GET_STATUS)
                ctx.out('GET_STATUS answered OK (%d bytes) — unexpected for the loader' % len(st))
            except L.DeviceError as e:
                if e.status == L.E_STATE:
                    ctx.out('loader state: "%s"%s' % (e.text, ' (reason %s)' % T.al_text(e.detail) if e.detail else ''))
        else:
            ctx.out('battery and app state are not read by this tool (the app GET_STATUS layout is in the app protocol spec; for the test '
                    'app C1TEST — `tools/c1/scen`); leaving an app with our FPGA design — only by switching off with the button (Ch-009); "Loader" — only with the stock design')
        return OK
    return handle(ctx, run)


# ---------------------------------------------------------------- apps
def cmd_apps(ctx, a):
    def run():
        lk = ctx.link()
        status, items = AL.parse(L.retry(lk, AL.APP_LIST))
        ctx.out('APP_LIST: %s (status %d)' % (T.LIST_STATUS.get(status, 'code %d' % status), status))
        for it in items:
            if it.flags & 1:
                ctx.out('  Standard — stock mode')
                continue
            ctx.out('  %-8s "%s" %s — %s%s%s' % (it.folder or it.name, it.name, it.version, A.STATE_NAMES.get(it.state, '?'),
                                                  ' (%s)' % A.reason_text(it.reason, it.flags & AL.F_STOCK_PATCH) if it.reason else '',
                                                  '; designs: %s (default %s)' % (', '.join(it.designs), it.default or '—') if it.designs else ''))
        if len(items) <= 1:
            ctx.out('  no apps (only Standard)')
        return OK
    return handle(ctx, run)


# ---------------------------------------------------------------- status
def cmd_status(ctx, a):
    def run():
        lk = ctx.link()
        detail, text = KR.status_detail(lk)
        ctx.out('loader GET_STATUS: "%s"' % text if text else 'GET_STATUS answered OK')
        ctx.out('reason (detail): %s' % (T.al_text(detail, text) if detail else '0 — no start refusal'))
        try:
            st = KR.app_list_status(lk)
            ctx.out('APP_LIST status: %d — %s' % (st, T.LIST_STATUS.get(st, 'code not in the PC table')))
        except L.DeviceError:
            pass
        return OK
    return handle(ctx, run)


# ---------------------------------------------------------------- start
def cmd_start(ctx, a):
    def run():
        name = a.name
        std = name.lower() == 'standard'
        if not std and not A.APP_RE.match(name):
            ctx.err('ERROR: app name %r does not follow the app naming rule (A–Z, 0–9, _, up to 8 characters; "Standard" — stock mode); the device was not contacted' % name)
            return ARGS
        lk = ctx.link()
        info = L.get_info(lk)
        if who(info) != 'loader':
            ctx.err('REFUSED: the %s ("%s") answers, not the loader: APP_START is sent only to the loader. If the FPGA design in the chip is ours — leave only by switching off with the button (Ch-009).' % (who(info), info.build))
            return REFUSED
        if not std:
            _, items = AL.parse(L.retry(lk, AL.APP_LIST))
            it = next((i for i in items if i.folder == name), None)
            if it is None:
                ctx.err('REFUSED: APP_LIST has no app %s (present: %s); nothing sent' % (name, ', '.join(i.folder or 'Standard' for i in items)))
                return REFUSED
            if it.state not in (A.WHOLE, A.DESIGN_MISSING):
                ctx.err('REFUSED: app %s — "%s"%s; nothing sent' % (name, A.STATE_NAMES.get(it.state, '?'),
                                                                     ' (%s)' % A.reason_text(it.reason, it.flags & AL.F_STOCK_PATCH) if it.reason else ''))
                return REFUSED
            if it.flags & AL.F_STOCK_PATCH and a.design:
                ctx.err('REFUSED: %s is a factory firmware variant (stock-patch): it has no FPGA designs; nothing sent' % name)
                return REFUSED
            if a.design and a.design not in it.designs:
                ctx.err('REFUSED: %s has no FPGA design of kind %r (present: %s); nothing sent' % (name, a.design, ', '.join(it.designs) or '—'))
                return REFUSED
        if std:
            require_stock(ctx, lk, 'start Standard')
        ctx.out('APP_START %s%s…' % (name, ' (%s)' % a.design if a.design else ''))
        KR.app_start(lk, '' if std else name, a.design or None)
        if std:
            ctx.out('request accepted: stock mode is starting (after this the loader answers only reads and REBOOT)')
            return OK
        if it.flags & AL.F_STOCK_PATCH:
            return follow_variant(ctx, lk, name, a.follow)
        return follow_start(ctx, lk, name, a.follow)
    return handle(ctx, run)


VARIANT_GONE = 'stock firmware variant started; the loader link is gone until power-off'


def follow_variant(ctx, lk, name, follow_s):
    """Loader 2.5.0, stock-patch folder (design stock-patch design §5.4): APP_START answers OK after the checks of the folder; the start
    itself (NOR read, rows, restart) refuses through GET_STATUS like an app start. If it goes through, the loader no longer exists:
    USB is switched off and nobody answers over Wi-Fi until the device is powered off and on — that is the expected outcome."""
    t0 = ctx.now()
    seen_text = ''
    while True:
        try:
            detail, text = KR.status_detail(lk)
        except L.DeviceError as e:
            if e.status != L.E_STATE:
                break
            detail, text = e.detail, e.text
        except L.LinkLost:
            break
        if text != seen_text:
            ctx.out('loader: "%s"' % text)
            seen_text = text
        if detail:
            ctx.err('START FAILED: %s' % T.al_text(detail, text))
            return REFUSED
        if ctx.now() - t0 >= follow_s:
            ctx.err('After %.0f s the loader still answers without a refusal: "%s". Look at the screen and repeat `status`.' % (follow_s, text))
            return FAILED
        ctx.sleep(1.0)
    ctx.out('%s (%s; expected: power off and on to return to the loader)' % (VARIANT_GONE, name))
    return OK


def follow_start(ctx, lk, name, follow_s):
    """APP_START answers OK before the FPGA design is loaded (D-4 L3-A): we read the outcome ourselves — the loader GET_STATUS (detail), then the connection to the app."""
    t0 = ctx.now()
    seen_text = ''
    while True:
        try:
            detail, text = KR.status_detail(lk)
        except L.DeviceError as e:                  # the answer is not like the loader's (the app answers in its own way)
            if e.status != L.E_STATE:
                break
            detail, text = e.detail, e.text
        except L.LinkLost:
            break
        if text != seen_text:
            ctx.out('loader: "%s"' % text)
            seen_text = text
        if detail:
            ctx.err('START FAILED: %s' % T.al_text(detail, text))
            return REFUSED
        if ctx.now() - t0 >= follow_s:
            ctx.err('After %.0f s the loader still answers without a refusal: "%s". The app is not confirmed — look at the screen and repeat `status`.' % (follow_s, text))
            return FAILED
        ctx.sleep(1.0)
    # the loader went silent or answered differently: control handed over; waiting for the app (reconnect)
    while True:
        try:
            lk.reconnect(max(1.0, min(10.0, follow_s - (ctx.now() - t0))))
            info = L.get_info(lk)
            if who(info) == 'app':
                ctx.out('app started: "%s", protocol %d.%d' % (info.build, info.proto[0], info.proto[1]))
                return OK
            if who(info) == 'loader':
                detail, text = KR.status_detail(lk)
                ctx.err('START FAILED: the loader answers again; %s' % (T.al_text(detail, text) if detail else '"%s"' % text))
                return REFUSED
        except (L.LinkLost, L.DeviceError):
            pass
        if ctx.now() - t0 >= follow_s:
            ctx.err('App %s did not answer within %.0f s (the loader went silent, no app). Read the device screen and `info` later.' % (name, follow_s))
            return FAILED
        ctx.sleep(1.0)


# ---------------------------------------------------------------- esp
def cmd_esp(ctx, a):
    def run():
        rc = OK
        if not ctx.usb():
            code, text, st, spi = C.module_state(ctx.cfg)
            ctx.out('module over HTTP: %s' % text)
            if st:
                ctx.out('  version %s, running %s s, reset reason %s; update: %s' % (
                    st.get('version'), st.get('uptime_s'), st.get('reset'), (st.get('ota') or {}).get('state', '?')))
                pins = st.get('pins') or {}
                if pins:
                    ctx.out('  lines: RESET (device on) = %s; button key: %s' % (pins.get('reset'), 'pressed' if (st.get('key') or {}).get('hold') else 'not pressed'))
            if spi:
                ctx.out('  SPI channel: %s; starts %s, frames %s, bad CRC %s' % ('up' if spi.get('running') else 'NOT up', spi.get('starts'),
                                                                               spi.get('frames'), spi.get('bad_crc')))
            if code in ('down', 'off'):
                return NOTREADY
            if code == 'no_channel':
                ctx.out('not requesting ESP_STATE yet: the channel is not up')
                return NOTREADY
        ctx.out('ESP_STATE through the loader:')
        rc = L4CLI.main(['esp', 'state', '--port', ctx.cfg.spec() if not ctx.usb() else 'usb'], env=ctx.inst_env(), out=ctx.out, err=ctx.err,
                        sleep=ctx.sleep, now=ctx.now) if not ctx.usb() else _esp_usb(ctx)
        return rc
    return handle(ctx, run)


def _esp_usb(ctx):
    from mcpscope.tools.l2 import esp_ctl as E
    return E.main(['state', '--usb-port', 'usb'], out=ctx.out, err=ctx.err, sleep=ctx.sleep, now=ctx.now)


# ---------------------------------------------------------------- installers
def _need_rollback(ctx, a):
    rb = a.rollback_dir or ctx.env.get('DPOS_ROLLBACK_DIR')
    if not rb or not os.path.isabs(rb):
        ctx.err('ERROR: --rollback-dir (absolute path of the rollback and log folder on the PC) or DPOS_ROLLBACK_DIR is required; the device was not contacted')
        return None
    return rb


def run_installer(ctx, tool, argv):
    """tool: l3 | l1. Wi-Fi — the L4 wrapper (battery policy and "USB only"); USB — the installer directly (explicit --port usb)."""
    if ctx.usb():
        if tool == 'l3':
            from mcpscope.tools.l3 import installer as I
            return I.main(argv + ['--port', 'usb'], out=ctx.out, err=ctx.err, sleep=ctx.sleep, now=ctx.now)
        from mcpscope.tools.l1 import installer as I1
        return I1.main(argv + ['--port', 'usb'])
    return L4CLI.main([tool] + argv + ['--port', ctx.cfg.spec()], env=ctx.inst_env(), out=ctx.out, err=ctx.err,
                      sleep=ctx.sleep, now=ctx.now)


def _installer_cmd(ctx, a, tool, argv, dry):
    """Channel readiness — before the installer (it does not wait silently by itself). --dry-run — without contacting the module and the device."""
    def run():
        if not dry:
            ctx.ready()
        return run_installer(ctx, tool, argv)
    return handle(ctx, run)


def cmd_install(ctx, a):
    rb = _need_rollback(ctx, a)
    if rb is None:
        return ARGS
    argv = ['install', '--name', a.name, '--src', a.src, '--rollback-dir', rb] + (['--yes'] if a.yes else []) + (['--dry-run'] if a.dry_run else [])
    if not a.yes and not a.dry_run:
        ctx.out('without --yes — only the list of actions (reads the device, writes nothing)')
    return _installer_cmd(ctx, a, 'l3', argv, a.dry_run)


def cmd_remove(ctx, a):
    rb = _need_rollback(ctx, a)
    if rb is None:
        return ARGS
    argv = ['remove', '--name', a.name, '--rollback-dir', rb] + (['--yes'] if a.yes else []) + (['--dry-run'] if a.dry_run else []) + (
        ['--drop-tmp'] if a.drop_tmp else [])
    if a.yes:
        ctx.out('DELETION: the question "DELETE APPLICATION" will appear on the device screen — the person at the device holds "DELETE" for 2 s (60 s to answer); '
                'without an answer nothing is deleted. A copy of CAL/ goes to the PC before the request.')
    return _installer_cmd(ctx, a, 'l3', argv, a.dry_run)


def cmd_loader_update(ctx, a):
    rb = _need_rollback(ctx, a)
    if rb is None:
        return ARGS
    if not a.dry_run and os.environ.get('DPOS_ROLLOUT_OK') != '1':      # before any contact (as in fpga-load); the installer would check it only after reading
        ctx.err('DPOS_ROLLOUT_OK=1 is required as explicit confirmation (safety rules: device writes only on confirmation): the device was not contacted')
        return ARGS
    argv = ['update', '--new', a.new, '--rollback-dir', rb] + (['--dry-run'] if a.dry_run else []) + (
        ['--expect-version', a.expect_version] if a.expect_version else [])
    if not a.dry_run:
        ctx.out('LOADER UPDATE: a question will appear on the device screen — the person at the device holds "update" for 2 s (60 s to answer); '
                'without an answer the loader does not change. The previous file is saved on the PC in %s.' % rb)
    if a.dry_run:
        return _installer_cmd(ctx, a, 'l1', argv, True)

    def run():                                      # at the end of the update — REBOOT: the chip must hold the stock FPGA design (Ch-009), checked before the first write
        ctx.ready()
        require_stock(ctx, ctx.link(), 'loader-update')
        return run_installer(ctx, 'l1', argv)
    return handle(ctx, run)


# ---------------------------------------------------------------- fpga-load
# firstload codes (scenario.py:55) → tool codes (table — README)
FIRSTLOAD_CODES = {0: OK, 2: ARGS, 3: REFUSED, 4: REFUSED, 5: FAILED, 6: HUMAN}


APP_WAIT_S = 20.0


def confirm_app(ctx, wait_s=APP_WAIT_S):
    """After firstload code 0 (APP_START accepted, the loader decides the outcome later): the app must answer (GET_INFO, protocol 2). Otherwise — a person is needed."""
    t0, last, t_first = ctx.now(), 'no answer', None            # t0 — right after firstload code 0 (APP_START accepted); the "start ≤ 5 s" target — by the "check:" line
    while True:
        try:
            lk = ctx.link()
            info = L.get_info(lk)
            if t_first is None:
                t_first = ctx.now() - t0
            if who(info) == 'app':
                ctx.out('check: the app answers ("%s"), protocol %d.%d; from APP_START to the app answer %.1f s (first answer of any kind — %.1f s)'
                        % (info.build, info.proto[0], info.proto[1], ctx.now() - t0, t_first))
                return OK
            last = 'the %s answers ("%s")' % (who(info), info.build)
        except (L.LinkLost, L.DeviceError, W.AuthFailed) as e:
            last = 'no answer (%s)' % e
        if ctx.now() - t0 >= wait_s:
            break
        ctx.sleep(1.0)
    ctx.err('fpga-load RESULT: the FPGA design is loaded and the readback matched, but the app did not answer within %.0f s: %s. The loader or nobody answers: the chip may hold our '
            'design — switch the device off with the button (not "Standard", not "Loader"). Tool code 8.' % (wait_s, last))
    return HUMAN


def translate_firstload(ctx, code):
    out = FIRSTLOAD_CODES.get(code, FAILED)
    if code == 5:
        ctx.err('fpga-load RESULT: loading failed or the readback did not match; the device is SWITCHED OFF (per firstload code 5); it holds the stock FPGA design. Tool code 2.')
    elif code == 6:
        ctx.err('fpga-load RESULT: POWER-OFF NOT CONFIRMED — the device may be on with an unchecked FPGA design and the key pressed; a person is needed at the device '
                '(switch off with the button). Tool code 8; this is not "module not ready".')
    elif code in (3, 4):
        ctx.err('fpga-load RESULT: refused before loading, the device did not change (firstload code %d → 1).' % code)
    elif code == 2:
        ctx.err('fpga-load RESULT: input files not read, the module was not contacted (firstload code 2 → 4).')
    elif code not in FIRSTLOAD_CODES:
        ctx.err('fpga-load RESULT: unknown firstload code %r → 2; check the device state.' % code)
    return out

def cmd_fpga_load(ctx, a):
    """Wrapper over `tools/c1/firstload` with the same gates (gate record "pass", checksum, pin snapshot, battery ≥ 50 %). Added here:
    before contacting — module channel readiness and DPOS_ROLLOUT_OK=1 (safety rules: device writes only on confirmation)."""
    if ctx.usb():
        ctx.err('NOT OVER USB: FPGA design loading goes only through the module (module HTTP + loader Wi-Fi channel); `--port usb` does not apply to it')
        return NOT_OVER_WIFI
    if os.environ.get('DPOS_ROLLOUT_OK') != '1':      # as in the installers (they read os.environ)
        ctx.err('DPOS_ROLLOUT_OK=1 is required, on confirmation (safety rules: device writes only on confirmation): the device was not contacted')
        return ARGS
    from mcpscope.tools.c1.firstload import firstload as FL
    from mcpscope.tools.c1.firstload import module as M

    def run():
        pw = ctx.cfg.password.decode('utf-8')
        argv = [a.design, '--gate', a.gate, '--app', a.app, '--kind', a.kind, '--host', ctx.cfg.host] + (['--json', a.json] if a.json else [])

        # channel readiness — on the first contact with the module, i.e. AFTER the gate record check (firstload: "before contacting the module")
        def module_factory():
            ctx.ready()
            return M.Module(ctx.cfg.host, pw, port=ctx.cfg.http_port)

        def loader_factory():
            ctx.ready()
            return W.open_link(ctx.cfg.spec(), ctx.cfg.password, sleep=ctx.sleep, now=ctx.now)
        code = FL.main(argv, env={'DPOS_WIFI_PASS': pw}, module_factory=module_factory, loader_factory=loader_factory,
                       sleep=ctx.sleep, now=ctx.now, out=ctx.out)
        rc = translate_firstload(ctx, code)
        if rc == OK:
            rc = confirm_app(ctx)
        return rc
    return handle(ctx, run)


# ---------------------------------------------------------------- journal / mem / screen
def cmd_journal(ctx, a):
    def run():
        lk = ctx.link()
        ctx.out('The loader has no journal: the loader protocol has no command to read a journal or the info block (the info block 0x43700000 is for the app).')
        ctx.out('What the loader provides is the state line (GET_STATUS): the last start outcome, a question on the screen, start progress.')
        detail, text = KR.status_detail(lk)
        ctx.out('  GET_STATUS: "%s"%s' % (text, ' — %s' % T.al_text(detail) if detail else ''))
        if a.module:
            ctx.out('MODULE journal (GET /api/log, read only):')
            c = ctx.cfg.http(10.0)
            try:
                st, body = c.request('GET', '/api/log')
            except H.ModuleLost as e:
                ctx.err('module journal not read: %s' % e)
                return NOTREADY
            if st == 401:
                raise C.ModuleAuth('the module did not accept the password (HTTP 401): %s' % H.auth_hint(bool(ctx.cfg.password)))
            if st != 200:
                ctx.err('module journal: HTTP %d' % st)
                return REFUSED
            lines = body.decode('utf-8', 'replace').splitlines()
            for s in lines[-a.lines:]:
                ctx.out('  ' + s)
        return OK
    return handle(ctx, run)


def cmd_mem(ctx, a):
    def run():
        lk = ctx.link()
        try:
            data = lk.request(MEM_READ, struct.pack('<II', a.addr, a.length))
        except L.DeviceError as e:
            if ctx.usb():
                raise
            ctx.err('REFUSED: %s' % T.device_error_text(e))
            ctx.err('Over Wi-Fi MEM_READ returns only the area of the loader image in memory (per the loader spec; `ldr_wifi.c` wl_admit); '
                    'the info block (0x43700000), exchange buffers and the rest — only over USB (`--port usb`, and even then without exchange buffers).')
            return REFUSED
        if a.out:
            with open(a.out, 'wb') as f:
                f.write(data)
            ctx.out('read %d bytes from 0x%08X → %s' % (len(data), a.addr, a.out))
        else:
            for i in range(0, len(data), 16):
                ch = data[i:i + 16]
                ctx.out('%08X  %-47s  %s' % (a.addr + i, ' '.join('%02x' % x for x in ch), ''.join(chr(x) if 32 <= x < 127 else '.' for x in ch)))
        return OK
    return handle(ctx, run)


def cmd_screen(ctx, a):
    ctx.out('No screenshot over Wi-Fi: neither the loader (its protocol has no screen command), nor the app (its protocol has none), nor the module (HTTP — '
            'no screen). The person at the device watches the screen; start/question progress — the state line (`status`), the module journal — `journal --module`.')
    return NOT_OVER_WIFI
