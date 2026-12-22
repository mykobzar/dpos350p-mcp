#!/usr/bin/env python3
"""L2-V: ESP module commands through the loader over USB: state, network, restart, app deletion.

  python3 esp_ctl.py state|fw-stat                                  read only, the device does not change (no --go)
  python3 esp_ctl.py net-set --ssid NAME [--pass-file FILE] --rollback-dir D --go     home network (password — from a file or the keyboard)
  python3 esp_ctl.py ap-pass [--pass-file FILE] --rollback-dir D --go                own access point password
  python3 esp_ctl.py net-forget --rollback-dir D --go                                forget the home network
  python3 esp_ctl.py restart --rollback-dir D --go                                   ESP module restart (frame — since 0.14.3; on 0.14.2 "not supported")
  python3 esp_ctl.py fw-cancel --rollback-dir D --go                                 discard an image or probe accepted by the ESP module (ESP_FW_CANCEL; L2-S merge,
                                                                                     review: an image with src = 1 after a drop on APPLY stays READY without a timeout)
  python3 esp_ctl.py probe --rollback-dir D --go                                     check of the frame 9 and 10 path with a probe (L2-G): BEGIN with the "probe" flag →
                                                                                     DATA with CRC-32 check → CANCEL → ESP_FW_STAT/ESP_STATE: ESP module idle, same firmware;
                                                                                     "apply" and "confirm" are never sent (they are not in the command list)
  python3 esp_ctl.py app-delete --name NAME --rollback-dir D [--drop-tmp] --go        app deletion (PC copy of CAL/ and its comparison — before the request)

Acting commands: without --go — only PC-side checks and the list; execution — `--go` and DPOS_ROLLOUT_OK=1. The password is not accepted on the command line,
is never printed and never written to the journal. Port — only `usb` or an explicit port with VID:PID 8888:2222.
Exit codes: 0 done; 1 refused — nothing changed; 2 outcome not verified (command sent, reply lost — read `state`); 4 not started."""
import argparse
import getpass
import os
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1.installer import Ctx, Refused, need_battery  # noqa: E402,F401
from mcpscope.tools.l2 import esp_lib as EL  # noqa: E402
from mcpscope.tools.l2 import esp_proto as P  # noqa: E402
from mcpscope.tools.m0.installer import Fail, usb_port_ok  # noqa: E402

ACTIONS = ('net-set', 'ap-pass', 'net-forget', 'restart', 'app-delete', 'fw-cancel', 'probe')


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Fail(4, 'argument error: ' + message)


def build_parser():
    ap = _Parser(description=__doc__.split('\n')[0], allow_abbrev=False)
    ap.add_argument('cmd', choices=('state', 'fw-stat') + ACTIONS)
    ap.add_argument('--usb-port', default='usb')
    ap.add_argument('--rollback-dir', help='journal folder on the PC (absolute path); required for acting commands')
    ap.add_argument('--ssid', help='net-set: home network name (1…32 bytes)')
    ap.add_argument('--pass-file', help='net-set, ap-pass: file with the password (otherwise — from the keyboard); no password on the command line')
    ap.add_argument('--name', help='app-delete: app folder name')
    ap.add_argument('--drop-tmp', action='store_true', help='app-delete: also delete the contents of TMP/ (no copy is made)')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--dry-run', action='store_true')
    g.add_argument('--go', action='store_true', help='execute; needs DPOS_ROLLOUT_OK=1')
    return ap


def read_password(a, getpass_fn, prompt):
    if a.pass_file:
        try:
            if os.stat(a.pass_file).st_mode & 0o077:
                sys.stderr.write('warning: the password file is accessible to other users\n')
            with open(a.pass_file, 'rb') as f:
                pw = f.read().rstrip(b'\r\n')
        except OSError as e:
            raise Fail(1, 'password file is not readable: %s' % type(e).__name__) from None
    else:
        pw = getpass_fn(prompt).encode('utf-8', 'replace')
    return bytearray(pw)


def fmt_addr(v):
    return socket.inet_ntoa(struct.pack('<I', v)) if v else '—'          # IPv4 in network byte order (ESP frames spec)


