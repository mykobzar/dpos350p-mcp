#!/usr/bin/env python3
"""radio_pc — check of the RADIO app on the device from the PC via the ESP module (Wi-Fi, home network only; R4-zh, RF-12).

    radio_pc.py [--dev wifi[:ADDRESS] | --dev tcp:ADDRESS:PORT] COMMAND
      info                 info: link version, capabilities, screen
      status               state: battery (protection — radio/radio_batt.c), touch queue, guard, app block
      shot FILE.png        screenshot: RGB565 frame (stride from GET_INFO, 2044 on the device) → PNG
      tap X Y              touch (press-release) — only into the app queue; UNMUTE from the PC is refused
      press X Y / release X Y
      log                  link log (ring buffer in device RAM)
      reboot --yes         ask the app to exit to the loader by ITS OWN path (like the EXIT button)
      ping

PC library — host/dposlib of the base project (Dpos, read-only, imported by path, not copied). ESP module address
for 'wifi' — DPOS_ESP_HOST, password — DPOS_WIFI_PASS (as in dposlib). Connections only to home network /
loopback addresses (RFC 1918, 127/8): the ESP module works only in the home network. Nothing is written to the device disk;
the PNG is written on the PC."""
import argparse
import ipaddress
import os
import socket
import struct
import sys
import zlib

BASE_HOST = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..', 'host')   # host/dposlib of this repository
sys.path.insert(0, os.environ.get('DPOSLIB_PATH', BASE_HOST))
from dposlib.client import Dpos, DposError    # noqa: E402
from dposlib import proto as P                # noqa: E402

TOUCH_TAP, TOUCH_PRESS, TOUCH_RELEASE = 1, 2, 3
STATUS_HDR = 80
GUARD_MODES = {0: 'refused (UNMUTE by finger only)', 1: 'on-screen request, finger enables', 2: 'no guard'}
REBOOT_STATES = {0: 'no', 1: 'requested, reply in transit', 2: 'handed to the app'}


def check_host(spec):
    """wifi[:HOST] / tcp:HOST:PORT → the address must be private or loopback (home network only)."""
    if spec.startswith('wifi'):
        host = spec[5:] or os.environ.get('DPOS_ESP_HOST', '')
    elif spec.startswith('tcp:'):
        host = spec.split(':')[1]
    else:
        raise SystemExit('radio_pc: only wifi[:ADDRESS] or tcp:ADDRESS:PORT')
    for fam, _, _, _, sa in socket.getaddrinfo(host, None, proto=socket.IPPROTO_TCP):
        ip = ipaddress.ip_address(sa[0])
        if not (ip.is_private or ip.is_loopback) or ip.is_link_local:
            raise SystemExit('refused: %s (%s) — not a home network address; the ESP module works only there' % (host, ip))
    return spec


def connect(spec, timeout=2.0):
    d = Dpos(check_host(spec), timeout=timeout)
    d.get_info()
    if not d.info.plugin_build.rstrip(b'\0').startswith(b'RADIO link'):
        raise SystemExit('the device is not running RADIO with link: build=%r' % d.info.plugin_build)
    return d


