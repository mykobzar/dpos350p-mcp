#!/usr/bin/env python3
"""v2 stream recording: ESP (HTTP) → STREAM_OPEN → UDP reception with re-fetch → STREAM_CLOSE → .npy + .json.

Order: POST /api/wtest/spi; POST /api/wtest/start?proto=udp&src=spi&ip=PC&port=P&sec=N (where the ESP sends blocks);
STREAM_OPEN over control (Wi-Fi TCP 5350); reception (in C — dps2udp.c, if _dps2usb.so is built; --py-rx — in Python); STREAM_CLOSE; wait for the end block and re-fetch; POST /api/wtest/stop.

  cd host && ../.venv/bin/python dpos2/stream_cli.py --port wifi --udp-port 5003 -t 60 -o ~/rec/pattern60
  ../.venv/bin/python dpos2/stream_cli.py --port wifi --bytes 100M            # pattern: the device ends the stream itself
  ../.venv/bin/python dpos2/stream_cli.py --port wifi --buffer 0x42000000:0x100000
  ../.venv/bin/python dpos2/stream_cli.py --port wifi --synth 100:3:100 --samples 10M               # sine, raw
  ../.venv/bin/python dpos2/stream_cli.py --port wifi --synth 100:3:100 --samples 10M --codec rice --bits 6 --order 2

ESP password — only from DPOS_WIFI_USER / DPOS_WIFI_PASS, never printed. At the end — one JSON line on stdout.
"""
import argparse
import base64
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))

from dposlib.client import Dpos, DposError          # noqa: E402
from dpos2 import proto2 as P2                       # noqa: E402
from dpos2 import stream as S                        # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
ESP_HOST = os.environ.get('DPOS_ESP_HOST', '')       # address of the ESP module; no default


def parse_size(s):
    m = {'k': 1 << 10, 'K': 1 << 10, 'm': 1 << 20, 'M': 1 << 20, 'g': 1 << 30, 'G': 1 << 30}
    return int(float(s[:-1]) * m[s[-1]]) if s and s[-1] in m else int(float(s))


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def esp_auth():
    """ESP Basic header (like tools/wifi_bench.py). The value is never printed. DPOS_WIFI_PASS set and empty — the module is set up
    without a password (0.16.0+): no header. DPOS_WIFI_PASS without DPOS_WIFI_USER — the name "admin"."""
    u, p = os.environ.get('DPOS_WIFI_USER'), os.environ.get('DPOS_WIFI_PASS')
    u = u or 'admin'
    if not p:
        return None
    return 'Basic ' + base64.b64encode(('%s:%s' % (u, p)).encode()).decode()


def esp_http(host, path, timeout=10):
    """POST to the ESP. host — 'IP' or 'IP:PORT'. Errors — without headers (they contain the password)."""
    h = {}
    a = esp_auth()
    if a:
        h['Authorization'] = a
    q = urllib.request.Request('http://%s%s' % (host, path), method='POST', headers=h, data=b'')
    try:
        return urllib.request.urlopen(q, timeout=timeout).read().decode(errors='replace')
    except urllib.error.HTTPError as e:
        raise RuntimeError('ESP %s: HTTP %d' % (path.split('?')[0], e.code)) from None


def esp_setup(host, pc_ip, port, sec):
    esp_http(host, '/api/wtest/spi')
    return esp_http(host, '/api/wtest/start?proto=udp&src=spi&ip=%s&port=%d&sec=%d' % (pc_ip, port, sec))