def show_state(st, out):
    d, c, n, f = st['dsu'], st['dsc'], st['dln'], st['dsf']
    if d:
        out('ESP module firmware: version %s, length %d, CRC-32 %s; update state %s%s%s' % (
            d['run_version'], d['run_len'], '%08x' % d['run_crc'] if d['run_crc_known'] else '—', P.M_NAMES[d['state']],
            ', ON TRIAL (%d s until automatic rollback)' % d['trial_left'] if d['on_trial'] else '', ', busy loading the FPGA design' if d['busy_fpga'] else ''))
    if c:
        out('network: home %s%s; %s; address %s; signal %d dBm; own access point password %s%s' % (
            'set "%s"' % c['ssid'] if c['home'] else 'not set', '', 'connected' if c['in_net'] else 'not connected' + (', own access point up' if c['ap_on'] else ''),
            fmt_addr(c['addr']), c['rssi'], 'set' if c['ap_pass_set'] else 'not set',
            '; settings changed, take effect after the ESP module restarts' if c['changed'] else ''))
    if n:
        out('lines: levels %#x, outputs enabled %#x, pull-ups %#x pull-downs %#x, "active without a command" %d' % (
            n['levels'], n['outputs'], n['pull_up'], n['pull_down'], n['uncommanded']))
    if f:
        out('button key: %s; FPGA design: state %d, result %d' % ('PRESSED' if f['key_pressed'] else 'not pressed', f['state'], f['result']))
    missing = [name for bit, name in ((1, 'firmware'), (2, 'network'), (4, 'lines'), (8, 'key/FPGA design')) if not st['mask'] & bit]
    if missing:
        out('NOT received from the ESP module: %s' % ', '.join(missing))


def main(argv=None, link_factory=None, out=print, err=None, sleep=None, now=None, getpass_fn=None, ports_fn=None, l3_main=None):
    err = err or (lambda s: print(s, file=sys.stderr))
    pw = None
    try:
        a = build_parser().parse_args(argv)
        why = usb_port_ok(a.usb_port, ports_fn)
        if why:
            raise Fail(1, why)
        act = a.cmd in ACTIONS
        if act and (not a.rollback_dir or not os.path.isabs(a.rollback_dir)):
            raise Fail(4, '--rollback-dir: an absolute path is required (journal)')
        if a.cmd == 'net-set' and not a.ssid:
            raise Fail(4, 'net-set: --ssid is required')
        if a.cmd == 'app-delete':
            if not a.name:
                raise Fail(4, 'app-delete: --name is required')
            from mcpscope.tools.l3 import installer as I3
            if not I3.A.APP_RE.match(a.name):
                raise Fail(1, 'app name %r does not follow the app folder naming rules' % a.name)
        if a.cmd in ('net-set', 'ap-pass'):                      # PC-side checks before the device: name and password are valid (as in the ESP module)
            if not a.go:
                out('--dry-run: name and password are not read; list: %s' % ('ESP_NET_SET (home network)' if a.cmd == 'net-set' else 'ESP_NET_SET (access point password)'))
                return 0
    except Fail as e:
        err(('REFUSED before accessing the device: %s' if e.code == 1 else '%s (did not access the device)') % e)
        return e.code
    if act and not a.go:
        out('--dry-run: did not access the device; list: %s' % {
            'net-forget': 'ESP_NET_FORGET', 'restart': 'ESP_RESTART', 'probe': 'GET_INFO, battery ≥ 40 %, ESP_STATE; ESP_FW_BEGIN(probe) → ESP_FW_DATA × 3 → ESP_FW_CANCEL → ESP_FW_STAT, ESP_STATE (no flash writes, no "apply" and "confirm")', 'fw-cancel': 'ESP_FW_CANCEL (the image accepted by the ESP module is discarded)',
            'app-delete': 'PC copy of the app CAL/ and comparison → APP_DELETE /apps/<NAME> (question on the device screen) → check (detailed list from reading '
                          'the device: `tools/l3/installer.py remove` without --yes)'}[a.cmd])
        return 0
    if act and os.environ.get('DPOS_ROLLOUT_OK') != '1':
        err('DPOS_ROLLOUT_OK=1 is required as explicit confirmation (safety rules): did not access the device')
        return 4
    if a.cmd == 'app-delete':
        return _app_delete(a, link_factory, out, err, sleep, now, l3_main)
    ssid = None
    if a.cmd in ('net-set', 'ap-pass'):
        try:
            pw = read_password(a, getpass_fn or getpass.getpass, 'Network password: ' if a.cmd == 'net-set' else 'Own access point password: ')
            ssid = a.ssid.encode('utf-8') if a.cmd == 'net-set' else b''
            P.wipe(P.pack_net_set(1 if a.cmd == 'net-set' else 2, ssid, pw))      # check before accessing the device; the copy is wiped
        except ValueError as e:
            P.wipe(pw) if pw else None
            err('REFUSED before accessing the device: %s' % e)
            return 1
        except Fail as e:
            err('REFUSED before accessing the device: %s' % e)
            return e.code
    stamp = time.strftime('%Y%m%d-%H%M%S')
    journal = None
    if act:
        os.makedirs(a.rollback_dir, exist_ok=True)
        journal = os.path.join(a.rollback_dir, '%s-esp-%s-journal.log' % (stamp, a.cmd))
    link = EL.AllowLink(link_factory() if link_factory else L.DposLink(a.usb_port), EL.PROBE_CMDS if a.cmd == 'probe' else EL.CTL_CMDS)
    ctx = Ctx(link, a.rollback_dir or '/', log=out, sleep=sleep, now=now, stamp=stamp, journal=journal)
    esp = EL.Esp(link)
    try:
        return _run(a, esp, ctx, ssid, pw, out, err)
    except Exception as e:                       # noqa: BLE001
        err('UNEXPECTED ERROR %s; outcome not verified: read state' % type(e).__name__)
        ctx.log('unexpected error %s' % type(e).__name__)
        return 2
    finally:
        if pw:
            P.wipe(pw)
        link.close()


