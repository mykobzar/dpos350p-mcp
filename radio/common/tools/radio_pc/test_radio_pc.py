#!/usr/bin/env python3
"""Checks of radio_pc.py (R4-zh) against the "device on PC" link_sim (common/app/link/host/sim_main.c: the real link.c and
proto.c behind a fake ESP) on 127.0.0.1. The device and the network to the device are not touched.

    python3 test_radio_pc.py --sim PATH/link_sim        (built and run by common/app/link/host/run_tests.sh)"""
import argparse
import contextlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import radio_pc as R                            # noqa: E402
from dposlib.client import Dpos, DposError      # noqa: E402
from dposlib.transport import TcpTransport      # noqa: E402

N = [0, 0]


def check(cond, what):
    N[0 if cond else 1] += 1
    if not cond:
        print('FAIL:', what)


def png_decode(b):
    """PNG RGB 8-bit without filters (as radio_pc writes it) → (w, h, bytes)."""
    assert b[:8] == b'\x89PNG\r\n\x1a\n'
    o, idat, w, h = 8, b'', 0, 0
    while o < len(b):
        n, t = struct.unpack_from('>I4s', b, o)
        d = b[o + 8:o + 8 + n]
        assert zlib.crc32(t + d) & 0xffffffff == struct.unpack_from('>I', b, o + 8 + n)[0]
        if t == b'IHDR':
            w, h = struct.unpack_from('>II', d)
        elif t == b'IDAT':
            idat += d
        o += 12 + n
    raw = zlib.decompress(idat)
    rows = b''.join(raw[y * (3 * w + 1) + 1:(y + 1) * (3 * w + 1)] for y in range(h))
    return w, h, rows


