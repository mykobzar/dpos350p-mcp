#!/usr/bin/env python3
"""Stage 1c: FPGA pin map without intervention. Change a device setting, capture the SAMPLE chain via the ESP, compare.

    fpga_pins.py baseline [-n 64]      idle statistics: which bits are constant, which are noisy
    fpga_pins.py sweep                 sweep of settings, file in dpos350p/ref/probe/
    fpga_pins.py more                  bandwidth without CH2, timebases, trigger, run/stop, trace offsets
    fpga_pins.py adc                   fine offset sweep: which chain bit is which bit of which ADC line
    fpga_pins.py gen                   constant generator level ±1 V: looking for the DAC pins (PHYSICAL OUTPUT)
    fpga_pins.py show FILE             which bits respond to which setting

SAMPLE only reads. The ESP firmware has no commands for writing the FPGA design or for Extest. Settings are restored at the end.
"""
import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import time

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
sys.path.insert(0, os.path.join(ROOT, 'host'))
from dposlib.client import Dpos  # noqa: E402

BITS = 544
GEN_DC = 13
HOST = 'http://' + __import__('os').environ.get('DPOS_ESP_HOST', '')   # address of the ESP module; no default


def dev():
    """The first request after displacing another client is sometimes lost, so we retry."""
    d = Dpos('wifi', timeout=2.0)
    for i in range(4):
        try:
            d.get_status()
            return d
        except Exception:
            if i == 3:
                raise


def auth():
    return '%s:%s' % (os.environ.get('DPOS_WIFI_USER', 'admin'), os.environ.get('DPOS_WIFI_PASS', ''))


AUTH = auth()


class JtagBusy(RuntimeError):
    """ESP 409: the device is off, an FPGA design is being loaded (launcher/HTTP), or JTAG is busy with another read."""


def jtag(op, bits, fill=0):
    """JTAG read via the ESP. A non-2xx response raises an exception with the ESP text (409 is JtagBusy) instead of parsing empty JSON."""
    r = subprocess.run(['curl', '-sS', '-m', '10', '-K', '-', '-X', 'POST', '-w', '\n%{http_code}',
                        '%s/api/jtag/read?op=%#x&bits=%d&fill=%d' % (HOST, op, bits, fill)],
                       input='user = "%s"\n' % AUTH, capture_output=True, text=True)
    if r.returncode:
        raise ConnectionError('ESP JTAG: curl %d: %s' % (r.returncode, r.stderr.strip()[:120]))
    body, _, code = r.stdout.rpartition('\n')
    if code == '409':
        raise JtagBusy('ESP JTAG 409: %s' % body.strip()[:120])
    if not code.startswith('2'):
        raise ConnectionError('ESP JTAG HTTP %s: %s' % (code, body.strip()[:120]))
    return bytes.fromhex(json.loads(body)['hex'])


def snap():
    return np.unpackbits(np.frombuffer(jtag(1, BITS), 'u1'), bitorder='little')[:BITS]


def snaps(n):
    return np.array([snap() for _ in range(n)])


def bitlist(ix):
    return ' '.join(str(i) for i in ix)


def baseline(n):
    s = snaps(n)
    m = s.mean(0)
    print('snapshots %d: always 0: %d, always 1: %d, changing: %d' % (n, (m == 0).sum(), (m == 1).sum(), ((m > 0) & (m < 1)).sum()))
    act = np.nonzero((m > 0) & (m < 1))[0]
    print('changing:', ' '.join('%d:%.2f' % (i, m[i]) for i in act))
    print('by remainder modulo 4 (ones, changing):', [(int((m[k::4] == 1).sum()), int(((m[k::4] > 0) & (m[k::4] < 1)).sum())) for k in range(4)])


