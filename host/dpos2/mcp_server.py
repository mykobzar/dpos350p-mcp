"""MCP server for the DPOS350P bare app (protocol v2) over Wi-Fi: status, screenshot, stream recording,
viewing a recording in pieces, uploading data into the capture buffer.

    DPOS2_PORT=wifi | wifi:IP | tcp:127.0.0.1:5350     (control, dposlib.transport)
    DPOS2_ESP=IP[:PORT]       ESP HTTP (default: host from DPOS2_PORT; 'none' — do not configure the ESP)
    DPOS2_UDP_PORT=5003       stream reception port on the PC
    DPOS2_PC_IP=…             PC IP for the ESP (default: the one through which the ESP is visible)
    DPOS2_DATA_DIR=~/dpos-data/dpos350p/dpos2   recordings and screenshots (subdirectory by date)
    python -m dpos2.mcp_server

The PC keeps nothing about the device: everything needed for recomputation is in the .json next to the .npy.
"""
import datetime
import functools
import json
import os
import struct
import threading
import time
import traceback
import urllib.error
import urllib.request

import numpy as np
from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp_types import ToolAnnotations

from dposlib import proto as P
from dposlib.client import Dpos, DposError, LinkError
from . import proto2 as P2
from . import real_cli
from .stream_cli import ESP_HOST, esp_auth, record, record_native
from . import usbnative as _usbnative

INSTRUCTIONS = """FNIRSI DPOS350P with the bare app (own core, protocol v2) — control over Wi-Fi through the ESP module.
The bare app is not an oscilloscope: there are no channels, timebase or trigger. It provides the v2 data stream (test counter pattern,
synthetic sine synth, capture buffer contents buffer) with Rice compression on the device, a screenshot and uploading
data into the capture buffer. Order: dpos2_status → (dpos2_upload_buffer) → dpos2_record → dpos2_view in pieces.
Samples are codes without calibration (the sample rate in the description is 0 for now): do not call them volts or seconds.
Large arrays are not passed in replies: the recording is in a file, view it with dpos2_view. Relay the caveats from the replies."""

RO = ToolAnnotations(readOnlyHint=True, destructiveHint=False, idempotentHint=True, openWorldHint=False)
ACT = ToolAnnotations(readOnlyHint=False, destructiveHint=False, idempotentHint=False, openWorldHint=False)

SOURCES = {'pattern': P2.SRC_PATTERN, 'buffer': P2.SRC_BUFFER, 'synth': P2.SRC_SYNTH}
CAP_BUF_LO, CAP_BUF_HI = real_cli.CAP_BUF_LO, real_cli.CAP_BUF_HI
MAX_SECONDS = 600
MAX_POINTS = 2000

mcp = MCPServer('dpos2', instructions=INSTRUCTIONS)
_dev = None
_lock = threading.RLock()
_last_upload = None          # in process memory only: what was uploaded in this session (not written to disk)


def tool(**kw):
    """mcp.tool, but unexpected errors as text (type, message, location), link errors with a hint."""
    register = mcp.tool(**kw)

    def deco(fn):
        @functools.wraps(fn)
        def wrapper(*a, **k):
            try:
                with _lock:
                    return fn(*a, **k)
            except ToolError:
                raise
            except DposError as e:
                raise ToolError('the device returned an error: %s' % e) from None
            except (LinkError, ConnectionError, OSError) as e:
                _drop()
                raise ToolError('no link to the device: %s (is the bare app running? ESP Wi-Fi? DPOS2_PORT=%s)'
                                % (e, port())) from None
            except Exception as e:
                where = traceback.extract_tb(e.__traceback__)[-1]
                raise ToolError('%s: %s (%s:%d)' % (type(e).__name__, e, os.path.basename(where.filename),
                                                    where.lineno)) from e
        return register(wrapper)
    return deco


# ---------------- environment ----------------
def port():
    return os.environ.get('DPOS2_PORT', 'wifi')


def esp_host():
    e = os.environ.get('DPOS2_ESP')
    if e:
        return None if e == 'none' else e
    p = port()
    if p.startswith('wifi:'):
        return p[5:]
    if p.startswith('tcp:'):
        return None                                   # simulator/fake: the ESP is set explicitly via DPOS2_ESP
    return ESP_HOST


