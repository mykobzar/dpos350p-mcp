#!/usr/bin/env python3
"""W1: one tool for working with the device over Wi-Fi (debugging, installation, update) — `python3 -m mcpscope.tools.wifi COMMAND …`.

Connection: module address — `--host` / `DPOS_ESP_HOST` / name `dpos-esp`; password — ONLY `DPOS_WIFI_PASS` (it is not and will not be on the
command line); before contacting the device — waiting for the module channel up to 30 s (`--wait`, 0 — do not wait). USB — only with an explicit `--port usb`.

  info                          who answers (loader or app), version, capabilities, battery in percent
  apps                          APP_LIST: apps, state, FPGA designs
  status                        loader GET_STATUS: text and reason (AL_*) of the last start/question
  start NAME [--design KIND]    APP_START and start progress; refusals as text (Standard — stock mode)
  esp                           module state (HTTP) and ESP_STATE through the loader
  install --name NAME --src FOLDER --rollback-dir PATH [--yes]     app installation (without --yes — the list of actions)
  remove  --name NAME --rollback-dir PATH [--yes] [--drop-tmp]     deletion with a question on the device screen
  loader-update --new FILE --rollback-dir PATH [--expect-version]  loader update with a question on the screen
  fpga-load FILE.bin --gate RECORD.json --app FOLDER --kind KIND   FPGA design loading through the module (firstload gates)
  stay --min N                  keep the module from falling asleep for N min (0 — release); N > 0 — with DPOS_ROLLOUT_OK=1
  power-state                   whether the device is on (pins.reset), stay_s, key — read only
  power-off [--stay-min N]      switch off with the button through the module (400 ms); stay first, then waits for pins.reset = 0 (DPOS_ROLLOUT_OK=1)
  power-on                      switch on with the button (1000 ms), wait for the loader channel up to 40 s, info (DPOS_ROLLOUT_OK=1)
  journal [--module]            what the loader provides (state line); --module — the module journal (HTTP)
  mem ADDR LENGTH [--out FILE]  MEM_READ (over Wi-Fi — only the loader image)
  screen                        screenshot: not available over Wi-Fi (explanation)

Writes (install/remove/loader-update/fpga-load/power-off/power-on/stay) — only with DPOS_ROLLOUT_OK=1 (safety rules: device writes only on confirmation); before each write — battery ≥ 40 % (FPGA design loading — 50 %).
power-off/power-on do not require the battery before the press: the module does not have it, and power-off is the path at low charge; the battery is read through the loader (power-off prints it, power-on after switching on at ≤ 10 % — stop, safety rule).
Exit codes — in `cmds.py` (0 done; 1 refused without changes; 2 failure after a write started; 3 operator refused; 4 arguments; 5 password; 6 module/channel not ready;
7 not available over Wi-Fi; 8 a person is needed at the device — only fpga-load)."""
import argparse
import os
import sys
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.wifi import cmds as K  # noqa: E402
from mcpscope.tools.wifi import connect as C  # noqa: E402

PASS_LIKE = ('--pass', '--password', '--passwd', '--pw', '--wifi-pass', '--secret')


class ArgError(Exception):
    pass


class _Parser(argparse.ArgumentParser):
    def error(self, message):                      # no echo of the arguments: the password may have ended up in them
        import re
        raise ArgError(message.split(':')[0] if 'unrecognized' in message else re.split(r": ['\"]", message)[0])