def expect_px(x, y):
    v = (x * 31 // 1021) << 11 | (y * 63 // 599) << 5 | 15
    return ((v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31)


def cli(*args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        R.main(list(args))
    return out.getvalue()


def wait_status(d, key, timeout=3.0):
    t = time.monotonic() + timeout
    while time.monotonic() < t:
        if key in R.status(d)['app']:
            return True
        time.sleep(0.02)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sim', required=True)
    a = ap.parse_args()
    p = subprocess.Popen([a.sim, '0'], stdout=subprocess.PIPE, text=True)
    try:
        port = int(p.stdout.readline().split()[1])
        dev = 'tcp:127.0.0.1:%d' % port

        # addresses: home network / loopback only (checked before connecting — the network is not touched)
        for bad in ('tcp:8.8.8.8:5350', 'wifi:1.1.1.1', 'tcp:169.254.1.1:5350'):
            try:
                R.check_host(bad)
                check(False, 'address %s let through' % bad)
            except SystemExit:
                check(True, '')
        check(R.check_host('wifi:192.168.0.10') and R.check_host(dev), 'private address / loopback')

        # rf_link_status v1 block (radio.h): 80 B, ARM layout
        check(R.RF_LINK_V1.size == 80, 'rf_link_status v1 size')
        blk = R.RF_LINK_V1.pack(1, 12345, 6, 0, 10, 0, 900000000, 101700000, -523, 251, 12,
                                180, 0xD3C2, 1, 1, 0, 0, b'RADIO 1\0\0', b'', 77, 1, 0, 0, 0, 900, 2, 1)
        txt = '\n'.join(R.app_block(blk))
        check('PLAY' in txt and 'audio OFF' in txt and '101.70 MHz' in txt and 'PI D3C2' in txt and "'RADIO 1'" in txt
              and 'C/N 25.1' in txt, 'v1 parsing: ' + txt)
        check(R.app_block(b'\x02\x00\x00\x00' + bytes(76))[0].startswith('0000: 02 00'), 'unknown version → dump')

        out = cli('--dev', dev, 'info')
        check('RADIO link 1' in out and 'mem_read' in out and 'touch' in out and '2044' in out, 'info: ' + out)
        check(cli('--dev', dev, 'ping').strip() == 'ok', 'ping')

        d = R.connect(dev)
        s = R.status(d)
        check(s['battery'] == 7 and s['batt_mv'] == 3900 and s['batt_guard'] == 0 and s['guard_mode'] == 0
              and s['guards'] == 1 and b'app=RADIO sim' in s['app'], 'status %r' % s)
        out = cli('--dev', dev, 'status')
        check('level 7/10' in out and 'app=RADIO sim' in out and 'refused (UNMUTE' in out, 'status text: ' + out)

        # whole screenshot: every pixel is checked
        d.close()
        with tempfile.TemporaryDirectory() as tmp:
            fn = os.path.join(tmp, 's.png')
            t0 = time.monotonic()
            cli('--dev', dev, 'shot', fn)
            dt = time.monotonic() - t0
            w, h, rows = png_decode(open(fn, 'rb').read())
            check((w, h) == (1022, 600), 'PNG size')
            bad = sum(1 for y in range(600) for x in range(1022)
                      if tuple(rows[3 * (y * w + x):3 * (y * w + x) + 3]) != expect_px(x, y))
            check(bad == 0, 'pixels mismatched: %d' % bad)
            print('screenshot 1 226 400 B in %.2f s (fake ESP, real time)' % dt)

        # touch: into the queue → the app draws a square
        cli('--dev', dev, 'tap', '100', '200')
        d = R.connect(dev)                                # the ESP module keeps one client: a new one displaces the previous one
        check(wait_status(d, b'last=100,200'), 'touch did not arrive')
        i = d.info
        px = d.mem_read(i.snap_base + 200 * i.screen_stride + 2 * 102, 2)
        check(px == b'\xff\xff', 'touch square on the frame')
        d.touch(10, 10)                                   # library Dpos.touch() — the same TOUCH format
        check(wait_status(d, b'last=10,10'), 'Dpos.touch')

        # UNMUTE guard
        try:
            R.touch(d, R.TOUCH_TAP, 950, 550)
            check(False, 'UNMUTE touch from PC went through')
        except DposError as e:
            check(e.status == 8 and e.detail == 1 and 'only by hand' in e.text, 'refusal: %s' % e)
        check(R.status(d)['touches_refused'] == 1, 'refusal count')
        try:
            cli('--dev', dev, 'tap', '1000', '580')
            check(False, 'CLI: UNMUTE went through')
        except SystemExit as e:
            check('E_STATE' in str(e), 'CLI refusal: %s' % e)
        d.close()
        d = R.connect(dev)
        for x, y in ((1022, 5), (5, 600)):
            try:
                R.touch(d, R.TOUCH_TAP, x, y)
                check(False, 'touch outside the screen')
            except DposError as e:
                check(e.status == 13, 'outside the screen → E_RANGE')

        # MEM_READ — windows only
        for addr, n in ((0x40000000, 16), (0x43ff0000, 64), (0x01c20000, 4), (i.snap_base + i.snap_size - 2, 4)):
            try:
                d.mem_read(addr, n)
                check(False, 'MEM_READ 0x%x went through' % addr)
            except DposError as e:
                check(e.status == 13, 'E_RANGE')

        # ESP module password: DPOSAUTH line (as the ESP has) — dposlib TcpTransport
        d.close()
        d2 = Dpos(TcpTransport('127.0.0.1', port, timeout=2.0, password='test'))
        check(d2.ping(b'auth') == b'auth', 'DPOSAUTH')
        d2.close()

        out = cli('--dev', dev, 'log')
        check('PC connected' in out and 'touch refused' in out and 'touch queued' in out, 'log: ' + out[-400:])

        try:
            cli('--dev', dev, 'reboot')
            check(False, 'reboot without --yes')
        except SystemExit:
            check(True, '')
        cli('--dev', dev, 'reboot', '--yes')
        d = R.connect(dev)
        check(wait_status(d, b'exit=requested') and R.status(d)['reboot'] == 2, 'REBOOT → to the app')
        d.close()
    finally:
        p.kill()
        p.wait()
    print('%s: radio_pc ok %d fail %d' % ('PASS' if not N[1] else 'FAIL', N[0], N[1]))
    sys.exit(1 if N[1] else 0)


if __name__ == '__main__':
    main()