def data_dir(sub=''):
    d = os.path.join(os.path.expanduser(os.environ.get('DPOS2_DATA_DIR', '~/dpos-data/dpos350p/dpos2')),
                     datetime.date.today().strftime('%Y%m%d'), sub)
    os.makedirs(d, exist_ok=True)
    return d


def dev():
    global _dev
    if _dev is None:
        d = Dpos(port(), timeout=3.0)
        try:
            d.get_info()
        except Exception:
            d.close()
            raise
        _dev = d
    return _dev


def _drop():
    global _dev
    if _dev is not None:
        try:
            _dev.close()
        except Exception:
            pass
    _dev = None


def esp_get(path, timeout=5):
    h = esp_host()
    if not h:
        return None
    hdr = {}
    a = esp_auth()
    if a:
        hdr['Authorization'] = a
    q = urllib.request.Request('http://%s%s' % (h, path), headers=hdr)
    try:
        return json.loads(urllib.request.urlopen(q, timeout=timeout).read().decode('utf-8', 'replace'))
    except urllib.error.HTTPError as e:
        raise RuntimeError('ESP %s: HTTP %d' % (path, e.code)) from None


# ---------------- tools ----------------
@tool(annotations=RO)
def dpos2_status() -> dict:
    """Status: the app on the device (GET_INFO: build, protocol, capabilities, screen), battery (GET_STATUS),
    link counters (GET_LINK_STATS, if the app supports it), the ESP module (version, RSSI, channel, PHY mode)."""
    d = dev()
    i = d.get_info()
    out = dict(app=dict(build=i.plugin_build.rstrip(b'\0').decode('ascii', 'replace'),
                        protocol='%d.%d' % (i.proto_major, i.proto_minor), caps=i.caps_names(), caps_hex=hex(i.caps),
                        fpga_csi=bool(i.caps >> 18 & 1), max_request=i.max_req_payload, max_response=i.max_resp_payload,
                        screen=dict(width=i.screen_w, height=i.screen_h, stride=i.screen_stride, format=i.screen_format,
                                    address=hex(i.snap_base))))
    caveats = []
    try:
        s = d.get_status()
        out['device'] = dict(battery_level=s.battery, uptime_s=round(s.frame * 0.02, 1))
        caveats.append('battery_level — level from the firmware table (lradc.c), not percent; uptime — from the frame counter (ms/20).')
    except DposError as e:
        out['device'] = dict(error=str(e))
    try:
        out['link_stats'] = d.link_stats()
    except DposError as e:
        out['link_stats'] = None
        caveats.append('the app does not support GET_LINK_STATS (%s).' % e)
    try:
        st = esp_get('/api/status')
        phy = esp_get('/api/wifi/phy')
        if st is not None:
            sta = st.get('sta', {})
            out['esp'] = dict(version=st.get('version'), uptime_s=st.get('uptime_s'), reset=st.get('reset'),
                              chip_temp_c=st.get('chip_temp_c'), connected=sta.get('connected'), rssi_dbm=sta.get('rssi'),
                              channel=sta.get('channel'), ghz=sta.get('ghz'), ax=sta.get('ax'),
                              phymode=(phy or {}).get('phymode'))
        else:
            out['esp'] = None
            caveats.append('ESP not polled (DPOS2_ESP not set for tcp:).')
    except Exception as e:
        out['esp'] = dict(error=str(e))
    out['caveats'] = caveats
    return out