def png_rgb565(raw, w, h, stride):
    """RGB565 LE (R — upper 5 bits, as the core's RGB565()) with a line step of stride bytes → PNG (no PIL: zlib + struct)."""
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        line = raw[y * stride:y * stride + 2 * w]
        for (v,) in struct.iter_unpack('<H', line):
            rows += bytes(((v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(bytes(rows), 6)) + chunk(b'IEND', b''))


def screenshot(d):
    i = d.info
    if not i.snap_base or i.snap_size < i.screen_stride * i.screen_h:
        raise SystemExit('the device did not give the frame address (GET_INFO snap_base)')
    raw = d.mem_read(i.snap_base, i.screen_stride * i.screen_h)
    return png_rgb565(raw, i.screen_w, i.screen_h, i.screen_stride)


def status(d):
    raw = d.request(P.GET_STATUS)
    s = P.StatusV2.unpack(raw)
    h = raw[40:STATUS_HDR].ljust(STATUS_HDR - 40, b'\0')
    st_addr, st_len, log_addr, log_size, log_head = struct.unpack_from('<5I', h, 0)
    tq, gmode, gmask, reboot = h[20], h[21], h[22], h[23]
    taken, refused, link_fail, step_max = struct.unpack_from('<4I', h, 24)
    app = raw[STATUS_HDR:STATUS_HDR + st_len]
    return dict(uptime_s=s.frame * 20 / 1000, battery=s.battery, batt_guard=s.batt_guard, batt_mv=s.batt_mv,
                batt_pct=s.batt_pct, batt_minutes=s.batt_minutes, touch_queue=tq, guard_mode=gmode, guards=gmask,
                reboot=reboot, touches_taken=taken, touches_refused=refused, link_fail=link_fail, step_max_us=step_max,
                status_addr=st_addr, status_len=st_len, log_addr=log_addr, log_size=log_size, log_head=log_head, app=app)


# App block: struct rf_link_status version 1 (common/app/radio/radio.h, ARM layout, little-endian, 80 B).
# If the structure changes, its version changes, and here — a new layout; an unknown version is printed as hex.
RF_LINK_V1 = struct.Struct('<II4BII4hH4B9s3s2x8I')
RF_LINK_V1_NAMES = ('version uptime_ms state aud_state aud_vol_pct page fs f_hz rf_db10 cn_db10 bler_pct10 snr_scan_db10 pi '
                    'stereo rds_sync plan_mode batt_state ps pad frames lost_blocks dup_frames bad_frames under pause_max_us '
                    'clk0_changes clk1_sets').split()
RS_NAMES = ['BOOT', 'NODESIGN', 'SETUP', 'IDLE', 'SCAN', 'TUNE', 'PLAY', 'STOPPED', 'ERROR']
AS_NAMES = ['OFF', 'START', 'ON', 'RAMP', 'OFFING']
PAGES = ['MAIN', 'LIST', 'MEAS', 'DIAG']


def app_block(a):
    """App block → lines: rf_link_status v1, "key=value" text or a hex dump."""
    if len(a) >= 4 and struct.unpack_from('<I', a)[0] == 1 and len(a) == RF_LINK_V1.size:
        v = dict(zip(RF_LINK_V1_NAMES, RF_LINK_V1.unpack(a)))
        nm = lambda t, i: t[i] if i < len(t) else str(i)   # noqa: E731
        ps = v['ps'].split(b'\0')[0].decode('latin-1')
        return ['RADIO v1: %s, audio %s %d %%, page %s, running %.1f s' % (
                    nm(RS_NAMES, v['state']), nm(AS_NAMES, v['aud_state']), v['aud_vol_pct'], nm(PAGES, v['page']),
                    v['uptime_ms'] / 1000),
                'frequency %.2f MHz, fs %d, plan %d; RF %.1f dB, C/N %.1f dB, BLER %.1f %%, scan SNR %.1f dB' % (
                    v['f_hz'] / 1e6, v['fs'], v['plan_mode'], v['rf_db10'] / 10, v['cn_db10'] / 10, v['bler_pct10'] / 10,
                    v['snr_scan_db10'] / 10),
                'RDS: PI %04X PS %r, sync %d, stereo %d; battery protection %d' % (v['pi'], ps, v['rds_sync'], v['stereo'],
                                                                            v['batt_state']),
                'frames %d, lost blocks %d, duplicates %d, bad %d, audio underruns %d, PE1 pause max %d us, CLK0 %d, CLK1 %d' % (
                    v['frames'], v['lost_blocks'], v['dup_frames'], v['bad_frames'], v['under'], v['pause_max_us'],
                    v['clk0_changes'], v['clk1_sets'])]
    if a and all(32 <= c < 127 or c in (9, 10, 13) for c in a):
        return a.decode('ascii').rstrip('\n').split('\n')
    return ['%04x: %s' % (o, a[o:o + 16].hex(' ')) for o in range(0, len(a), 16)]


def status_text(s):
    g = {0: 'normal', 1: 'low (2/10)', 2: 'all stopped (1/10)'}.get(s['batt_guard'], s['batt_guard'])
    out = ['running %.1f s' % s['uptime_s'],
           'battery: level %d/10, %s %%, %d mV, remaining %s min; protection (radio_batt.c): %s' % (
               s['battery'], '—' if s['batt_pct'] == 255 else s['batt_pct'], s['batt_mv'],
               '—' if s['batt_minutes'] == 0xFFFF else s['batt_minutes'], g),
           'touches from PC: queued %d, taken %d, refused/dropped %d; guard: %s, areas %d' % (
               s['touch_queue'], s['touches_taken'], s['touches_refused'], GUARD_MODES.get(s['guard_mode'], s['guard_mode']),
               bin(s['guards']).count('1')),
           'exit by REBOOT: %s; ESP exchange failures %d; longest step %d us' % (
               REBOOT_STATES.get(s['reboot'], s['reboot']), s['link_fail'], s['step_max_us']),
           '— app (%d B) —' % s['status_len']]
    out += app_block(s['app'])
    return '\n'.join(out)


def read_log(d):
    s = status(d)
    raw = d.mem_read(s['log_addr'], s['log_size'])
    magic, head, size = struct.unpack_from('<3I', raw)
    if magic != 0x474f4c4c:
        raise SystemExit('link log: no LLOG marker')
    buf = raw[16:16 + size]
    n = min(head, size)
    text = bytes(buf[(head - n + i) % size] for i in range(n)).decode('ascii', 'replace')
    return text if head <= size else text.split('\n', 1)[-1]     # the first line may have been half overwritten


def touch(d, act, x, y):
    d.request(P.TOUCH, struct.pack('<BBHHH', act, 0, x, y, 2))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--dev', default=os.environ.get('RADIO_PC_DEV', 'wifi'), help='wifi[:ADDRESS] or tcp:ADDRESS:PORT')
    ap.add_argument('--timeout', type=float, default=2.0)
    sp = ap.add_subparsers(dest='cmd', required=True)
    sp.add_parser('info')
    sp.add_parser('status')
    sp.add_parser('ping')
    sp.add_parser('log')
    p = sp.add_parser('shot')
    p.add_argument('png')
    for name in ('tap', 'press', 'release'):
        p = sp.add_parser(name)
        p.add_argument('x', type=int)
        p.add_argument('y', type=int)
    p = sp.add_parser('reboot')
    p.add_argument('--yes', action='store_true', help='yes, exit RADIO to the loader')
    a = ap.parse_args(argv)
    if a.cmd == 'reboot' and not a.yes:
        raise SystemExit('reboot: add --yes (the app exits by its own EXIT path: audio and output are switched off)')
    d = connect(a.dev, a.timeout)
    try:
        if a.cmd == 'info':
            i = d.info
            print('link: %s, protocol %d.%d, capabilities %s' % (i.plugin_build.rstrip(b'\0').decode(), i.proto_major,
                                                               i.proto_minor, ','.join(i.caps_names())))
            print('screen %d×%d, line %d B, frame 0x%08x (%d B)' % (i.screen_w, i.screen_h, i.screen_stride, i.snap_base,
                                                                   i.snap_size))
        elif a.cmd == 'status':
            print(status_text(status(d)))
        elif a.cmd == 'ping':
            print('ok' if d.ping(b'radio') == b'radio' else 'MISMATCH')
        elif a.cmd == 'log':
            print(read_log(d), end='')
        elif a.cmd == 'shot':
            png = screenshot(d)
            with open(a.png, 'wb') as f:
                f.write(png)
            print('%s: %d×%d, %d B' % (a.png, d.info.screen_w, d.info.screen_h, len(png)))
        elif a.cmd in ('tap', 'press', 'release'):
            touch(d, {'tap': TOUCH_TAP, 'press': TOUCH_PRESS, 'release': TOUCH_RELEASE}[a.cmd], a.x, a.y)
            print('queued in the app')
        elif a.cmd == 'reboot':
            d.request(P.REBOOT)
            print('requested: the app will exit by its own EXIT path (if the FPGA design allows — see the screen)')
    except DposError as e:
        txt = getattr(e, 'text', '') or ''
        raise SystemExit('device refused: %s %s' % (P.STATUS_NAMES.get(e.status, e.status), txt))
    finally:
        d.close()


if __name__ == '__main__':
    main()