def _run(a, esp, ctx, ssid, pw, out, err):
    try:
        info = L.get_info(esp.link)
        esp.info = info
        ctx.log('loader: %s; %s' % (info.build, P.caps_text(info)))
        esp.need_cap(P.CAP_ESP)
        if a.cmd == 'state':
            show_state(esp.state(), out)
        elif a.cmd == 'fw-stat':
            b = esp.fw_stat()
            out('firmware replacement request: %s (channel %s, phase %d, battery at request %d %%)' % (
                P.FW_NAMES[b['state']], 'Wi-Fi' if b['channel'] else 'USB', b['phase'], b['batt'] * 10))
            if b['dsu']:
                out('ESP module: reception %s, received %d of %d bytes, last error %d' % (P.M_NAMES[b['dsu']['state']], b['dsu']['rx_next'], b['dsu']['len'], b['dsu']['last_err']))
        elif a.cmd in ('net-set', 'ap-pass'):
            ctx.log('ESP_NET_SET: %s' % ('home network (name length %d)' % len(ssid) if a.cmd == 'net-set' else 'own access point password'))
            c = esp.net_set(ssid, pw, ap=a.cmd == 'ap-pass')
            ctx.log('ESP_NET_SET done')
            out('written%s. The network does not change at once — the settings take effect after the ESP module restarts ("changed" bit: %s). The password is not visible in the ESP module reply; '
                'success is confirmed by connecting to the network after the restart.' % ('' if a.cmd == 'ap-pass' else ' (network name "%s")' % c['ssid'], 'yes' if c['changed'] else 'no'))
        elif a.cmd == 'net-forget':
            ctx.log('ESP_NET_FORGET')
            c = esp.net_forget()
            out('home network forgotten (set: %s); takes effect after the ESP module restarts' % ('yes' if c['home'] else 'no'))
        elif a.cmd == 'fw-cancel':
            ctx.log('ESP_FW_CANCEL')
            b = esp.fw_cancel()
            d = b['dsu']
            out('image discarded: ESP module — %s' % (P.M_NAMES[d['state']] if d else 'state not read'))
            if d and d['state'] not in (P.M_IDLE,):
                err('ESP module not in IDLE (%s): read state' % P.M_NAMES[d['state']])
                return 2
        elif a.cmd == 'probe':
            return _probe(esp, ctx, out, err)
        elif a.cmd == 'restart':
            ctx.log('ESP_RESTART')
            esp.restart()
            out('ESP module restart accepted: the ESP module will restart no earlier than in 0.5 s')
        return 0
    except P.NoCapability as e:
        err('REFUSED: %s' % e.text)
        return 1
    except Refused as e:
        err('REFUSED: %s' % e)
        return 1
    except EL.Unsure as e:
        ctx.log('outcome not verified: %s' % e)
        err('OUTCOME NOT VERIFIED: %s. Read the state (state), do not repeat blindly.' % e)
        return 2
    except L.DeviceError as e:
        ctx.log('device refusal: %s' % P.explain(e))
        err('%s: %s' % ('OUTCOME NOT VERIFIED' if e.detail == 24 else 'REFUSED', P.explain(e)))
        return 2 if e.detail == 24 else 1
    except L.LinkLost as e:
        err('link to the device lost (%s): %s' % (type(e).__name__, 'outcome not verified' if a.cmd in ACTIONS else 'nothing changed'))
        return 2 if a.cmd in ACTIONS else 1
    except ValueError as e:
        err('device reply does not match the layout: %s' % e)
        return 2 if a.cmd in ACTIONS else 1


def _same_fw(d, before):
    return (d['run_version'], d['run_len'], d['run_crc'], d['on_trial']) == before