@tool(annotations=RO)
def dpos2_screenshot() -> dict:
    """Device screenshot: reading the framebuffer (MEM_READ at the address and sizes from GET_INFO) → PNG file. → path."""
    from PIL import Image
    d = dev()
    i = d.info or d.get_info()
    if not i.snap_base or not i.screen_w or not i.screen_h:
        raise ToolError('the app did not report a framebuffer (GET_INFO.snap_base = 0)')
    if i.screen_format not in (0, 1):
        raise ToolError('frame format %d is not RGB565 — screenshot not supported' % i.screen_format)
    t0 = time.monotonic()
    raw = d.mem_read(i.snap_base, i.screen_stride * i.screen_h)
    a = np.frombuffer(raw, '<u2').reshape(i.screen_h, i.screen_stride // 2)[:, :i.screen_w].astype(np.uint32)
    rgb = np.stack([(a >> 11 & 31) * 255 // 31, (a >> 5 & 63) * 255 // 63, (a & 31) * 255 // 31], -1).astype(np.uint8)
    path = os.path.join(data_dir('screens'), time.strftime('screen_%H%M%S.png'))
    Image.fromarray(rgb, 'RGB').save(path)
    return dict(path=path, width=i.screen_w, height=i.screen_h, read_bytes=len(raw),
                seconds=round(time.monotonic() - t0, 2),
                caveats=['screenshot — framebuffer contents at the time of reading (reading takes ~a second, lines may come from different frames)'])


def _verify(npy, meta, source, synth, rice_bits, mid):
    """Check of the recording against what the source (pattern/synth) should have produced — in pieces, without holes."""
    a = np.load(npy, mmap_mode='r')
    base = meta.get('base_sample') or 0
    holes = [(g['index'], g['index'] + g['n_samples']) for g in meta.get('gaps', [])]
    bad = checked = 0
    step = 1 << 22
    for s in range(0, len(a), step):
        e = min(len(a), s + step)
        x = np.asarray(a[s:e])
        if source == 'pattern':
            ref = ((np.arange(s, e, dtype=np.uint64) + base) & 0xFFFFFFFF).astype(x.dtype)
        else:
            ref = real_cli.quant(P2.synth_samples(base + s, e - s, *synth).astype(np.uint8), rice_bits)
        ok = np.ones(e - s, bool)
        for h0, h1 in holes:
            if h1 > s and h0 < e:
                ok[max(h0, s) - s:min(h1, e) - s] = False
        bad += int(np.count_nonzero((x != ref) & ok))
        checked += int(ok.sum())
    return dict(checked_samples=checked, mismatched_samples=bad, match=bad == 0)


@tool(annotations=ACT)
def dpos2_record(seconds: float | None = None, samples: int | None = None, source: str = 'pattern',
                 codec: str = 'raw', bits: int = 8, order: int = 1, mid: int = 128,
                 synth_amp: int = 100, synth_noise: int = 3, synth_period: int = 100,
                 buffer_address: str | None = None, buffer_length: int | None = None,
                 rate_kBps: int = 0, name: str | None = None, verify: bool = True) -> dict:
    """v2 stream recording from the device into a file (.npy + .json): the ESP is configured over HTTP, UDP stream with re-fetch.
    source: pattern (u32 counter, link check), synth (sine+noise on the device: synth_amp/noise/period),
    buffer (bytes from the capture buffer: buffer_address, buffer_length — by default what dpos2_upload_buffer uploaded).
    seconds — duration (then STREAM_CLOSE) or samples — how many samples (the device ends the stream itself; buffer — always
    buffer_length). codec raw|rice (rice: synth/buffer only; bits = B 4…8 — quantization, order 0…2 — predictor,
    mid — middle). verify: check pattern/synth against the source formula. → summary, file paths (arrays are not in the reply)."""
    if source not in SOURCES:
        raise ToolError('source: %s' % ', '.join(SOURCES))
    if codec not in ('raw', 'rice'):
        raise ToolError('codec: raw or rice')
    if codec == 'rice' and source == 'pattern':
        raise ToolError('rice does not apply to pattern (u32 counter): the device will reply E_BAD_ARG. Use synth or buffer.')
    if codec == 'rice' and not 4 <= bits <= 8:
        raise ToolError('bits (B) for rice: 4…8')
    if order not in (0, 1, 2):
        raise ToolError('order: 0, 1 or 2')
    if seconds is not None and not 0 < seconds <= MAX_SECONDS:
        raise ToolError('seconds: 0…%d' % MAX_SECONDS)
    buf = None
    if source == 'buffer':
        addr = int(buffer_address, 0) if buffer_address else (_last_upload or {}).get('address_int', CAP_BUF_LO)
        ln = buffer_length or (_last_upload or {}).get('length')
        if not ln:
            raise ToolError('buffer_length not set and nothing uploaded in this session (dpos2_upload_buffer)')
        if addr < 0x40000000 or addr + ln > 0x44000000:
            raise ToolError('buffer: DRAM 0x40000000…0x44000000 only')
        buf = (addr, int(ln))
    elif seconds is None and not samples:
        seconds = 10.0
    out = os.path.join(data_dir(), name or time.strftime('rec_%H%M%S_') + source + ('_rice' if codec == 'rice' else ''))
    syn = (synth_amp, synth_noise, synth_period)
    kw = dict(codec=P2.CODEC_RICE, rice_bits=bits, order=order, mid=mid) if codec == 'rice' else {}
    rec = record_native if _usbnative.available() else record      # reception in C (dps2udp.c), otherwise in Python
    res = rec(dev(), esp_host(), out, duration=seconds or 0,
                 total_bytes=(samples or 0) * 4 if source == 'pattern' else 0,
                 source=SOURCES[source], rate_kBps=rate_kBps, buffer=buf,
                 udp_port=int(os.environ.get('DPOS2_UDP_PORT', '5003')), get_cal=True, quiet=True,
                 pc_ip=os.environ.get('DPOS2_PC_IP') or None, synth=syn,
                 samples=(samples or 0) if source == 'synth' else 0, **kw)
    meta = json.load(open(out + '.json'))
    caveats = ['samples are codes without calibration (sample rate in the description %s): not volts and not seconds' %
               ((meta.get('descriptions') or [{}])[0].get('desc', {}).get('sample_rate'))]
    if res['status'] != 'ok':
        caveats.append('there are unrecoverable blocks or the stream end was not received: holes are filled with zeros, the list is in the .json gaps')
    if source == 'pattern':
        caveats.append('pattern — a test counter for checking the link, not a signal')
    if codec == 'rice' and bits < 8:
        caveats.append('B = %d < 8: codes in the .npy are quantized (q = rounding of x / 2^(8−B)), this is a loss of precision' % bits)
    if verify and source in ('pattern', 'synth') and meta.get('n_samples'):
        res['verify'] = _verify(out + '.npy', meta, source, syn, bits if codec == 'rice' else 8, mid)
    elif verify and source == 'buffer' and _last_upload and buf == (_last_upload['address_int'], _last_upload['length']):
        x = np.load(_last_upload['slice_npy'], mmap_mode='r')
        got = np.load(out + '.npy', mmap_mode='r')
        q = real_cli.quant(np.asarray(x), bits if codec == 'rice' else 8)
        res['verify'] = dict(checked_samples=int(len(x)), match=bool(len(got) == len(x) and np.array_equal(got, q)))
    res['caveats'] = caveats
    res['description'] = (meta.get('descriptions') or [{}])[0].get('desc')
    return res


def _resolve(file):
    p = os.path.expanduser(file)
    if not os.path.isabs(p) and not os.path.exists(p):
        p = os.path.join(data_dir(), p)
    base = p[:-4] if p.endswith('.npy') else p[:-5] if p.endswith('.json') else p
    if not os.path.exists(base + '.npy'):
        raise ToolError('no file %s.npy' % base)
    return base


@tool(annotations=RO)
def dpos2_view(file: str, start: int | None = None, stop: int | None = None, t0: float | None = None,
               t1: float | None = None, points: int = 200) -> dict:
    """A piece of a recording: a sample range [start, stop) (or time t0…t1 in seconds, if the description has a
    sample rate) → min/max compression to points points, statistics, holes in the range. file — path to the .npy/.json or the name
    of a recording from today's data directory. View a long recording in parts, narrowing the range."""
    base = _resolve(file)
    a = np.load(base + '.npy', mmap_mode='r')
    meta = json.load(open(base + '.json')) if os.path.exists(base + '.json') else {}
    n = len(a)
    fs = 0
    for d in meta.get('descriptions') or []:
        fs = (d.get('desc') or {}).get('sample_rate') or fs
    caveats = []
    if t0 is not None or t1 is not None:
        if not fs:
            raise ToolError('the recording description has no sample rate (sample_rate = 0): give the range in samples start/stop')
        start = int(round((t0 or 0) * fs))
        stop = int(round(t1 * fs)) if t1 is not None else n
    start = max(0, start or 0)
    stop = n if stop is None else min(n, stop)
    if stop <= start:
        raise ToolError('empty range: the recording has %d samples' % n)
    points = max(1, min(points, MAX_POINTS))
    x = a[start:stop]
    k = stop - start
    step = max(1, -(-k // points))
    idx = np.arange(0, k, step)
    if k > 50_000_000:
        caveats.append('large range (%d samples): reading took time; narrow the range' % k)
    xv = np.asarray(x)
    mn = np.minimum.reduceat(xv, idx)
    mx = np.maximum.reduceat(xv, idx)
    holes = [g for g in meta.get('gaps', []) if g['index'] < stop and g['index'] + g['n_samples'] > start]
    if holes:
        caveats.append('holes in the range (zeros in place of lost blocks): %d' % len(holes))
    caveats.append('values are codes (%s), without calibration' % meta.get('dtype', a.dtype.str))
    if meta.get('codec') == P2.CODEC_RICE and (meta.get('bits') or 8) < 8:
        caveats.append('B = %d: codes are quantized' % meta['bits'])
    return dict(file=base + '.npy', n_samples=n, start=start, stop=stop, step=step, points=len(idx),
                sample_rate=fs or None, bits=meta.get('bits'),
                min=mn.tolist(), max=mx.tolist(),
                stats=dict(min=int(xv.min()), max=int(xv.max()), mean=round(float(xv.mean()), 4),
                           std=round(float(xv.std()), 4)),
                gaps=[dict(index=g['index'], n_samples=g['n_samples'], cause=g['cause']) for g in holes[:50]],
                caveats=caveats)


@tool(annotations=ACT)
def dpos2_upload_buffer(npz: str, size: int = 8 << 20, key: str | None = None, offset: int = 0) -> dict:
    """Upload real data into the device capture buffer (BUF_WRITE 0x0F57, only 0x40100000…0x41F00000) for a stream with
    source=buffer. npz — a recording (.npz of lane snapshots/streams, as in tools real_cli, or a u8 .npy), size — how many bytes to take,
    offset — offset in the buffer. Spot check by MEM_READ reading. → address and length for dpos2_record(source='buffer')."""
    global _last_upload
    p = os.path.expanduser(npz)
    if not os.path.exists(p):
        raise ToolError('no file %s' % p)
    if p.endswith('.npy'):
        x = np.asarray(np.load(p, mmap_mode='r')).reshape(-1)[:size]
        if x.dtype != np.uint8:
            raise ToolError('the .npy must be u8 (ADC codes), not %s' % x.dtype)
    else:
        x = real_cli.build_slice(p, size, key)
    if offset < 0 or offset + x.size > CAP_BUF_HI - CAP_BUF_LO:
        raise ToolError('does not fit in the capture buffer (%d MiB)' % ((CAP_BUF_HI - CAP_BUF_LO) >> 20))
    sl = os.path.join(data_dir('uploads'), time.strftime('slice_%H%M%S.npy'))
    np.save(sl, x)
    up = real_cli.upload(dev(), x, offset, quiet=True)
    if up['verify_bad']:
        raise ToolError('read-back check did not match at %d of %d spots — the data in the buffer is wrong' % (up['verify_bad'],
                                                                                         up['verify_spots']))
    addr = CAP_BUF_LO + offset
    _last_upload = dict(address_int=addr, length=int(x.size), slice_npy=sl)
    return dict(address=hex(addr), length=int(x.size), slice_npy=sl, source_file=p, upload=up,
                next='dpos2_record(source="buffer") — address and length will be filled in automatically (in this server session)',
                caveats=['the capture buffer is RAM: its contents are lost after the app restarts or the FPGA captures',
                         'spot check (%d chunks of 4 KB), full verification — after recording (verify in dpos2_record)'
                         % up['verify_spots']])


def main():
    mcp.run()


if __name__ == '__main__':
    main()