def build_parser():
    common = _Parser(add_help=False)
    common.add_argument('--host', help='module address: IP or name [:TCP]; otherwise DPOS_ESP_HOST, otherwise the name dpos-esp')
    common.add_argument('--tcp-port', type=int, help='loader channel port (default 5350)')
    common.add_argument('--http-port', type=int, help='module HTTP port (default 80)')
    common.add_argument('--wait', type=float, default=C.WAIT_S, dest='wait_s', help='how long to wait for the module channel after power-on, s (0 — do not wait)')
    common.add_argument('--port', choices=('wifi', 'usb'), default='wifi', help='wifi (default) | usb — fallback path, only explicitly')
    ap = _Parser(description=__doc__.split('\n')[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog='\n'.join(__doc__.split('\n')[2:]))
    sub = ap.add_subparsers(dest='cmd', required=True)

    def add(name, **kw):
        return sub.add_parser(name, parents=[common], **kw)
    add('info')
    add('apps')
    add('status')
    p = add('start')
    p.add_argument('name', help='app folder (app naming rule) or Standard')
    p.add_argument('--design', help='FPGA design kind from APP.INF')
    p.add_argument('--follow', type=float, default=30.0, help='how long to follow the start progress, s')
    add('esp')
    for n in ('install', 'remove'):
        p = add(n)
        p.add_argument('--name', required=True)
        p.add_argument('--rollback-dir')
        p.add_argument('--yes', action='store_true', help='execute; without it — only the list of actions')
        p.add_argument('--dry-run', action='store_true', help='only checks on the PC, do not contact the module or the device')
        if n == 'install':
            p.add_argument('--src', required=True)
        else:
            p.add_argument('--drop-tmp', action='store_true')
    p = add('loader-update')
    p.add_argument('--new', required=True)
    p.add_argument('--rollback-dir')
    p.add_argument('--expect-version')
    p.add_argument('--dry-run', action='store_true')
    p = add('fpga-load')
    p.add_argument('design')
    p.add_argument('--gate', required=True)
    p.add_argument('--app', required=True)
    p.add_argument('--kind', required=True)
    p.add_argument('--json')
    p = add('stay')
    p.add_argument('--min', type=int, required=True, help='minutes (0 — release)')
    add('power-state')
    p = add('power-off')
    p.add_argument('--no-loader-check', action='store_true', help='do not check the loader GET_STATUS before power-off (safety rule: no power-off during a write): only deliberately')
    p.add_argument('--stay-min', type=int, default=30, help='if stay is not set — for how many minutes to set it (default 30)')
    add('power-on')
    p = add('journal')
    p.add_argument('--module', action='store_true', help='also the module journal (GET /api/log)')
    p.add_argument('--lines', type=int, default=40)
    p = add('mem')
    p.add_argument('addr', type=lambda s: int(s, 0))
    p.add_argument('length', type=lambda s: int(s, 0))
    p.add_argument('--out')
    add('screen')
    return ap


def main(argv=None, env=None, out=print, err=None, sleep=None, now=None, resolver=None):
    import socket
    import time
    argv = list(sys.argv[1:] if argv is None else argv)
    env = os.environ if env is None else env
    err = err or (lambda s: print(s, file=sys.stderr))
    if any(a.split('=')[0] in PASS_LIKE for a in argv):
        err('ERROR: the password is not accepted on the command line (per the module spec): set the environment DPOS_WIFI_PASS; the device was not contacted')
        return K.ARGS
    try:
        a = build_parser().parse_args(argv)
    except ArgError as e:
        err('argument error: %s (the device was not contacted)' % e)
        return K.ARGS
    except SystemExit as e:                         # --help
        return int(e.code or 0)
    sleep = sleep or time.sleep
    now = now or time.monotonic
    offline = a.cmd == 'screen' or getattr(a, 'dry_run', False)
    cfg = None
    try:
        if a.port == 'usb':
            cfg = C.Cfg('usb', password=bytearray())
        elif offline:
            cfg = C.Cfg('-', password=bytearray())
        else:
            cfg = C.make_cfg(env, a.host, a.tcp_port, a.http_port, a.wait_s, resolver or socket.getaddrinfo, sleep or time.sleep)
    except C.ConfigError as e:
        err('ERROR: %s (the device was not contacted)' % e)
        return K.ARGS
    ctx = K.Ctx(cfg, a.port, env, out, err, sleep, now)
    if a.port == 'wifi' and not offline:
        out('module: %s:%d (address — %s)' % (cfg.host, cfg.tcp_port, cfg.how))
    from mcpscope.tools.wifi import power as P
    fn = {'stay': P.cmd_stay, 'power-state': P.cmd_power_state, 'power-off': P.cmd_power_off, 'power-on': P.cmd_power_on, 'info': K.cmd_info, 'apps': K.cmd_apps, 'status': K.cmd_status, 'start': K.cmd_start, 'esp': K.cmd_esp, 'install': K.cmd_install,
          'remove': K.cmd_remove, 'loader-update': K.cmd_loader_update, 'fpga-load': K.cmd_fpga_load, 'journal': K.cmd_journal,
          'mem': K.cmd_mem, 'screen': K.cmd_screen}[a.cmd]
    try:
        return fn(ctx, a)
    finally:
        ctx.close()
        cfg.wipe()


if __name__ == '__main__':
    sys.exit(main())