def stimuli(d, cur):
    """(name, action). Relays at most 5 times/s: the polling has a pause."""
    out = []
    for ch in (0, 1):
        for i in range(13):
            out.append(('ch%d_vdiv%d' % (ch + 1, i), lambda c=ch, i=i: d.set_channel(c, vdiv_idx=i)))
        out.append(('ch%d_vdiv_back' % (ch + 1), lambda c=ch: d.set_channel(c, vdiv_idx=cur[c].vdiv_idx)))
        for v in (1, 0):
            out.append(('ch%d_coupling%d' % (ch + 1, v), lambda c=ch, v=v: d.set_channel(c, coupling=v)))
        for v in (1, 2, 0):
            out.append(('ch%d_bw%d' % (ch + 1, v), lambda c=ch, v=v: d.set_channel(c, bw=v)))
    return out


def sweep():
    d = dev()
    cur = [d.get_channel(0), d.get_channel(1)]
    print('before:', cur[0], cur[1])
    log = {}
    try:
        d.set_channel(1, enabled=1)
        time.sleep(0.4)
        log['base0'] = snaps(16)
        for name, fn in stimuli(d, cur):
            fn()
            time.sleep(0.4)
            log[name] = snaps(8)
            print(name, end=' ', flush=True)
        d.set_channel(1, enabled=0)
        time.sleep(0.4)
        log['ch2_off'] = snaps(8)
        d.set_channel(1, enabled=1)
        time.sleep(0.4)
        log['ch2_on'] = snaps(8)
        log['base1'] = snaps(16)
    finally:
        for c in (0, 1):
            d.set_channel(c, enabled=cur[c].enabled, vdiv_idx=cur[c].vdiv_idx, coupling=cur[c].coupling, bw=cur[c].bw)
        d.close()
    f = os.path.join(ROOT, 'dpos350p/ref/probe', 'pins_%s.npz' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    np.savez_compressed(f, **log)
    print('\n', f)
    show(f)


def more():
    d = dev()
    cur = [d.get_channel(0), d.get_channel(1)]
    tb = d.get_timebase()
    tr = d.get_trigger()
    log = {}
    def st(name, n=8):
        time.sleep(0.4)
        log[name] = snaps(n)
        print(name, end=' ', flush=True)
    try:
        d.set_channel(1, enabled=0)
        st('base0', 16)
        for v in (1, 2, 0):
            d.set_channel(0, bw=v); st('solo_ch1_bw%d' % v)
        d.set_channel(1, enabled=1)
        d.set_channel(0, enabled=0)
        for v in (1, 2, 0):
            d.set_channel(1, bw=v); st('solo_ch2_bw%d' % v)
        d.set_channel(0, enabled=1)
        d.set_channel(1, enabled=0)
        st('base1', 16)
        for e in (1, 0):
            d.set_trigger(edge=e); st('trig_edge%d' % e)
        for s_ in (1, 0):
            d.set_trigger(source=s_); st('trig_src%d' % s_)
        for i in range(12, 34, 3):
            d.set_timebase(i); st('tb_%d' % i, 4)
        d.set_timebase(tb.idx)
        st('tb_back')
        # offsets: fraction of ones in the PWM bits and in the ADC bits
        d.set_channel(1, enabled=1)
        for p_ in range(10, 500, 40):
            d.set_channel(1, pos_px=p_); st('pos2_%03d' % p_, 16)
        d.set_channel(1, pos_px=cur[1].pos_px)
        for p_ in range(10, 500, 80):
            d.set_channel(0, pos_px=p_); st('pos1_%03d' % p_, 16)
    finally:
        for c in (0, 1):
            d.set_channel(c, enabled=cur[c].enabled, vdiv_idx=cur[c].vdiv_idx, coupling=cur[c].coupling, bw=cur[c].bw, pos_px=cur[c].pos_px)
        d.set_timebase(tb.idx)
        d.set_trigger(edge=tr.edge, source=tr.source)
        d.close()
    f = os.path.join(ROOT, 'dpos350p/ref/probe', 'pinsmore_%s.npz' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    np.savez_compressed(f, **log)
    print('\n', f)


def adc():
    d = dev()
    cur = [d.get_channel(0), d.get_channel(1)]
    log = {}
    try:
        d.set_channel(1, enabled=1)
        d.set_channel(0, vdiv_idx=2)   # 5 V/div: a 1 V square wave on CH1 is barely visible
        d.set_channel(1, vdiv_idx=2)
        time.sleep(0.5)
        for c in (0, 1):
            d.set_channel(1 - c, pos_px=250)
            for p_ in range(6, 498, 4):
                d.set_channel(c, pos_px=p_)
                time.sleep(0.2)
                log['c%d_%03d' % (c, p_)] = snaps(6)
            print('channel', c + 1, flush=True)
    finally:
        for c in (0, 1):
            d.set_channel(c, enabled=cur[c].enabled, vdiv_idx=cur[c].vdiv_idx, pos_px=cur[c].pos_px)
        d.close()
    f = os.path.join(ROOT, 'dpos350p/ref/probe', 'pinsadc_%s.npz' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    np.savez_compressed(f, **log)
    print(f)


def gen():
    d = dev()
    g = d.get_gen()
    print('before:', g)
    log = {}
    try:
        for mv in range(-1000, 1001, 100):
            d.set_gen(wave=GEN_DC, ampl_mV=0, offset_mV=mv)
            time.sleep(0.4)
            log['dc_%+05d' % mv] = snaps(8)
        d.set_gen(wave=g.wave, ampl_mV=g.ampl_mV, offset_mV=g.offset_mV, freq_hz=g.freq_hz, duty_permille=g.duty_permille)
        time.sleep(0.4)
        log['back'] = snaps(8)
    finally:
        print('after:', d.set_gen(wave=g.wave, ampl_mV=g.ampl_mV, offset_mV=g.offset_mV, freq_hz=g.freq_hz, duty_permille=g.duty_permille))
        d.close()
    f = os.path.join(ROOT, 'dpos350p/ref/probe', 'pinsgen_%s.npz' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    np.savez_compressed(f, **log)
    print(f)


def dac():
    d = dev()
    g = d.get_gen()
    log = {}
    try:
        for name, kw in (('tri', dict(wave=2, freq_hz=1, ampl_mV=1000, offset_mV=0)), ('tri_small', dict(wave=2, freq_hz=1, ampl_mV=100, offset_mV=0))):
            d.set_gen(**kw)
            time.sleep(1.5)
            t0 = time.time()
            x, t = [], []
            while time.time() - t0 < 12:
                x.append(snap())
                t.append(time.time() - t0)
            log[name] = np.array(x)
            log[name + '_t'] = np.array(t)
    finally:
        print('after:', d.set_gen(wave=g.wave, ampl_mV=g.ampl_mV, offset_mV=g.offset_mV, freq_hz=g.freq_hz, duty_permille=g.duty_permille))
        d.close()
    f = os.path.join(ROOT, 'dpos350p/ref/probe', 'pinsdac_%s.npz' % datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
    np.savez_compressed(f, **log)
    print(f)


def show(f):
    z = np.load(f)
    noisy = np.zeros(BITS, bool)
    for k in ('base0', 'base1'):
        m = z[k].mean(0)
        noisy |= (m > 0) & (m < 1)
    means = {k: z[k].mean(0) for k in z.files}
    steady = {k: np.where(m == 1, 1, np.where(m == 0, 0, -1)) for k, m in means.items()}
    print('noisy at idle: %d' % noisy.sum())
    groups = {}
    for k, v in steady.items():
        groups.setdefault(re.sub(r'\d+$', '', k), []).append((k, v))
    for g, items in groups.items():
        a = np.array([v for _, v in items])
        ok = (a >= 0).all(0) & ~noisy
        ch = np.nonzero(ok & (a.min(0) != a.max(0)))[0]
        print('%-14s %s' % (g, bitlist(ch) or '—'))
        for b in ch:
            print('    bit %3d: %s' % (b, ''.join(str(int(x)) for x in a[:, b])))


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', choices=['baseline', 'sweep', 'more', 'adc', 'gen', 'dac', 'show'])
    ap.add_argument('file', nargs='?')
    ap.add_argument('-n', type=int, default=64)
    a = ap.parse_args()
    {'baseline': lambda: baseline(a.n), 'sweep': sweep, 'more': more, 'adc': adc, 'gen': gen, 'dac': dac, 'show': lambda: show(a.file)}[a.what]()