def _probe(esp, ctx, out, err):
    """Probe of the frame 9 and 10 path (L2-G). The probe image is SYNTHETIC (`esp_installer.probe_data`, 8192 bytes, CRC-32 computed here),
    not the image installed on the ESP module: with the "probe" flag the ESP module only checks the chunks by CRC-32 in memory and writes nothing to flash; the real image
    would have to be sent without the flag — that is a write to the second partition, and "begin" without the flag while on trial (TRIAL) is refused. Step 6 of the installer does the same probe.
    Version and checksum of the installed firmware are read BEFORE and AFTER via ESP_STATE and compared: "same firmware". Codes: 0 path verified, ESP module idle; 1 probe failed
    (refusal), ESP module idle verified; 2 outcome not verified (link drop, ESP module did not return to idle)."""
    from mcpscope.tools.l2 import esp_installer as EI
    import zlib
    need_battery(ctx, 'before the probe')
    d = esp.state()['dsu']
    if d is None:
        err('REFUSED: the ESP module gave no firmware state (DSU1): nothing changed')
        return 1
    if d['state'] in (P.M_RX, P.M_READY, P.M_APPLYING):
        err('REFUSED: the ESP module holds an accepted image (%s): the probe would discard it; first fw-stat / fw-cancel. Nothing changed' % P.M_NAMES[d['state']])
        return 1
    if d['busy_fpga']:
        err('REFUSED: the ESP module is busy loading an FPGA design: nothing changed')
        return 1
    before = (d['run_version'], d['run_len'], d['run_crc'], d['on_trial'])
    data = EI.probe_data()
    crc = zlib.crc32(data) & 0xffffffff
    ctx.log('probe: %d bytes, CRC-32 %08x; running firmware %s' % (len(data), crc, d['run_version']))
    fail = None
    try:
        pb = esp.send_image(data, crc, '', True)
        if pb['dsu']['state'] != P.M_PROBE_OK or pb['dsu']['rx_next'] != len(data):
            raise L.DeviceError(P.ESP_FW_DATA, L.E_STATE, 'the probe did not reach PROBE_OK', 18)
        ctx.log('chunks accepted, CRC-32 matched (PROBE_OK)')
    except (L.DeviceError, L.LinkLost, ValueError) as e:
        fail = e
        ctx.log('probe failed: %s' % (P.explain(e) if isinstance(e, L.DeviceError) else type(e).__name__))
    # ESP_FW_CANCEL — always (removes the probe or a partial reception), then the idle check
    problems = []
    try:
        cb = esp.fw_cancel()
        if cb['dsu'] is None or cb['dsu']['state'] != P.M_IDLE:
            problems.append('after ESP_FW_CANCEL the ESP module is not in IDLE')
        s = esp.fw_stat()
        st = esp.state()['dsu']
        if s['dsu'] is None or s['dsu']['state'] != P.M_IDLE or st is None or st['state'] != P.M_IDLE:
            problems.append('ESP_FW_STAT/ESP_STATE: ESP module not in IDLE')
        elif not _same_fw(st, before):
            problems.append('running firmware changed: was %s, now %s' % (before, (st['run_version'], st['run_len'], st['run_crc'], st['on_trial'])))
    except (L.DeviceError, L.LinkLost, ValueError) as e:
        problems.append('idle not verified: %s' % (P.explain(e) if isinstance(e, L.DeviceError) else type(e).__name__))
    if problems:
        err('OUTCOME NOT VERIFIED: %s. Read state; to reset reception — fw-cancel (the ESP module also resets by itself after 60 s)' % '; '.join(problems))
        ctx.log('result: not idle: %s' % '; '.join(problems))
        return 2
    if fail is not None:
        err('PROBE FAILED: %s. ESP module idle, firmware unchanged (%s)' % (
            P.explain(fail) if isinstance(fail, L.DeviceError) else 'link dropped (%s)' % type(fail).__name__, before[0]))
        return 1
    out('frame 9 and 10 path verified by a probe: BEGIN(probe) → DATA × %d (CRC-32 matched, PROBE_OK) → CANCEL → IDLE; firmware unchanged (%s), nothing written to flash; '
        '"apply" and "confirm" were not sent' % (-(-len(data) // esp.max_data()), before[0]))
    ctx.log('result: path verified')
    return 0


def _app_delete(a, link_factory, out, err, sleep, now, l3_main):
    from mcpscope.tools.l3 import installer as I3
    argv = ['remove', '--name', a.name, '--rollback-dir', a.rollback_dir, '--port', a.usb_port, '--yes']
    if a.drop_tmp:
        argv.append('--drop-tmp')
    return (l3_main or I3.main)(argv, link_factory=link_factory, out=out, err=err, sleep=sleep, now=now)


if __name__ == '__main__':
    sys.exit(main())