def record(dev, esp_host, out, duration=0, total_bytes=0, source=P2.SRC_PATTERN, rate_kBps=0, buffer=None,
           udp_port=5003, stream_id=1, get_cal=True, quiet=False, esp_sec=None, rx_kw=None, pc_ip=None,
           synth=None, samples=0, codec=P2.CODEC_RAW, rice_bits=8, order=1, mid=128):
    """One recording. dev — Dpos (control); esp_host — ESP HTTP address ('IP[:PORT]', None — do not configure). → summary."""
    usb = getattr(dev.tr, 'ep_in', None) == 0x82          # control over usb2 → data from EP1 of the same device
    transport = P2.TR_USB if usb else P2.TR_ESP_UDP
    if usb:
        us = S.UsbBlockStream(dev)
        us.flush_old()
        esp_host = None
        pc_ip = None
    else:
        us = S.UdpStream(udp_port)
        pc_ip = pc_ip or S.local_ip_toward(esp_host.split(':')[0] if esp_host else ESP_HOST)
    t0 = time.monotonic()
    esp_reply = None
    if esp_host:
        sec = esp_sec or (int(duration) + 30 if duration else 3600)
        esp_reply = esp_setup(esp_host, pc_ip, us.port, sec)
        if not quiet:
            log('ESP: SPI stream → udp %s:%d for %d s' % (pc_ip, us.port, sec))
    cal = None
    if get_cal:
        try:
            raw = dev.request(P2.GET_CAL, timeout=2.0)
            try:
                cal = json.loads(raw.decode('utf-8'))
            except (UnicodeDecodeError, ValueError):
                cal = {'raw_hex': raw.hex()}
        except Exception as e:                   # the bare app cannot do GET_CAL yet (DposError/LinkError)
            cal = {'error': str(e)}
    if source == P2.SRC_BUFFER:
        arg0, arg1 = buffer
    elif source == P2.SRC_SYNTH:
        arg0, arg1 = samples, P2.synth_arg(*(synth or (100, 3, 100)))
    else:
        arg0, arg1 = total_bytes, 0
    ckw = dict(codec=codec, rice_bits=rice_bits, order=order, mid=mid) if codec else {}
    rep = S.open_stream(dev, stream_id, source, rate_kBps, arg0, arg1, transport=transport, **ckw)
    if not quiet:
        log('STREAM_OPEN → %s' % rep)
    rx = S.StreamReceiver(out + '.npy', rep['stream_id'], **(rx_kw or {}))
    ctl = S.resend_control(dev, rep['stream_id'])

    def progress(r, bps):
        log('%8.1f MB  %7.3f MB/s  blocks %d  re-fetched %d  lost %d  pending %d' % (
            r.s['payload_bytes'] / 1e6, bps / 1e6, r.s['blocks'], r.s['resent_received'], len(r.lost),
            len(r.missing)))
    why = us.run(rx, ctl, duration=duration, idle=5.0, progress=None if quiet else progress)
    stat = None
    try:
        stat = S.close_stream(dev, rep['stream_id'])
    except DposError as e:
        log('STREAM_CLOSE: %s' % e)
    for _ in range(4):                       # end block and re-fetch of the tail
        if rx.complete:
            break
        if stat:
            rx.expect_until(stat['next_seq'])
        us.run(rx, ctl, idle=1.0)
        if not rx.complete:
            try:
                stat = S.stream_stat(dev, rep['stream_id'])
            except DposError:
                pass
    us.close()
    if esp_host:
        try:
            esp_http(esp_host, '/api/wtest/stop')
        except (OSError, RuntimeError) as e:
            log('ESP stop: %s' % e)
    meta = rx.finish(out + '.json', extra=dict(
        open_reply=rep, open_request=dict(stream_id=stream_id, source=source, transport=transport,
                                          rate_kBps=rate_kBps, arg0=arg0, arg1=arg1, **ckw),
        device_stat=stat, calibration=cal, pc_ip=pc_ip, udp_port=us.port, stop_reason=why,
        esp_reply=esp_reply, recorded_at=time.strftime('%Y-%m-%dT%H:%M:%S%z'),
        wall_seconds=round(time.monotonic() - t0, 3)))
    st = meta['stats']
    ok = not st['unrecoverable_blocks'] and st['end_received']
    return dict(tool='dpos2.stream', status='ok' if ok else 'gaps', npy=out + '.npy', json=out + '.json',
                stop_reason=why, n_samples=meta['n_samples'], bits=meta['bits'], **{k: st[k] for k in (
                    'seconds', 'MBps', 'payload_MBps', 'blocks', 'duplicates', 'bad_crc', 'reordered',
                    'resend_requests', 'resend_blocks_requested', 'resent_received', 'resend_missed',
                    'unrecoverable_blocks', 'gap_samples', 'end_received', 'max_gap_ms')},
                **({'compression': meta['compression']} if meta.get('compression') else {}))


