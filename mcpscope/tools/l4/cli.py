"""L4-V: wrapper "installers l1, l3 and esp_ctl — over Wi-Fi". The installers themselves are not modified (`tools/l1|l2|l3/` — read only).

  python3 -m mcpscope.tools.l4.cli l3  install --port wifi[:HOST[:PORT]] --name MCP --src FOLDER --rollback-dir /abs --yes
  python3 -m mcpscope.tools.l4.cli l1  update  --port wifi --new FILE --rollback-dir /abs
  python3 -m mcpscope.tools.l4.cli esp state   --port wifi            (for esp — only `state` and `app-delete`; the rest — "USB only")

A port not starting with `wifi` goes to the installer as is (USB is its business). The default host — `DPOS_ESP_HOST` or the network name `dpos-esp`,
TCP port — 5350. The ESP module password — NEVER on the command line: the environment variable `DPOS_WIFI_PASS` or keyboard input (when
the link is actually opened; `--dry-run` does not ask for the password); wiped after the work. A module set up without a password (0.16.0+):
`DPOS_WIFI_PASS` set to an empty value, or Enter alone at the question.
Not sent over Wi-Fi: ESP_NET_*, ESP_FW_*, ESP_RESTART, USB_MODE (`wifi_link.WifiPolicy`); therefore esp_ctl over Wi-Fi supports only `state`,
and the l1 subcommands `zap6` and `first` (the first transition from the current r7j loader, which has no Wi-Fi channel; a person at the device is needed) — USB only.
Writes (FILE_*, LOADER_UPDATE, APP_DELETE) also pass the battery ≥ 40 % check on the Wi-Fi line side."""
import getpass
import os
import sys

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l4 import wifi_link as W  # noqa: E402

TOOLS = ('l1', 'l3', 'esp')
L1_USB_ONLY = ('zap6', 'first')
ESP_OVER_WIFI = ('state', 'app-delete')


def take_port(argv, names):
    """→ (port value or None, argv without it)."""
    out, val, i = [], None, 0
    while i < len(argv):
        a = argv[i]
        hit = next((n for n in names if a == n or a.startswith(n + '=')), None)
        if hit:
            if a == hit:
                val = argv[i + 1] if i + 1 < len(argv) else ''
                i += 2
            else:
                val = a[len(hit) + 1:]
                i += 1
            continue
        out.append(a)
        i += 1
    return val, out


def main(argv=None, env=None, getpass_fn=None, out=print, err=None, sleep=None, now=None, tool_mains=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    env = os.environ if env is None else env
    err = err or (lambda s: print(s, file=sys.stderr))
    if not argv or argv[0] not in TOOLS:
        err('usage: cli {%s} SUBCOMMAND … --port wifi[:HOST[:PORT]] (did not access the device)' % '|'.join(TOOLS))
        return 4
    tool, rest = argv[0], argv[1:]
    names = ('--usb-port', '--port') if tool == 'esp' else ('--port',)
    port, rest0 = take_port(rest, names)
    mains = tool_mains or {}
    if port is None or not (port == 'wifi' or port.startswith('wifi:')):
        err('port %r is not Wi-Fi: this wrapper is only for `--port wifi`; USB — the installers themselves (did not access the device)' % port)
        return 4
    sub = rest0[0] if rest0 and not rest0[0].startswith('-') else None
    if (tool == 'l1' and sub in L1_USB_ONLY) or (tool == 'esp' and sub not in ESP_OVER_WIFI):
        err('REFUSED: %s %s — USB only (not sent over Wi-Fi: %s) (did not access the device)' % (
            tool, sub, 'the current loader has no Wi-Fi channel' if tool == 'l1' else 'ESP_NET_*, ESP_FW_*, ESP_RESTART — a second path to the ESP module'))
        return 1
    try:
        host, tcp_port = W.parse_spec(port)
    except ValueError as e:
        err('port %r: %s (did not access the device)' % (port, e))
        return 4
    made = []

    def factory():
        # set and empty — the explicit "module without a password" (0.16.0+); not set — asked from the keyboard, where Enter alone says the same
        pw = bytearray(env['DPOS_WIFI_PASS'].encode('utf-8')) if env.get('DPOS_WIFI_PASS') is not None else bytearray(
            (getpass_fn or getpass.getpass)('ESP module password (DPOSAUTH; Enter alone — the module is set up without a password): ').encode('utf-8'))
        kw = {'sleep': sleep} if sleep else {}
        if now:
            kw['now'] = now
        lk = W.WifiPolicy(W.WifiLink(host, tcp_port, pw, **kw), **kw)
        made.append(lk)
        return lk

    try:
        if tool == 'l3':
            from mcpscope.tools.l3 import installer as I
            return (mains.get('l3') or I.main)(rest0, link_factory=factory, out=out, err=err, sleep=sleep, now=now)
        if tool == 'esp':
            from mcpscope.tools.l2 import esp_ctl as E
            return (mains.get('esp') or E.main)(rest0 + ['--usb-port', 'usb'], link_factory=factory, out=out, err=err, sleep=sleep, now=now)
        from mcpscope.tools.l1 import installer as I1       # l1: main without link_factory — the link constructor is replaced for the duration of the call
        real = L.DposLink
        L.DposLink = lambda spec='auto', timeout=4.0: factory()
        try:
            return (mains.get('l1') or I1.main)(rest0)
        finally:
            L.DposLink = real
    finally:
        for lk in made:
            lk.close()
            lk.wipe()


if __name__ == '__main__':
    sys.exit(main())