def record_native(dev, esp_host, out, duration=0, total_bytes=0, source=P2.SRC_PATTERN, rate_kBps=0, buffer=None,
                  udp_port=5003, stream_id=1, get_cal=True, quiet=False, esp_sec=None, pc_ip=None, synth=None, samples=0,
                  codec=P2.CODEC_RAW, rice_bits=8, order=1, mid=128, idle=5.0, poll_s=0.02, keep_rice=False,
                  opener=None, before_stop=None):
    """before_stop(stream_id, rx) → dict | None — after reception, before STREAM_CLOSE (tools/deep_rec.py --resend-check over Wi-Fi);
    result — summary['before_stop'].

    Wi-Fi recording with reception in C (usbnative.UdpNative / dps2udp.c): data does not pass through Python; every
    poll_s Python asks for ripe gaps and sends STREAM_RESEND. Result: NAME.dps2 (raw), NAME.npy (in C), NAME.json."""
    from dpos2 import usbnative as U
    from dpos2 import usbrec
    log_ = (lambda *a: None) if quiet else log
    t0 = time.monotonic()
    rx = U.UdpNative(out + '.dps2', udp_port, stream_id=stream_id)
    pc_ip = pc_ip or S.local_ip_toward(esp_host.split(':')[0] if esp_host else ESP_HOST)
    esp_reply = rep = stat = None
    why = 'stopped'
    ctl_err = 0
    extra = None
    try:
        if esp_host:
            sec = esp_sec or (int(duration) + 30 if duration else 3600)
            esp_reply = esp_setup(esp_host, pc_ip, rx.port, sec)
            log_('ESP: SPI stream → udp %s:%d for %d s (reception in C)' % (pc_ip, rx.port, sec))
        cal = None
        if get_cal:
            try:
                raw = dev.request(P2.GET_CAL, timeout=2.0)
                try:
                    cal = json.loads(raw.decode('utf-8'))
                except (UnicodeDecodeError, ValueError):
                    cal = {'raw_hex': raw.hex()}
            except Exception as e:               # the bare app cannot do GET_CAL yet
                cal = {'error': str(e)}
        if source == P2.SRC_BUFFER:
            arg0, arg1 = buffer
        elif source == P2.SRC_SYNTH:
            arg0, arg1 = samples, P2.synth_arg(*(synth or (100, 3, 100)))
        else:
            arg0, arg1 = total_bytes, 0
        ckw = dict(codec=codec, rice_bits=rice_bits, order=order, mid=mid) if codec else {}
        rep = (opener() if opener else      # opener: DEEP_READ P2 / FRAME_READ P1 → reply like STREAM_OPEN
               S.open_stream(dev, stream_id, source, rate_kBps, arg0, arg1, transport=P2.TR_ESP_UDP, **ckw))
        rx.set_stream(rep['stream_id'])
        log_('STREAM_OPEN → %s' % rep)
        ctl = S.resend_control(dev, rep['stream_id'])
        resend = dict(queued=0, unavailable=0)

        def pump(no_resend=False):
            nonlocal ctl_err
            rng = rx.missing(no_resend=no_resend)
            if rng and not no_resend:
                try:
                    q, u = ctl(rng)
                    resend['queued'] += q
                    resend['unavailable'] += u
                except Exception:                # the control channel does not break reception
                    ctl_err += 1

        t_tick, b_tick = time.monotonic(), 0
        while True:
            time.sleep(poll_s)
            t = time.monotonic()
            st = rx.stats()
            if rx.complete:
                why = 'end'
                break
            if duration and st['t_first'] and t - st['t_first'] >= duration:   # both — CLOCK_MONOTONIC
                why = 'duration'
                break
            if idle and t - max(st['t_last'] or 0.0, t0) > idle and not st['missing_now']:
                why = 'idle'
                break
            pump()
            if t - t_tick >= 1.0:
                log_('%8.1f MB  %7.3f MB/s  blocks %d  re-fetched %d  lost %d  pending %d  dropped by kernel %d' % (
                    st['payload'] / 1e6, (st['payload'] - b_tick) / (t - t_tick) / 1e6, st['blocks'],
                    st['resent_received'], st['lost'], st['missing_now'], st['kernel_drops']))
                t_tick, b_tick = t, st['payload']
        if before_stop:
            try:
                extra = before_stop(rep['stream_id'], rx)
            except Exception as e:               # the check does not break the recording
                extra = dict(error='%s: %s' % (type(e).__name__, e))
        try:
            stat = S.close_stream(dev, rep['stream_id'])
        except DposError as e:
            log_('STREAM_CLOSE: %s' % e)
        for _ in range(4):                       # end block and re-fetch of the tail
            if rx.complete:
                break
            if stat:
                rx.expect(stat['next_seq'])
            t_end = time.monotonic() + 1.5
            while time.monotonic() < t_end and not rx.complete:
                time.sleep(poll_s)
                pump()
            if not rx.complete:
                try:
                    stat = S.stream_stat(dev, rep['stream_id'])
                except DposError:
                    pass
        rx.give_up()
    finally:
        st = rx.stats()
        lost = rx.lost()
        rx.close()
        if esp_host:
            try:
                esp_http(esp_host, '/api/wtest/stop')
            except (OSError, RuntimeError) as e:
                log_('ESP stop: %s' % e)
    summary = usbrec.summarize(out, rx, st, 'dpos2.stream_cli/native-udp')
    # .json also in the Python reception format (dpos2-stream: descriptions, n_samples, gaps with index) — read by MCP and view
    holes = summary.pop('holes') or []
    summary['device_gaps'] = summary.pop('gaps')
    summary.update(format='dpos2-stream', version=1, n_samples=summary['samples'], base_sample=0,
                   dtype=({32: '<u4', 16: '<u2'}.get(summary['bits'], '|u1') if summary['codec'] == 0 else '|u1'),
                   descriptions=[dict(desc=summary['description'])] if summary['description'] else [],
                   gaps=holes[:10000])
    if keep_rice:
        summary['rice_file'] = dict(path=out + '.rice', blocks=usbrec.keep_rice(out))
    lost_ranges = P2.to_ranges(lost)
    summary.update(open_reply=rep, device_stat=stat, calibration=cal, pc_ip=pc_ip, udp_port=rx.port,
                   stop_reason=why, esp_reply=esp_reply, resend=dict(resend, control_errors=ctl_err),
                   **({'before_stop': extra} if extra is not None else {}), lost_ranges=lost_ranges[:1000], recorded_at=time.strftime('%Y-%m-%dT%H:%M:%S%z'),
                   wall_seconds=round(time.monotonic() - t0, 3))
    with open(out + '.json', 'w') as f:
        json.dump(summary, f, ensure_ascii=False, indent=1)
    r = summary['receive']
    ok = not st['lost'] and st['end_seen'] and not st['missing_now'] and not st['kind'][3]   # kind 3 — gap on the device
    status = 'restart' if st['restarts'] else 'ok' if ok else 'gaps'   # restart: the stream started over (new kind 1 seq 0)
    return dict(tool='dpos2.stream', receiver='c', status=status, npy=out + '.npy', json=out + '.json',
                stop_reason=why, n_samples=summary['samples'], bits=summary['bits'],
                seconds=round((st['t_last'] - st['t_first']) or 0, 3), MBps=r['MBps'], payload_MBps=r['payload_MBps'],
                blocks=st['blocks'], duplicates=st['duplicates'], bad_crc=st['bad_crc'], reordered=st['reordered'],
                resend_requests=st['resend_requests'], resend_blocks_requested=st['resend_blocks_requested'],
                resent_received=st['resent_received'], resend_missed=resend['unavailable'],
                unrecoverable_blocks=st['lost'], kernel_drops=st['kernel_drops'], gap_blocks=st['kind'][3],
                gap_samples=summary['gap_samples'], max_gap_ms=round(st['max_gap'] * 1e3, 2),
                restarts=st['restarts'], end_received=bool(st['end_seen']), convert=summary['convert'],
                **({'before_stop': extra} if extra is not None else {}),
                **({'compression': summary['compression']} if summary['compression'] else {}))


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--port', default='wifi', help="control: wifi[:HOST], tcp:HOST:PORT or usb2 (bare app: data over USB EP1 too)")
    a.add_argument('--esp', default=None, help="ESP HTTP 'IP[:PORT]' (default: host from --port); 'none' — do not configure")
    a.add_argument('--udp-port', type=int, default=5003)
    a.add_argument('--pc-ip', default=None, help='PC IP for the ESP (default: the one through which the ESP is visible)')
    a.add_argument('-o', '--out', default=None, help='path without extension (default ./dpos2_<time>)')
    a.add_argument('-t', '--duration', type=float, default=0, help='s; then STREAM_CLOSE')
    a.add_argument('--bytes', type=parse_size, default=0, help='pattern: total bytes (arg0), the device ends the stream itself')
    a.add_argument('--buffer', default=None, help='buffer source: ADDR:LEN (DRAM 0x40000000..0x44000000)')
    a.add_argument('--synth', default=None, help="synth source: AMP:NOISE:PERIOD (codes, codes, samples), e.g. 100:3:100")
    a.add_argument('--samples', type=parse_size, default=0, help='synth: total samples (0 — until -t/CLOSE)')
    a.add_argument('--codec', choices=('raw', 'rice'), default='raw', help='rice: compression on the device (buffer/synth)')
    a.add_argument('--bits', type=int, default=8, help='rice: resolution B 4..8')
    a.add_argument('--order', type=int, default=1, help='rice: predictor 0/1/2')
    a.add_argument('--mid', type=int, default=128, help='rice: middle (subtracted), 0 — no subtraction')
    a.add_argument('--keep-rice', action='store_true', help='rice: save compressed blocks to NAME.rice')
    a.add_argument('--rate', type=int, default=0, help='rate_kBps (0 — unlimited)')
    a.add_argument('--id', type=int, default=1)
    a.add_argument('--esp-sec', type=int, default=None)
    a.add_argument('--no-cal', action='store_true')
    a.add_argument('-q', '--quiet', action='store_true')
    a.add_argument('--py-rx', action='store_true', help='Wi-Fi: old reception in Python (fallback; default — in C)')
    a = a.parse_args()
    source, buf = P2.SRC_PATTERN, None
    if a.buffer:
        source = P2.SRC_BUFFER
        ad, ln = a.buffer.split(':')
        buf = (int(ad, 0), parse_size(ln) if not ln.startswith('0x') else int(ln, 16))
    syn = None
    if a.synth:
        source = P2.SRC_SYNTH
        syn = tuple(int(v) for v in a.synth.split(':'))
    if not a.duration and not a.bytes and not a.buffer and not a.samples:
        a.duration = 10
    host = ESP_HOST
    if a.port.startswith('wifi:'):
        host = a.port[5:]
    elif a.port.startswith('tcp:'):
        host = a.port.split(':')[1]
    esp = None if a.esp == 'none' else (a.esp or host)
    out = os.path.expanduser(a.out or time.strftime('dpos2_%Y%m%d_%H%M%S'))
    if os.path.dirname(out):
        os.makedirs(os.path.dirname(out), exist_ok=True)
    if a.port == 'usb2':                     # bare app over USB: reception in C (usbrec / dps2usb.c), Python only controls
        from dpos2 import usbrec
        cod = {'raw': 0, 'rice': 1}[a.codec]
        cb = (1 | a.order << 2 | a.bits << 4) if cod else 0
        if source == P2.SRC_BUFFER:
            arg0, arg1 = buf
        elif source == P2.SRC_SYNTH:
            arg0, arg1 = a.samples, P2.synth_arg(*(syn or (100, 3, 100)))
        else:
            arg0, arg1 = a.bytes, 0
        with Dpos('usb2', timeout=3.0) as dev:
            res = usbrec.record(dev, usbrec.open_payload(a.id, source, cb, arg0, arg1, a.mid if cod else None, a.rate),
                                a.duration, out)
        print(json.dumps({k: res[k] for k in ('npy', 'samples', 'convert', 'gaps', 'wall_seconds')}, ensure_ascii=False))
        return 0
    from dpos2 import usbnative as U
    if not a.py_rx and U.available():        # Wi-Fi: reception in C (dps2udp.c), Python only controls and requests re-fetch
        with Dpos(a.port, timeout=2.0) as dev:
            res = record_native(dev, esp, out, a.duration, a.bytes, source, a.rate, buf, a.udp_port, a.id,
                                get_cal=not a.no_cal, quiet=a.quiet, esp_sec=a.esp_sec, pc_ip=a.pc_ip, synth=syn,
                                samples=a.samples, codec=P2.CODEC_RICE if a.codec == 'rice' else P2.CODEC_RAW,
                                rice_bits=a.bits, order=a.order, mid=a.mid, keep_rice=a.keep_rice)
        print(json.dumps(res, ensure_ascii=False), flush=True)
        return 0 if res['status'] == 'ok' else 3
    with Dpos(a.port, timeout=2.0) as dev:
        res = record(dev, esp, out, a.duration, a.bytes, source, a.rate, buf, a.udp_port, a.id,
                     get_cal=not a.no_cal, quiet=a.quiet, esp_sec=a.esp_sec, pc_ip=a.pc_ip, synth=syn, samples=a.samples,
                     codec=P2.CODEC_RICE if a.codec == 'rice' else P2.CODEC_RAW, rice_bits=a.bits, order=a.order,
                     mid=a.mid, rx_kw=dict(keep_rice=a.keep_rice))
    print(json.dumps(res, ensure_ascii=False), flush=True)
    return 0 if res['status'] == 'ok' else 3


if __name__ == '__main__':
    sys.exit(main())
