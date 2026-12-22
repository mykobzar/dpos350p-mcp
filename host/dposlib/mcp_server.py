"""FNIRSI DPOS350P MCP server on top of the DPOS-PC v1 protocol.

    DPOS_PORT=auto | /dev/ttyACM0 | tcp:127.0.0.1:5350 (simulator)   python -m dposlib.mcp_server

Safety tiers (as in the reference, 03 §3.1): 0 read, 1 acquisition/timebase/trigger, 2 input path (relays),
3 generator output (no token; tell the user about the probe), 4 debugging (DPOS_MCP_ENABLE_RAW=1). Tier ≥ 1 is written to the audit log.
"""
import datetime
import errno
import hashlib
import zlib
import json
import os
import re
import threading
import time

import numpy as np
import functools
import traceback

from mcp.server.mcpserver import Image, MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp_types import ToolAnnotations

from . import analysis, awg
from . import proto as P
from . import lanes, scope8
from .client import Dpos, DposError, LinkError

INSTRUCTIONS = """FNIRSI DPOS350P — a 2-channel 350 MHz oscilloscope (8-bit ADC) with a generator, controlled through the plugin over USB or Wi-Fi (ESP module).
The screen is shared with a person: before measuring always read dpos_status/dpos_get_config, do not rely on earlier settings;
settings_seq grows when someone (including the person at the screen) changes the settings. Signal — at 60–80 % of the screen (V/div ≈ Vpp/6), ≥10 samples
per period, ≥ 2 periods in the window (window = 10 timebase divisions). Probe: volts are correct only if the channel setting (1X/10X/100X)
matches the divider on the probe — ask or check. Single trigger mode: after a capture the device goes to STOP by itself, the Run button
gives one more capture. Tools the plugin on the device cannot do yet say so directly (dpos_info → caps).
Do not call several snapshot-reading tools at the same time. Relay the caveats from the replies to the user.
The generator (output!) may be turned on without separate consent; the device enforces the level limits itself. If a check requires connecting, disconnecting or
moving a probe — tell the user what goes where, and wait. At the end of the work turn it off (enabled=false)."""

STATIC_CAVEATS = [
    '8-bit ADC: resolution ≈ 1/25 of a division; for small signals reduce V/div.',
    'Samples are screen u16 (Y pixel × 64); volts by the firmware formula (verified on the device with the generator square wave; 21 §9a). The probe factor is taken from the channel setting — check that it matches the probe.',
    'Time axis: t = 0 is the trigger point (level crossing on the selected edge, accuracy ±1 sample), t < 0 is before it; '
    'if the trigger is not found in the recording (Auto without an edge, ROLL) — t = 0 at the start of the window (meta.t_zero).',
]
TRIG_MODES = {'auto': 0, 'single': 1, 'normal': 2}
EDGES = {'rising': 0, 'falling': 1}           # 🟡 edge encoding
COUPLING = {'dc': 0, 'ac': 1}
BW = {'full': 0, '150m': 1, '20m': 2}
PROBES = {1: 0, 10: 1, 100: 2}
ACQ = {'run': P.ACQ_RUN, 'stop': P.ACQ_STOP, 'single': P.ACQ_SINGLE, 'autoset': P.ACQ_AUTOSET}
# waveform names — table char[15][30] @0x40094ef0 (13 §4 ✅)
GEN_WAVES = ['sin', 'square', 'triangular', 'sawtooth1', 'sawtooth2', 'step', 'half', 'full', 'exponent', 'ringing',
             'sqrt', 'multi audio', 'sinc', 'dc', 'capture']

RO = ToolAnnotations(readOnlyHint=True, destructiveHint=False, idempotentHint=True, openWorldHint=False)
ACT = ToolAnnotations(readOnlyHint=False, destructiveHint=False, idempotentHint=True, openWorldHint=False)
OUT = ToolAnnotations(readOnlyHint=False, destructiveHint=True, idempotentHint=False, openWorldHint=True)

mcp = MCPServer('dpos350p', instructions=INSTRUCTIONS)
_tool = mcp.tool


def _tool_with_errors(*a, **kw):
    """Like mcp.tool, but any unexpected error is returned to the agent as text (type, message, location) rather than hidden."""
    register = _tool(*a, **kw)

    def deco(fn):
        @functools.wraps(fn)
        def wrapper(*args, **kwargs):
            try:
                return fn(*args, **kwargs)
            except ToolError:
                raise
            except Exception as e:
                where = traceback.extract_tb(e.__traceback__)[-1]
                raise ToolError('%s: %s (%s:%d)' % (type(e).__name__, e, os.path.basename(where.filename), where.lineno)) from e
        return register(wrapper)
    return deco


mcp.tool = _tool_with_errors
_dev = None
_lock = threading.Lock()


def _open(wait_s=8.0):
    """A new connection verified with GET_INFO. If the device is not on USB or drops out at the moment of opening (power-up,
    reboot, menu → app transition) — wait up to wait_s and try again; a half-open connection is closed."""
    deadline = time.monotonic() + wait_s
    while True:
        d = None
        try:
            d = Dpos(os.environ.get('DPOS_PORT', 'auto'))
            d.get_info()
            return d
        except (LinkError, ConnectionError, OSError) as e:
            if d is not None:
                try:
                    d.close()
                except Exception:
                    pass
            busy = 'Resource busy' in str(e)                 # another process holds the interface — waiting is pointless
            if busy or time.monotonic() >= deadline:
                raise
            time.sleep(0.5)


def dev():
    global _dev
    with _lock:
        if _dev is None:
            _dev = _open()                               # _dev holds only a verified connection
        return _dev


def audit(tool, args, result):
    path = os.path.expanduser(os.environ.get('DPOS_AUDIT_LOG', '~/dpos-data/dpos350p/audit.jsonl'))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'a') as f:
        f.write(json.dumps(dict(ts=datetime.datetime.now().isoformat(), tool=tool, args=args, result=result),
                           ensure_ascii=False, default=str) + '\n')


def _gone(e):
    """The device dropped off USB (reboot, exit from "USB connect"): the request did not go out, it can be repeated on a new connection."""
    if isinstance(e, ConnectionError):                   # Wi-Fi: ESP module restart or a new client displaced us
        return True
    return isinstance(e, OSError) and (getattr(e, 'errno', None) == errno.ENODEV or 'No such device' in str(e))


def _reconnect(old, wait_s=5.0):
    """Close the old connection and open a new one, waiting until the device reappears on USB."""
    global _dev
    with _lock:
        if _dev is old:
            _dev = None
    try:
        old.close()
    except Exception:
        pass
    deadline = time.monotonic() + wait_s
    while True:
        try:
            return dev()
        except (LinkError, ConnectionError, OSError):
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.5)


def call(fn, *a, **kw):
    """Device errors as readable text with a hint (the agent will relay it). If the device dropped off USB (after a reboot
    the server still has the old connection), reconnect and retry once — only in this case: the request did not get through."""
    try:
        try:
            return fn(*a, **kw)
        except (LinkError, ConnectionError, OSError) as e:
            owner = getattr(fn, '__self__', None)
            if not (_gone(e) and isinstance(owner, Dpos)):
                raise
            return getattr(_reconnect(owner), fn.__name__)(*a, **kw)
    except DposError as e:
        name, owner = os.environ.get('DPOS_AUTOSTART'), getattr(fn, '__self__', None)
        if name and e.status == P.E_STATE and isinstance(owner, Dpos) and owner.has(P.CAP_LAUNCHER):
            fresh = _autostart(owner, name)              # device in the menu: without USB nobody can press the item
            if fresh is not owner:
                return getattr(fresh, fn.__name__)(*a, **kw)
        hint = {P.E_BUSY: 'device busy (menu/auto-install) — retry later or close the menu on the screen',
                P.E_UNSUPPORTED: 'this plugin version does not support the command',
                P.E_BAD_ARG: 'value out of the allowed range'}.get(e.status, '')
        raise ToolError('%s. %s' % (e, hint)) from None
    except (LinkError, ConnectionError, OSError) as e:
        global _dev
        old, _dev = _dev, None
        if old is not None:
            try:
                old.close()                          # release the USB interface, otherwise the next open gives "Resource busy"
            except Exception:
                pass
        raise ToolError('no connection to the device: %s (plugin loaded? DPOS_PORT=%s)'
                           % (e, os.environ.get('DPOS_PORT', 'auto'))) from None


def _autostart(d, name):
    """Device in the menu or in Standard: start an app by name (DPOS_AUTOSTART) and return a new connection."""
    _, items = call(d.app_list)
    pick = [i for i in items if i['name'].lower() == name.lower()]
    if not pick:
        return d
    call(d.app_start, pick[0]['index'])
    audit('autostart', dict(name=name), pick[0])
    _drop(d)
    time.sleep(1.0)
    return dev()


def need(cap, what):
    """A readable error if the plugin on the device cannot do this."""
    d = dev()
    if not d.has(cap):
        name = os.environ.get('DPOS_AUTOSTART')
        if name and d.has(P.CAP_LAUNCHER) and cap != P.CAP_LAUNCHER:
            d = _autostart(d, name)                      # without USB nobody can press the menu item
            if d.has(cap):
                return d
        if d.has(P.CAP_LAUNCHER) and cap != P.CAP_LAUNCHER:
            raise ToolError('device is in the launcher menu (or in Standard mode without MCP): %s is unavailable. '
                            'Start the app: dpos_apps, dpos_app_start("MCP (USB control)")' % what)
        raise ToolError('the plugin on the device (%s) cannot do this yet: %s. Capabilities: %s'
                        % (d.info.plugin_build.rstrip(b'\0').decode('ascii', 'replace'), what, ', '.join(d.info.caps_names())))
    return d


def parse_si(s, unit):
    """'100us', '0.5 V', '2m' → float."""
    if isinstance(s, (int, float)):
        return float(s)
    m = re.fullmatch(r'\s*([-+0-9.eE]+)\s*([pnuµmkMG]?)\s*%s?\s*' % unit, s)
    if not m:
        raise ValueError('cannot parse the value %r (example: "100us", "0.5V")' % s)
    mul = {'': 1, 'p': 1e-12, 'n': 1e-9, 'u': 1e-6, 'µ': 1e-6, 'm': 1e-3, 'k': 1e3, 'M': 1e6, 'G': 1e9}[m.group(2)]
    return float(m.group(1)) * mul


def channel_dict(c):
    probe = P.PROBE_MUL[c.probe]
    return dict(enabled=bool(c.enabled), volts_per_div=P.VDIV_UV[c.vdiv_idx] * 1e-6 * probe, vdiv_index=c.vdiv_idx,
                coupling=['DC', 'AC'][c.coupling], probe='%dX' % probe, bandwidth=['full', '150MHz', '20MHz'][c.bw],
                position_px=c.pos_px, fft=bool(c.fft))


def status_dict(s):
    return dict(frame=s.frame, settings_seq=s.settings_seq, capture_seq=s.capture_seq,
                run_state=['run', 'stop'][s.run_state], trigger_mode=['auto', 'single', 'normal'][s.trig_mode],
                busy=s.busy, battery_0_10=s.battery, viewing_saved_file=bool(s.viewing_file),
                channels_enabled=[n for i, n in enumerate(('CH1', 'CH2')) if s.ch_enabled >> i & 1],
                points_per_channel=s.n, sample_rate_hz=s.srate_mSa / 1000,
                seconds_per_div=P.tb_seconds(s.timebase_idx), timebase_index=s.timebase_idx)


# ---------------- tier 0 ----------------
@mcp.tool(annotations=RO)
def dpos_info() -> dict:
    """Device and plugin identity, protocol version, capabilities (caps), limits, static caveats."""
    d = dev()
    i = call(d.get_info)
    return dict(device='FNIRSI DPOS350P', link=d.tr.name, proto='%d.%d' % (i.proto_major, i.proto_minor),
                plugin_version='%d.%d.%d' % (i.plugin_version >> 24, i.plugin_version >> 16 & 255,
                                             i.plugin_version & 0xffff),
                plugin_build=i.plugin_build.rstrip(b'\0').decode('ascii', 'replace'),
                firmware='%08x' % i.fw_tag, caps=i.caps_names(), screen='%dx%d' % (i.screen_w, i.screen_h),
                caveats=STATIC_CAVEATS)


@mcp.tool(annotations=RO)
def dpos_status() -> dict:
    """Run/stop, trigger mode, settings_seq/capture_seq counters, sample rate, timebase, battery."""
    return status_dict(call(dev().get_status))


@mcp.tool(annotations=RO)
def dpos_get_config() -> dict:
    """Full configuration: both channels (V/div including the probe, coupling, bandwidth), timebase, trigger."""
    d = dev()
    out, missing = {}, []
    if d.has(P.CAP_CHANNEL):
        out.update(CH1=channel_dict(call(d.get_channel, 0)), CH2=channel_dict(call(d.get_channel, 1)))
    else:
        missing.append('channels')
    if d.has(P.CAP_TIMEBASE):
        tb = call(d.get_timebase)
        out['timebase'] = dict(seconds_per_div=P.tb_seconds(tb.idx), index=tb.idx, sample_rate_hz=tb.srate_mSa / 1000,
                               points_per_channel=tb.n)
    else:
        s = call(d.get_status)                              # timebase and rate are also in GET_STATUS
        out['timebase'] = dict(seconds_per_div=P.tb_seconds(s.timebase_idx), index=s.timebase_idx,
                               sample_rate_hz=s.srate_mSa / 1000, points_per_channel=s.n)
    if d.has(P.CAP_TRIGGER):
        tr = call(d.get_trigger)
        out['trigger'] = dict(mode=['auto', 'single', 'normal'][tr.mode], edge=['rising', 'falling'][tr.edge & 1],
                              source='CH%d' % (tr.source + 1), level_px=tr.level_px, hf_reject=tr.hf_reject)
    else:
        missing.append('trigger')
    if missing:
        out['not_supported_by_plugin_yet'] = missing
    return out


@mcp.tool(annotations=RO)
def dpos_screenshot() -> Image:
    """Device screenshot 1022×600 (PNG)."""
    return Image(data=call(dev().screenshot_png), format='png')


@mcp.tool(annotations=RO)
def dpos_fetch_waveform(channels: list[str] | None = None, inline_max_points: int = 2000, preview_points: int = 60) -> dict:
    """The current recording (without restarting): per-channel statistics in volts, frequency, clipping; arrays — in .npz
    (t, CHx_volts, CHx_codes); with ≤ inline_max_points — samples inline, otherwise a min/max preview of ≤ preview_points points."""
    d = dev()
    tr = call(d.trace)
    return trace_result(tr, channels, inline_max_points, preview_points, trig=call(d.trigger_info, tr.hdr.n))


def trigger_point(tr, trig):
    """Index of the trigger point in the recording: from the firmware (Dpos.trigger_info, ±1…3 samples), refined by the nearest crossing
    of the level on the required edge of the source within ±16 samples. → (index or None, firmware index)."""
    if trig is None:
        return None, None
    i0 = trig['index']
    src = ('CH1', 'CH2')[tr.hdr.trig_source] if tr.hdr.trig_source in (0, 1) else None
    if src not in tr.codes or not 0 <= i0 < tr.hdr.n:
        return None, i0
    c, lvl = tr.codes[src].astype(int), tr.hdr.trig_level_px * 64
    lo, hi = max(0, i0 - 16), min(len(c) - 1, i0 + 16)
    seg = c[lo:hi + 1]
    up = (seg[:-1] < lvl) & (seg[1:] >= lvl)
    hits = np.where(up if tr.hdr.trig_edge == 0 else (seg[:-1] >= lvl) & (seg[1:] < lvl))[0] + lo
    if not len(hits):
        return None, i0
    return int(hits[np.argmin(abs(hits - i0))]), i0


def trace_result(tr, channels=None, inline_max_points=2000, preview_points=60, trig=None):
    t = tr.t()
    t_index, t_fw = trigger_point(tr, trig)
    if t_index is not None and tr.fs:
        t = t - t_index / tr.fs                           # t = 0 — the trigger point
    names = [c for c in ('CH1', 'CH2') if c in tr.codes and (not channels or c in [x.upper() for x in channels])]
    out, arrays, caveats = {}, {'t': t}, list(STATIC_CAVEATS)
    for name in names:
        v = tr.volts(name)
        clip = int(tr.clipped(name).sum())
        s = analysis.stats(v, tr.fs)
        s.update(volts_per_div=tr.vdiv(0 if name == 'CH1' else 1), clipped_points=clip)
        if clip:
            caveats.append('%s: %d points at the screen edge — clipping is likely, increase V/div.' % (name, clip))
        if s['frequency_hz'] and tr.fs / s['frequency_hz'] < 10:
            caveats.append('%s: < 10 samples per period — reduce the timebase (aliasing is possible).' % name)
        if s['periods'] == 0:
            caveats.append('%s: no full period in the window — frequency not determined.' % name)
        if s['vpp'] < tr.vdiv(0 if name == 'CH1' else 1) * 0.2:
            s['frequency_hz'], s['periods'] = None, 0
            caveats.append('%s: peak-to-peak < 0.2 division (noise?) — frequency is not determined, reduce V/div.' % name)
        elif s['vpp'] < tr.vdiv(0 if name == 'CH1' else 1) * 0.5:
            caveats.append('%s: peak-to-peak < 0.5 division — low accuracy, reduce V/div.' % name)
        if len(v) <= inline_max_points:
            s['samples'] = [round(float(x), 6) for x in v]
        else:
            s['preview_t_min_max'] = analysis.preview(t, v, preview_points)
        out[name] = s
        arrays[name + '_volts'] = v
        arrays[name + '_codes'] = tr.codes[name]
    meta = dict(n=tr.hdr.n, sample_rate_hz=tr.fs, seconds_per_div=P.tb_seconds(tr.hdr.timebase_idx),
                run_state=['run', 'stop'][tr.hdr.run_state & 1], trigger_mode=tr.hdr.trig_mode,
                trigger_level_px=tr.hdr.trig_level_px, frame=tr.hdr.frame,
                channels={n: dict(volts_per_div=tr.vdiv(i), coupling=['DC', 'AC'][tr.chans[i].coupling],
                                  probe=P.PROBE_MUL[tr.chans[i].probe], position_px=tr.chans[i].pos_px)
                          for i, n in enumerate(('CH1', 'CH2')) if n in tr.codes})
    meta['t_zero'] = 'trigger' if t_index is not None else 'window_start'
    if trig is not None:
        i = t_index if t_index is not None else trig['index']
        meta.update(trigger_index=t_index, trigger_index_fw=t_fw,
                    window_start_s=round(-i / tr.fs, 12) if tr.fs else None,
                    trigger_offset_s=round((i - tr.hdr.n / 2) / tr.fs, 12) if tr.fs else None,
                    trigger_offset_setting_s=trig['offset_raw'] / 95 * 1e-12)   # the set value (0x405453d8 = ps × 95); actual — to a whole pixel
        src = ('CH1', 'CH2')[tr.hdr.trig_source & 1] if tr.hdr.trig_source in (0, 1) else None
        if src in tr.codes and 2 <= i < len(tr.codes[src]) - 2:
            c = tr.codes[src]
            meta['trigger_check'] = dict(source=src, level_code=tr.hdr.trig_level_px * 64,
                                         codes_around=[int(x) for x in c[i - 2:i + 3]])
        if not 0 <= i < tr.hdr.n:
            caveats.append('trigger point outside the window (index %d of %d) — horizontal offset; t = 0 — start of the window' % (i, tr.hdr.n))
        elif t_index is None:
            caveats.append('no level crossing near the computed point (Auto without an edge?) — t = 0 — start of the window')
        if not trig['allowed']:
            caveats.append('trigger off / not allowed — position from the last setting')
    if not names:
        caveats.append('no channels enabled')
    path = analysis.save_npz(arrays, meta)
    return dict(meta=meta, channels=out, file=path, caveats=caveats)


MEAS_FIELDS = [('vmax', 'V', 1e-6), ('vmin', 'V', 1e-6), ('vavg', 'V', 1e-6), ('vrms', 'V', 1e-6), ('vp', 'V', 1e-6),
               ('vpp', 'V', 1e-6), ('freq', 'Hz', 1e-3), ('period', 's', 1e-12), ('width_pos', 's', 1e-12),
               ('width_neg', 's', 1e-12), ('duty_pos', '%', 0.01), ('duty_neg', '%', 0.01)]


@mcp.tool(annotations=RO)
def dpos_clocks() -> dict:
    """Device CPU and bus frequencies from the clock unit registers (CCU V3s, read only): CPU, AXI, AHB1, APB1,
    PLL_CPU / DDR / PERIPH0. Requires the "MCP + decoder" app not older than 2026-10-26."""
    d = need(P.CAP_MEM_READ, 'memory read')
    try:
        r = d.clocks()
    except DposError as e:
        raise ToolError('the app on the device does not expose the CCU registers (a new MCP10 build is required): %s' % e) from None
    r['caveat'] = 'formulas from the Allwinner V3s manual (🟡); the firmware selects the frequency at startup, the device does not change it'
    return r


@mcp.tool(annotations=RO)
def dpos_device_measurements() -> dict:
    """The device's own auto-measurements (12 per channel, averaged, as on the display): Vmax, Vmin, Vavg, Vrms, Vp, Vpp, F, T,
    T+, T−, Du+, Du−. Plus which ones are selected in the Measure menu. For your own computations — dpos_fetch_waveform / dpos_measure."""
    d = need(P.CAP_MEM_READ, 'memory read (auto-measurements)')
    m = call(d.read_meas)
    out = {}
    for ch in ('CH1', 'CH2'):
        out[ch] = {name: v * k for (name, unit, k), v in zip(MEAS_FIELDS, m[ch])}
    names = [f[0] for f in MEAS_FIELDS]
    out['shown_on_screen'] = [('CH1 ' if x > 0 else 'CH2 ') + names[abs(x) - 1] for x in m.get('shown', []) if 1 <= abs(x) <= 12]
    out['units'] = {f[0]: f[1] for f in MEAS_FIELDS}
    out['caveats'] = ['The values are computed by the device (13 §4.1) and averaged ~5 times/s; for a disabled channel — the last old ones.',
                      'Right after a settings change (auto-set, V/div, timebase) the values are still old — wait ~0.5 s and read again.',
                      'The device volts take its probe setting into account, not the switch on the probe.',
                      'The device once showed 11.97 kHz on a 10 kHz sine (2026-10-25) — cross-check with dpos_measure.']
    return out


def _trace_for_analysis(file):
    if file:
        return file
    return trace_result(call(dev().trace))['file']


@mcp.tool(annotations=RO)
def dpos_measure(file: str | None = None, channels: list[str] | None = None) -> dict:
    """Measurements on the PC from a recording (by default a fresh recording from the device; or a .npz file from dpos_fetch_waveform):
    top/base levels, 10–90 % rise/fall, duty cycle, overshoots, frequency; with two channels — delay and phase of CH2 relative to CH1."""
    path = _trace_for_analysis(file)
    t, ch, meta = analysis.load_trace(path)
    fs = meta['sample_rate_hz']
    names = [c for c in ch if not channels or c in [x.upper() for x in channels]]
    out = {c: analysis.measure(t, ch[c], fs) for c in names}
    if 'CH1' in out and 'CH2' in out:
        f0 = out['CH1']['frequency_hz'] or out['CH2']['frequency_hz']
        d, deg = analysis.delay(ch['CH1'], ch['CH2'], fs, f0)
        out['CH2_vs_CH1'] = dict(delay_s=d, phase_deg=deg, at_hz=f0, sign='+ — CH2 lags')
    caveats = list(STATIC_CAVEATS)
    for c in names:
        r = out[c]
        if r['rise_time_s'] is not None and r['rise_time_s'] * fs < 4:
            caveats.append('%s: edge < 4 samples — rise time is limited by the sample rate; reduce the timebase.' % c)
        if r['rising_edges'] == 0:
            caveats.append('%s: no full 10–90 %% edge in the window.' % c)
    return dict(file=path, sample_rate_hz=fs, channels=out, caveats=caveats)


@mcp.tool(annotations=RO)
def dpos_fft(file: str | None = None, channel: str = 'CH1', max_peaks: int = 10) -> dict:
    """Spectrum on the PC (Hann window) from a recording: fundamental frequency and level, harmonics 2…10 (dBc), THD, noise floor, SNR, SINAD,
    peaks. By default — a fresh recording. Arrays (f, amplitude, dBV) — in .npz."""
    path = _trace_for_analysis(file)
    t, ch, meta = analysis.load_trace(path)
    c = channel.upper()
    if c not in ch:
        raise ToolError('%s is not in the recording (available: %s)' % (c, ', '.join(ch) or 'nothing'))
    r = analysis.fft(ch[c], meta['sample_rate_hz'], max_peaks)
    arrays = dict(f=r.pop('f'), amplitude_v=r.pop('amp'), dbv=r.pop('dbv'))
    r['file'] = analysis.save_npz(arrays, dict(source=path, channel=c), name='fft')
    r['source'] = path
    r['caveats'] = ['dBV — rms value of a sine in the bin; amplitudes are peak.',
                    '8-bit ADC: dynamic range ~48 dB, harmonics below −45…−50 dBc are not distinguishable.',
                    'Frequencies above half the sample rate fold back (aliasing) — check the timebase.']
    return r


@mcp.tool(annotations=RO)
def dpos_report(file: str | None = None, title: str = 'DPOS350P') -> dict:
    """Report for a recording: PNG (waveforms + CH1 spectrum) and HTML with measurement tables. By default — a fresh recording."""
    path = _trace_for_analysis(file)
    rep = analysis.report(path, title)
    return rep


@mcp.tool(annotations=RO)
def dpos_spectrum(max_peaks: int = 10) -> dict:
    """Result of the device's built-in spectrum analyzer (Function → Spectrum analyzer mode): peaks in dBmV, settings
    (start/stop, reference level), spectrum array in .npz. CH1 only — that is how the device works."""
    d = need(P.CAP_MEM_READ, 'memory read (spectrum)')
    mode = call(d.mode)
    if mode != 'spectrum':
        raise ToolError('the device is not in spectrum analyzer mode (now: %s). To enable: Function → Spectrum analyzer '
                        '(dpos_ui_tap) or compute the spectrum of a recording on the PC: dpos_fft.' % mode)
    sp = call(d.spectrum)
    r = analysis.spectrum_device(sp, max_peaks)
    r['file'] = analysis.save_npz(dict(f=r.pop('f'), dbmv=r.pop('dbmv'), mag=sp['mag']),
                                  {k: v for k, v in sp.items() if k != 'mag'}, name='spectrum')
    return r


@mcp.tool(annotations=RO)
def dpos_fra(max_points: int = 60) -> dict:
    """Result of the built-in frequency response analyzer (Function → Frequency response analyzer): gain CH2/CH1 (dB) and phase versus
    frequency (log step), maximum, −3 dB bandwidth; arrays — in .npz. The sweep is started with the device buttons (dpos_ui_tap)."""
    d = need(P.CAP_MEM_READ, 'memory read (frequency response)')
    mode = call(d.mode)
    if mode != 'fra':
        raise ToolError('the device is not in frequency response mode (now: %s). To enable: Function → Frequency response analyzer (dpos_ui_tap).' % mode)
    fr = call(d.fra)
    r = analysis.fra_summary(fr, max_points)
    r['file'] = analysis.save_npz(dict(freq_hz=fr['freq_hz'], gain=fr['gain'], gain_db=fr['gain_db'],
                                       phase_deg=fr['phase_deg']),
                                  {k: v for k, v in fr.items() if not isinstance(v, np.ndarray)}, name='fra')
    return r


@mcp.tool(annotations=RO)
def dpos_save_state_file() -> dict:
    """Full device state in its .wav format (settings, thumbnail, samples) — saved on the host."""
    data = call(need(P.CAP_SNAP_WAVE, 'full state snapshot (.wav)').wave_file)
    path = analysis.data_path('state', '.wav')
    open(path, 'wb').write(data)
    return dict(file=path, size=len(data), parser='tools/dpos_wav.py')


# ---------------- files on the device disk and the launcher (23 L8) ----------------
def _drop(d):
    """Close the connection (release the USB interface) and forget it: the next call will open a new one."""
    global _dev
    with _lock:
        if _dev is d:
            _dev = None
    try:
        d.close()
    except Exception:
        pass

ROLLBACK_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'patch', 'build',
                            'rollback')


@mcp.tool(annotations=RO)
def dpos_files(path: str = '/') -> dict:
    """Contents of a folder on the device USB disk (without "USB connect"): names, sizes, folders."""
    d = need(P.CAP_DISK, 'files on disk')
    return dict(path=path, entries=call(d.file_list, path))


def remote_write_ok(path):
    """Mirror of write_ok from patch/plugin/files.c: we write to the device disk only in /apps, /fpga, /cal
    (48). No ':', '\\', '.'/'..' components, '.iso', control bytes, trailing '.'/space."""
    if not isinstance(path, str) or len(path) < 2 or path[0] != '/' or path[-1] in '. ':
        return False
    if any(ord(c) < 0x20 or c in ':\\' for c in path) or '.iso' in path.lower():
        return False
    if any(c in ('.', '..') for c in path.split('/')):
        return False
    low = path.lower()
    return any(low.startswith(d) and len(low) > len(d) for d in ('/apps/', '/fpga/', '/cal/'))


def require_remote_write(path):
    if not remote_write_ok(path):
        raise ToolError('writing to the device disk only in /apps, /fpga, /cal; path %r is not allowed'
                        % (path,))


@mcp.tool(annotations=ACT)
def dpos_file_install(local_path: str, remote_path: str) -> dict:
    """Upload a file from the PC to the device disk: the old file (if any) — copied to patch/build/rollback/; written to a temporary
    "…new", CRC verified, then replaced. The plugin allows writing only in /apps, /fpga, /cal (not /DPOSMCP.BIN, not /decoders); in /apps/*.BIN — only a valid app."""
    require_remote_write(remote_path)
    d = need(P.CAP_DISK, 'files on disk')
    data = open(os.path.expanduser(local_path), 'rb').read()
    folder, name = remote_path.rsplit('/', 1)
    names = {e['name'].lower(): e for e in call(d.file_list, folder or '/')}
    backup = None
    if name.lower() in names:
        old = call(d.file_read, remote_path)
        os.makedirs(ROLLBACK_DIR, exist_ok=True)
        backup = os.path.join(ROLLBACK_DIR, '%s-%s' % (datetime.datetime.now().strftime('%Y%m%d-%H%M%S'), name))
        open(backup, 'wb').write(old)
    tmp = remote_path + '.new'
    call(d.file_write, tmp, data)
    call(d.file_rename, tmp, remote_path)
    size, crc = call(d.file_crc, remote_path)
    audit('dpos_file_install', dict(local_path=local_path, remote_path=remote_path), dict(size=size, backup=backup))
    return dict(remote_path=remote_path, size=size, crc32='%08x' % crc,
                sha256=hashlib.sha256(data).hexdigest(), rollback_copy=backup)


@mcp.tool(annotations=RO)
def dpos_file_read(remote_path: str, local_path: str | None = None) -> dict:
    """Download a file from the device disk to the PC (by default — into the data folder)."""
    d = need(P.CAP_DISK, 'files on disk')
    data = call(d.file_read, remote_path)
    out = os.path.expanduser(local_path) if local_path else analysis.data_path('dev_' + remote_path.rsplit('/', 1)[1], '')
    open(out, 'wb').write(data)
    return dict(remote_path=remote_path, local_path=out, size=len(data), sha256=hashlib.sha256(data).hexdigest())


@mcp.tool(annotations=ACT)
def dpos_file_delete(remote_path: str) -> dict:
    """Delete a file from the device disk (a copy goes to patch/build/rollback/)."""
    require_remote_write(remote_path)
    d = need(P.CAP_DISK, 'files on disk')
    old = call(d.file_read, remote_path)
    os.makedirs(ROLLBACK_DIR, exist_ok=True)
    backup = os.path.join(ROLLBACK_DIR, '%s-%s' % (datetime.datetime.now().strftime('%Y%m%d-%H%M%S'),
                                                    remote_path.rsplit('/', 1)[1]))
    open(backup, 'wb').write(old)
    call(d.file_delete, remote_path)
    audit('dpos_file_delete', dict(remote_path=remote_path), dict(backup=backup))
    return dict(deleted=remote_path, rollback_copy=backup)


@mcp.tool(annotations=RO)
def dpos_apps() -> dict:
    """Launcher menu: items (Standard and apps from /apps) and state (menu / standard / app)."""
    d = need(P.CAP_LAUNCHER, 'launcher menu (the device is now in an app — dpos_reboot returns to the menu)')
    state, items = call(d.app_list)
    return dict(state=state, items=items)


@mcp.tool(annotations=ACT)
def dpos_app_start(name: str) -> dict:
    """Start a launcher menu item by name (or number; 0 / "Standard" — the normal device mode)."""
    d = need(P.CAP_LAUNCHER, 'launcher menu (the device is now in an app — dpos_reboot returns to the menu)')
    _, items = call(d.app_list)
    pick = [i for i in items if i['name'].lower() == name.lower() or str(i['index']) == name]
    if not pick:
        raise ToolError('no item %r; available: %s' % (name, ', '.join(i['name'] for i in items)))
    call(d.app_start, pick[0]['index'])
    audit('dpos_app_start', dict(name=name), pick[0])
    _drop(d)                                             # from here on the app answers: a new connection
    time.sleep(1.0)                                      # the app starts in the next device frame
    return dict(started=pick[0], info=dpos_info())


def _lane_cal(vdiv_idx, fs):
    """Lane correction (tools/lane_cal.py) only for exactly these V/div and sample rate: a foreign one makes the recording worse."""
    path = os.path.expanduser('~/dpos-data/dpos350p/lane_cal/v%d_f%d.npz' % (vdiv_idx, round(fs / 1e6)))
    if not os.path.exists(path):
        return None
    z = np.load(path)
    return z['off_div'], z['gain']


@mcp.tool(annotations=ACT)
def dpos_burst(shots: int = 32, every: int = 1, hires: int = 1) -> dict:
    """Fast capture: a batch of recordings back to back without device processing and drawing, 2–10 times more captures per second
    (20 µs/div: 360/s versus 39/s). The screen and the link are frozen for the batch. shots ≤ 64; every > 1 — a long series, every
    every-th capture goes to memory. Not for ROLL (≥ 50 ms/div). Each recording uses the device timebase and trigger, in volts
    from the raw lanes by the device calibration; the device filters are not applied. If there is a lane correction for these V/div and sample
    rate (tools/lane_cal.py, 8 lanes only), it is applied: channels.*.lane_cal. Arrays and averaging — in .npz.
    hires > 1 — mean over that many neighbouring samples (a multiple of the lane count): more bits, lower sample rate and bandwidth,
    suitable only for signals slower than channels.*.hires.bandwidth_hz; the result is in .npz (CHn_hi, CHn_avg_hi)."""
    d = need(P.CAP_ACQ, 'fast capture')
    s = call(d.get_status)
    if s.timebase_idx >= 33:
        raise ToolError('fast capture does not work in ROLL (timebase ≥ 50 ms/div)')
    if not 1 <= shots <= 64 * every:
        raise ToolError('shots ≤ 64 × every')
    if not 1 <= hires <= 4096:
        raise ToolError('hires 1…4096')
    cfg = [call(d.get_channel, 0), call(d.get_channel, 1)]
    trig = call(d.get_trigger)
    tb = lanes.read_tables(d)
    raw, st, info = call(d.burst, shots, every)
    on = [c for c in (0, 1) if cfg[c].enabled]
    both = len(on) == 2
    out, result = {}, dict(info, sample_rate_hz=s.srate_mSa / 1000.0, channels={})
    for c in on:
        vd = P.VDIV_UV[cfg[c].vdiv_idx] * 1e-6
        n = s.n
        tr = [lanes.to_volts(lanes.merge4(x, tb, c, cfg[c].vdiv_idx, n) if both else lanes.merge8(x, tb, cfg[c].vdiv_idx, n),
                             cfg[c].pos_px, vd) for x in raw]
        name = 'CH%d' % (c + 1)
        result['channels'][name] = dict(volts_per_div=vd, probe=P.PROBE_MUL[cfg[c].probe], points=len(tr[0]) if tr else 0)
        if not tr:
            continue
        tr = np.array(tr)
        cal = None if both else _lane_cal(cfg[c].vdiv_idx, s.srate_mSa / 1000.0)
        if cal:
            tr = np.array([lanes.apply_cal(v, cal[0] * vd, cal[1]) for v in tr])
        result['channels'][name]['lane_cal'] = bool(cal)
        tr = tr * P.PROBE_MUL[cfg[c].probe]
        lvl = (trig.level_px - cfg[c].pos_px) / lanes.PX_PER_DIV * vd * P.PROBE_MUL[cfg[c].probe]
        if trig.source == c:
            al, shifts = lanes.align_to_trigger(tr, lvl, rising=trig.edge == 0)
        else:
            al, shifts = tr, [0] * len(tr)
        avg = al.mean(axis=0)
        out[name] = tr
        out[name + '_avg'] = avg
        out[name + '_shifts'] = np.array(shifts)
        result['channels'][name].update(vpp_avg=float(np.ptp(avg)), rms_one=float(np.median((al - avg).std(axis=1))),
                                        rms_avg=float((al - avg).std(axis=1).mean() / max(len(al), 1) ** 0.5))
        if hires > 1:
            k = 4 if both else 8
            nb = max(hires + (-hires) % k, k)
            hi = lanes.boxcar(al, nb)
            fs = s.srate_mSa / 1000.0 / nb
            rms = float(np.median((hi - hi.mean(axis=0)).std(axis=1)))
            one = result['channels'][name]['rms_one']
            out[name + '_hi'] = hi
            out[name + '_avg_hi'] = hi.mean(axis=0)
            result['channels'][name]['hires'] = dict(n=nb, sample_rate_hz=fs, bandwidth_hz=0.443 * fs, points=hi.shape[1],
                                                     rms=rms, extra_bits=float(np.log2(one / rms)) if rms else None)
    path = analysis.data_path('burst', '.npz')
    np.savez_compressed(path, stamps=st, **out)
    result['file'] = path
    result['caveats'] = ['Raw lanes: the device filters and smoothing are not applied.',
                         'The screen and the link were frozen for the batch.']
    if hires > 1:
        result['caveats'].append('hires: noise is measured as the spread between recordings; a constant error and the input bandwidth are not improved by it, '
                                 'a signal faster than the hires bandwidth is lost.')
    audit('dpos_burst', dict(shots=shots, every=every), {k: info[k] for k in ('done', 'timeouts', 'triggered')})
    return result


@mcp.tool(annotations=ACT)
def dpos_scope8_burst(shots: int = 8) -> dict:
    """Fast capture on our own scope8 FPGA design: 950 MS/s recordings in ADC codes (zero = 128) with the correction table and lane alignment.
    Requires a calibration of this design: tools/scope_cal.py and tools/scope_lut.py. Does not work on the stock design: use dpos_burst there."""
    import sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools'))
    import fpga_pins as F
    d = need(P.CAP_ACQ, 'fast capture')
    if not 1 <= shots <= 64:
        raise ToolError('shots 1…64')
    user = F.jtag(0x13, 32).hex()
    cal, lut = scope8.load(user)
    if cal is None:
        raise ToolError('no calibration for design %s: run tools/scope_cal.py' % user)
    raw, st, info = call(d.burst, shots, 1)
    tr = scope8.merge(raw, cal, lut)
    path = analysis.data_path('scope8', '.npz')
    np.savez_compressed(path, stamps=st, codes=tr.astype(np.float32))
    q = cal['quality']
    result = dict(info, file=path, usercode=user, sample_rate_hz=950e6, shots=len(tr), points=tr.shape[1], lut=lut is not None,
                  min_code=float(tr.min()), max_code=float(tr.max()), cal_enob=q['enob'], cal_sfdr_db=q['sfdr'],
                  caveats=['ADC codes, not volts: conversion to volts for scope8 is not done yet.', 'The design configuration lives until the device is powered off.'])
    audit('dpos_scope8_burst', dict(shots=shots), {k: info[k] for k in ('done', 'timeouts', 'triggered')})
    return result


@mcp.tool(annotations=ACT)
def dpos_reboot() -> dict:
    """Reboot the device (the launcher menu returns; after ~5 s the device is on USB again)."""
    d = need(P.CAP_DISK, 'reboot')
    call(d.reboot)
    audit('dpos_reboot', {}, 'ok')
    _drop(d)
    return dict(rebooting=True, hint='the launcher menu will appear in a few seconds; then dpos_apps')


# ---------------- protocol analyzer on the device (28 UI5) ----------------
@mcp.tool(annotations=RO)
def dpos_decode_protocols() -> dict:
    """Analyzer protocols on the device: name, whether ready, which channels (1 = CH1, 2 = CH2, 3 = both)."""
    d = need(P.CAP_DISK, 'protocol analyzer (requires mcp10)')
    return dict(protocols=call(d.decode_protocols))


@mcp.tool(annotations=ACT)
def dpos_decode_setup(protocol: str | None = None, view: bool | None = True, tab: str | None = None) -> dict:
    """Analyzer on the device screen: protocol — name (e.g. "UART CH1", "I2C SCL1 SDA2", "Pulses CH1"; see
    dpos_decode_protocols), view — show the analyzer view (False — the normal oscilloscope), tab — table/values/terminal/stats.
    The screen is shared with a person: they may switch the same thing by touch (state_seq grows)."""
    d = need(P.CAP_DISK, 'protocol analyzer (requires mcp10)')
    idx = None
    if protocol is not None:
        protos = call(d.decode_protocols)
        pick = [p for p in protos if p['name'].lower() == protocol.lower()] or \
               [p for p in protos if p['name'].lower().startswith(protocol.lower())]
        if not pick:
            raise ToolError('no protocol %r; available: %s' % (protocol, ', '.join(p['name'] for p in protos if p['ready'])))
        if not pick[0]['ready']:
            raise ToolError('%s is not ready yet' % pick[0]['name'])
        idx = pick[0]['index']
    r = call(d.decode_set, idx, tab, view)
    audit('dpos_decode_setup', dict(protocol=protocol, view=view, tab=tab), r)
    return r


@mcp.tool(annotations=RO)
def dpos_decode_read(max_events: int = 200, wait_new: bool = True) -> dict:
    """What the device analyzer recognized (the displayed snapshot): events with time from the start of the displayed window, values,
    ACK/NACK and errors, UART text; state (protocol, synchronization, speed). wait_new — wait for a new snapshot (≤ 2 s).
    Analysis runs while the analyzer view is open on the device (dpos_decode_setup(view=True))."""
    d = need(P.CAP_DISK, 'protocol analyzer (requires mcp10)')
    st = call(d.decode_get)
    if wait_new and st['view_on']:
        t0 = time.monotonic()
        while time.monotonic() - t0 < 2.0:
            time.sleep(0.1)
            s2 = call(d.decode_get)
            if s2['snapshot_seq'] != st['snapshot_seq']:
                st = s2
                break
    evs, snap, total, d0 = call(d.decode_events, 0, max_events)
    st['window_start'] = d0                               # the window of exactly this snapshot (the snapshot may have changed after decode_get)
    names = {p['index']: p['name'] for p in call(d.decode_protocols)}
    fs = st['sample_rate_hz'] or 1.0
    out, text = [], {0: [], 1: []}
    for ev in evs:
        out.append(Dpos.event_fields(*ev, d0=d0, fs=fs))
        _, _, kind, line, flags, data, _ = ev
        if kind == 1 and not flags & 4:
            text[line & 1].append(chr(data) if 32 <= data < 127 or data in (10, 13) else '\\x%02x' % data)
    st['protocol'] = names.get(st['protocol_index'])
    res = dict(state=st, total_events=total, events=out)
    if any(text.values()):
        res['uart_text'] = {'CH%d' % (c + 1): ''.join(v) for c, v in text.items() if v}
    lag = (st['capture_seq'] - st['snapshot_capture']) if st.get('snapshot_capture') is not None else 0
    if lag >= 3 or (lag and status_dict(call(d.get_status)).get('run_state') == 'stop'):
        res['stale'] = True                                # the snapshot is not from the latest recording: no message start was found in it
    if not st['view_on']:
        res['caveat'] = 'the analyzer view on the device is off — data are not updated; dpos_decode_setup(view=True)'
    elif res.get('stale'):
        res['caveat'] = ('the snapshot shown is from recording %d, but the latest is %d: no message start found in the latest one (the pause '
                         'is not at the start of the window) — the analyzer keeps the previous snapshot' % (st['snapshot_capture'], st['capture_seq']))
    elif not st['synced']:
        res['caveat'] = 'no synchronization on a pause (live): the window starts at an arbitrary place'
    return res


CHIPS_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'patch', 'chips')


@mcp.tool(annotations=RO)
def dpos_decode_values() -> dict:
    """Chip level (28 UI6): recognized devices on the I²C bus and their quantities (BME280: T, P, RH; DS3231: time; INA219:
    U, I; LCD text; SSD1306 picture — bitmap_hex, 128×64, pages of 8 rows). Computed from all recordings while the device
    has "I2C SCL1 SDA2" selected and the analyzer view open; confirmed — recognized by the ID register / typical commands, otherwise — by address."""
    d = need(P.CAP_DISK, 'protocol analyzer (requires mcp10)')
    n, devs = call(d.decode_values)
    r = dict(chip_descriptions=n, devices=devs)
    if not n:
        r['caveat'] = 'the device has no chip descriptions (writing /decoders is not allowed)'
    elif any('(calibration not captured)' in str(x.get('values')) for x in devs):
        r['caveat'] = 'the BMx280 calibration is read when the device starts: restart it during recording'
    return r


@mcp.tool(annotations=RO)
def dpos_decode_chips_install() -> dict:
    """DISABLED: does not write to the device. Writing /decoders is not allowed (to the device disk —
    only by installation from the PC into /cal, /fpga, /apps). Chip descriptions are in patch/chips/ on the PC."""
    audit('dpos_decode_chips_install', {}, dict(refused=True))
    return dict(installed=False, error='writing /decoders is not allowed: the device was not touched',
                note='chip descriptions — patch/chips/ on the PC; writing to the device disk is allowed only in /cal, /fpga, /apps')


# ---------------- LCR meter on the PC (29, step L1) ----------------
_lcr_cal = {}                                             # (frequency, Rref) → {'open': Z, 'short': Z} — in server memory


def _lcr_capture(d, freq_hz, rref_ohm, amplitude_v, average, probe=10):
    """Circuit GEN → Rref → part → GND, A = CH1, B = CH2. Channels DC, probes probe×, timebase ≥ 10 periods, V/div — by the signal.
    → (list of (A, B, m, lsb_a, lsb_b), f_est, last recording)."""
    from . import lcr
    call(d.set_gen, wave=GEN_WAVES.index('sin'), freq_hz=int(round(freq_hz)), ampl_mV=int(round(amplitude_v * 1000)), offset_mV=0)
    tbi = min((i for i in range(P.TB_MIN, P.TB_MAX + 1) if P.tb_seconds(i) >= 1.0 / freq_hz), default=P.TB_MAX)
    call(d.set_timebase, tbi)
    call(d.set_trigger, mode=TRIG_MODES['auto'], source=0)
    mul = P.PROBE_MUL[PROBES[probe]]

    def vdiv_idx(vpp):                                     # signal over ~6 divisions: the smallest V/div ≥ vpp / 6
        ok = [i for i in range(len(P.VDIV_UV)) if P.VDIV_UV[i] * 1e-6 * mul >= vpp / 6]
        return max(ok) if ok else 0
    est = {0: amplitude_v, 1: amplitude_v}
    for ch in (0, 1):
        call(d.set_channel, ch, enabled=1, coupling=COUPLING['dc'], probe=PROBES[probe], pos_px=251, vdiv_idx=vdiv_idx(est[ch]))
        time.sleep(0.2)                                    # relays — no more than 5 times/s
    tr = None
    for _ in range(3):                                     # choose V/div by the actual peak-to-peak (and clipping)
        s0 = call(d.get_status).capture_seq
        call(d.wait_capture, 100, 2.0, s0)
        tr = call(d.trace)
        changed = False
        for ch, name in ((0, 'CH1'), (1, 'CH2')):
            v = tr.volts(name)
            vpp = float(np.percentile(v, 99.5) - np.percentile(v, 0.5))
            if int(tr.clipped(name).sum()):
                vpp *= 3
            want = vdiv_idx(max(vpp, 1e-3))
            if want != tr.chans[ch].vdiv_idx:
                call(d.set_channel, ch, vdiv_idx=want)
                time.sleep(0.2)
                changed = True
        if not changed:
            break
    caps = []
    f_est = freq_hz
    for i in range(max(1, average)):
        s0 = call(d.get_status).capture_seq
        call(d.wait_capture, 100, 2.0, s0)
        tr = call(d.trace)
        a, b = tr.volts('CH1'), tr.volts('CH2')
        f_est = lcr.est_freq(a, tr.fs, freq_hz)
        pa, _, m = lcr.phasor(a, tr.fs, f_est)
        pb, _, _ = lcr.phasor(b, tr.fs, f_est)
        caps.append((pa, pb, m, tr.vdiv(0) / 25, tr.vdiv(1) / 25))
    return caps, f_est, tr


def _lcr_result(caps, f_est, tr, freq_hz, rref_ohm, model, kind, corrected=True):
    from . import lcr
    zs = [lcr.z_from(pa, pb, rref_ohm) for pa, pb, *_ in caps]
    zm = complex(np.mean(zs))
    spread = float(np.std([abs(z) for z in zs]) / max(abs(zm), 1e-15)) if len(zs) > 1 else 0.0
    cal = _lcr_cal.get((round(freq_hz), round(rref_ohm, 6)), {})
    z = lcr.correct(zm, cal.get('open'), cal.get('short')) if (corrected and cal) else zm
    pa, pb, m, la, lb = caps[-1]
    r = lcr.describe(z, f_est, model, kind)
    q, ratio = lcr.quality(pa, pb)
    err = lcr.estimate_error(pa, pb, la, lb, m, spread)
    r.update(rref_ohm=rref_ohm, a_vpp=2 * abs(pa), b_vpp=2 * abs(pb), b_over_a=round(ratio, 4), quality=q,
             est_error_pct=round(100 * err, 2), averaged=len(zs), freq_set_hz=freq_hz,
             calibrated=sorted(cal) if cal else [], z_raw_ohm=[zm.real, zm.imag])
    caveats = ['the error estimate is 8-bit noise and spread between recordings; the Rref nominal error adds directly (measure it '
               'with a multimeter and pass the exact rref_ohm)',
               'probes: both switches at 10X (the channel setting is set to 10X; the device cannot see the switch)']
    if q != 'good':
        caveats.insert(0, '|B|/|A| = %.3f — far from Rref: use a reference ≈ %s' % (ratio, lcr.eng(lcr.suggest_rref(abs(z)), 'Ω')))
    if not cal and (f_est > 1e5 or abs(z) > 1e5):
        caveats.append('high frequency / large |Z| — the probes matter: do an "open" calibration (dpos_lcr_calibrate)')
    if any(int(tr.clipped(n).sum()) for n in ('CH1', 'CH2')):
        caveats.append('clipping in the last recording — reduce amplitude_v')
    r['caveats'] = caveats
    return r


@mcp.tool(annotations=OUT)
def dpos_lcr_measure(rref_ohm: float, freq_hz: float = 1000, model: str = 'auto', kind: str = 'auto',
                     amplitude_v: float = 2.0, average: int = 4) -> dict:
    """LCR meter (on the PC, step L1 `29`): circuit GEN → Rref → part → GND; CH1 — generator output (A), CH2 — the point between Rref and
    the part (B); probes 10X. Sets the generator sine (PHYSICAL OUTPUT), channels, timebase, V/div; averages average
    recordings. → |Z|, φ, R, X, main quantity (kind auto/R/C/L/Z), ESR / Rp, D, Q (model auto/series/parallel), quality
    (|B|/|A| 0.1…0.9 — good), error estimate, Rref hint. Frequencies: 100, 1k, 10k, 100k, 1M (`29` §8)."""
    need(P.CAP_GEN, 'generator')
    if rref_ohm <= 0 or not 1 <= freq_hz <= 2e6:
        raise ToolError('rref_ohm > 0, freq_hz 1…2e6')
    amp = min(amplitude_v, 1.0) if rref_ohm < 100 else amplitude_v     # a small reference: the generator is almost shorted (current ❓)
    d = dev()
    caps, f_est, tr = _lcr_capture(d, freq_hz, rref_ohm, amp, average)
    r = _lcr_result(caps, f_est, tr, freq_hz, rref_ohm, model, kind)
    audit('dpos_lcr_measure', dict(rref_ohm=rref_ohm, freq_hz=freq_hz), r.get('main'))
    return r


@mcp.tool(annotations=OUT)
def dpos_lcr_calibrate(step: str, rref_ohm: float, freq_hz: float = 1000, amplitude_v: float = 2.0) -> dict:
    """LCR calibration (for this frequency and Rref; kept on the PC in server memory): step=open — no part (clips open),
    short — a jumper instead of the part, clear — reset. Generator — PHYSICAL OUTPUT."""
    key = (round(freq_hz), round(rref_ohm, 6))
    if step == 'clear':
        _lcr_cal.pop(key, None)
        return dict(cleared=True, key=list(key))
    if step not in ('open', 'short'):
        raise ToolError('step: open, short, clear')
    from . import lcr
    d = dev()
    caps, f_est, tr = _lcr_capture(d, freq_hz, rref_ohm, amplitude_v, 8)
    z = complex(np.mean([lcr.z_from(pa, pb, rref_ohm) for pa, pb, *_ in caps]))
    _lcr_cal.setdefault(key, {})[step] = z
    return dict(step=step, key=list(key), z_ohm=abs(z), phase_deg=round(float(np.degrees(np.angle(z))), 3),
                stored=sorted(_lcr_cal[key]))


def _is_lcr_app(d):
    info = d.info or call(d.get_info)
    return b'lcr' in bytes(info.plugin_build or b'')


@mcp.tool(annotations=OUT)
def dpos_lcr_view(view: bool | None = True, freq_hz: int | None = None, rref_ohm: float | None = None, kind: str | None = None,
                  model: str | None = None, hold: bool | None = None, tab: str | None = None) -> dict:
    """LCR meter on the device ("LCR meter" app, `29` L2): enable the view, frequency (100 / 1k / 10k / 100k / 1M), reference
    rref_ohm (10 / 100 / 1k / 10k / 100k or an exact value), kind auto/R/C/L/Z, model auto/series/parallel, hold, tab
    meter/sweep/cal/wiring. Enabling the view and changing the frequency / reference change the generator output (PHYSICAL OUTPUT)."""
    d = need(P.CAP_GEN, 'generator')
    if not _is_lcr_app(d):
        raise ToolError('the device is not running the "LCR meter" app (dpos_app_start("LCR meter"))')
    try:
        r = call(d.lcr_set, view=view, kind=kind, model=model, freq_hz=freq_hz, rref_ohm=rref_ohm, hold=hold, tab=tab)
    except ValueError as e:
        raise ToolError(str(e)) from None
    audit('dpos_lcr_view', dict(view=view, freq_hz=freq_hz, rref_ohm=rref_ohm, kind=kind), r['state_seq'])
    r['z'] = [r['z'].real, r['z'].imag]
    return r


@mcp.tool(annotations=RO)
def dpos_lcr_read() -> dict:
    """LCR meter reading on the device (what is on the screen): Z, breakdown (C / L / R, ESR, D, Q) by the same computation as on the PC, peak-to-peak
    A / B, error estimate, quality, clipping."""
    from . import lcr
    d = need(P.CAP_GEN, 'generator')
    if not _is_lcr_app(d):
        raise ToolError('the device is not running the "LCR meter" app')
    st = call(d.lcr_get)
    out = dict(state={k: v for k, v in st.items() if k not in ('z',)})
    if st['valid'] and st['view_on']:
        out.update(lcr.describe(st['z'], st['freq_hz'] or st['freq_set_hz'], st['model'], st['kind'].upper()
                                if st['kind'] != 'auto' else 'auto'))
        q, ratio = lcr.quality(complex(st['a_peak_v']), complex(st['b_peak_v']))
        out.update(quality=q, b_over_a=round(ratio, 4), est_error_pct=round(100 * st['est_error'], 2))
    else:
        out['caveat'] = 'no reading: the LCR view is off or there is no signal on CH1 / CH2'
    return out


def _lcr_app():
    d = need(P.CAP_GEN, 'generator')
    if not _is_lcr_app(d):
        raise ToolError('the device is not running the "LCR meter" app (dpos_app_start("LCR meter"))')
    return d


@mcp.tool(annotations=OUT)
def dpos_lcr_sweep(action: str = 'read', model: str = 'auto') -> dict:
    """LCR meter frequency sweep on the device (Sweep tab, `29` L3): 25 frequencies 100 Hz … 1 MHz, |Z| and phase at each.
    action: start (the generator changes frequency — PHYSICAL OUTPUT; ~1 min, then read again), stop, read — points
    (with the device calibration), R / C / L breakdown at each, resonance (phase crossing 0)."""
    from . import lcr
    d = _lcr_app()
    if action not in ('start', 'stop', 'read'):
        raise ToolError('action: start / stop / read')
    if action == 'start':
        st = call(d.lcr_job, 'sweep')
        audit('dpos_lcr_sweep', dict(action=action), st['state_seq'])
        return dict(started=True, rref_ohm=st['rref_ohm'], hint='sweep takes ~1 min; then dpos_lcr_sweep(action="read")')
    if action == 'stop':
        call(d.lcr_job, 'stop')
    st = call(d.lcr_get)
    sw = call(d.lcr_sweep)
    pts, res = [], None
    for p in sw['points']:
        if not p['ok']:
            pts.append(dict(f_hz=p['f_hz'], ok=False))
            continue
        r = lcr.describe(p['z'], p['f_hz'], model)
        q, _ = lcr.quality(1, p['z_raw'] / (p['z_raw'] + st['rref_ohm']))      # |B|/|A| = |Z| / |Z + Rref|
        pts.append(dict(f_hz=p['f_hz'], ok=True, z_ohm=r['z_ohm'], phase_deg=round(r['phase_deg'], 2), main=r['main'],
                        r_ohm=r['r_ohm'], x_ohm=r['x_ohm'], quality=q, z_raw=[p['z_raw'].real, p['z_raw'].imag]))
    for a, b in zip(pts, pts[1:]):
        if (a['ok'] and b['ok'] and a['quality'] != 'poor' and b['quality'] != 'poor'
                and (a['phase_deg'] < 0) != (b['phase_deg'] < 0)):
            t = a['phase_deg'] / (a['phase_deg'] - b['phase_deg'])
            res = a['f_hz'] * (b['f_hz'] / a['f_hz']) ** t          # on the logarithm of frequency
            break
    out = dict(running=sw['running'], job_point=st['job_point'] if sw['running'] else None, rref_ohm=st['rref_ohm'],
               points=pts, resonance_hz=res)
    if not pts:
        out['caveat'] = 'no points (there was no sweep or it was stopped at the beginning): dpos_lcr_sweep(action="start")'
    else:
        poor = [p['f_hz'] for p in pts if p.get('quality') == 'poor' or not p['ok']]
        if poor:
            out['caveat'] = ('%d of %d points with |B|/|A| outside 0.03…0.97 (grey on the device): mostly noise there, do not trust R / C / L; '
                             'change Rref closer to |Z|' % (len(poor), len(pts)))
    return out


@mcp.tool(annotations=OUT)
def dpos_lcr_cal(action: str = 'read', name: str = 'default') -> dict:
    """Open / short calibration of the LCR meter on the device (Cal tab, `29` L4) for the current reference Rref, 5 frequencies.
    action: open (probes without a part) / short (clips together) — a frequency sweep, generator (PHYSICAL OUTPUT);
    clear; read; save — to a file on the PC (~/dpos-data/dpos350p/data/lcr_cal/<name>_<Rref>.json); load — from the file back to the device
    (the device does not keep the calibration: after power-off — load)."""
    import json
    d = _lcr_app()
    if action not in ('open', 'short', 'clear', 'read', 'save', 'load'):
        raise ToolError('action: open / short / clear / read / save / load')
    st = call(d.lcr_get)
    path = os.path.join(analysis.DATA_DIR, 'lcr_cal', '%s_%g.json' % (name, st['rref_ohm']))
    if action in ('open', 'short'):
        st = call(d.lcr_job, action)
        audit('dpos_lcr_cal', dict(action=action, rref_ohm=st['rref_ohm']), st['state_seq'])
        return dict(started=action, rref_ohm=st['rref_ohm'], hint='~20–30 s; then dpos_lcr_cal(action="read")')
    if action == 'clear':
        call(d.lcr_job, 'clear')
    if action == 'load':
        if not os.path.exists(path):
            raise ToolError('no file %s' % path)
        data = json.load(open(path))
        cal = None
        for k, p in enumerate(data['points']):
            z = lambda v: complex(*v) if v else None
            cal = call(d.lcr_cal_set, data['slot'], k, z(p['open']), z(p['short']), p.get('open_above_range', False))
    else:
        cal = call(d.lcr_cal)
    ser = dict(slot=cal['slot'], rref_ohm=st['rref_ohm'],
               points=[dict(f_hz=p['f_hz'], open=[p['open'].real, p['open'].imag] if p['open'] is not None else None,
                            short=[p['short'].real, p['short'].imag] if p['short'] is not None else None,
                            open_above_range=p['open_above_range'])
                       for p in cal['points']])
    if action == 'save':
        os.makedirs(os.path.dirname(path), exist_ok=True)
        json.dump(ser, open(path, 'w'), indent=1)
        ser['saved'] = path
    if action == 'load':
        ser['loaded'] = path
    ser['running'] = st['job'] if st['job'] in ('open', 'short') else None
    return ser


# ---------------- log on the PC (24 INSTR 2) ----------------
_log = None


def _log_sources(d, sources):
    def values():
        return call(d.decode_values)[1]

    def measurements():
        st = status_dict(call(d.get_status))
        m = call(d.read_meas)
        return {ch: {name: (v * k, unit) for (name, unit, k), v in zip(MEAS_FIELDS, m[ch])}
                for ch in ('CH1', 'CH2') if ch in st.get('channels_enabled', [])}

    def events():
        fs = call(d.decode_get)['sample_rate_hz'] or 1.0
        evs, snap, total, d0 = call(d.decode_events, 0, 500)
        return snap, [Dpos.event_fields(*e, d0=d0, fs=fs) for e in evs]
    table = dict(values=values, measurements=measurements, events=events)
    bad = [s for s in sources if s not in table]
    if bad:
        raise ToolError('sources: values, measurements, events (not %s)' % ', '.join(bad))
    return {s: table[s] for s in sources}


@mcp.tool(annotations=ACT)
def dpos_log_start(sources: list[str] | None = None, interval_s: float = 1.0, duration_s: float | None = None,
                   name: str | None = None) -> dict:
    """Log on the PC: background polling of the device every interval_s (≥ 0.2 s) until dpos_log_stop or duration_s. sources: values
    (chip quantities — Values tab, requires the analyzer view), measurements (device auto-measurements on the enabled channels),
    events (analyzer events, each new snapshot once). Writes ~/dpos-data/dpos350p/data/logs/<name>/ (samples.csv, events.jsonl);
    nothing is written to the device disk. While the log runs, other tools work (requests are interleaved)."""
    global _log
    from . import logger
    if _log is not None and _log.running():
        raise ToolError('a log is already running: %s (dpos_log_stop)' % _log.dir)
    d = dev()
    src = _log_sources(d, sources or ['values', 'measurements'])
    nm = re.sub(r'[^\w.-]+', '_', name) if name else datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    out = os.path.join(analysis.DATA_DIR, 'logs', nm)
    _log = logger.Logger(out, src, interval_s, duration_s).start()
    audit('dpos_log_start', dict(sources=sorted(src), interval_s=interval_s, duration_s=duration_s), out)
    return dict(dir=out, sources=sorted(src), interval_s=_log.interval, duration_s=duration_s)


@mcp.tool(annotations=RO)
def dpos_log_status() -> dict:
    """Log state: whether running, polls / rows / events, errors, latest values."""
    if _log is None:
        return dict(running=False, caveat='the log was not started (dpos_log_start)')
    return _log.status()


@mcp.tool(annotations=ACT)
def dpos_log_stop() -> dict:
    """Stop the log; summary and the folder with the files."""
    if _log is None:
        raise ToolError('the log was not started')
    return _log.stop()


@mcp.tool(annotations=RO)
def dpos_log_report(name: str | None = None) -> dict:
    """Report on a log (by default — the latest): plots of numeric quantities over time (report.png) and a table
    min / max / mean / last (report.html)."""
    from . import logger
    base = os.path.join(analysis.DATA_DIR, 'logs')
    if name:
        path = os.path.join(base, name)
    elif _log is not None:
        path = _log.dir
    else:
        dirs = sorted((os.path.join(base, x) for x in os.listdir(base)), key=os.path.getmtime) if os.path.isdir(base) else []
        if not dirs:
            raise ToolError('no logs')
        path = dirs[-1]
    if not os.path.exists(os.path.join(path, 'samples.csv')):
        raise ToolError('no samples.csv in %s' % path)
    return logger.report(path)


# ---------------- tier 1 ----------------
@mcp.tool(annotations=ACT)
def dpos_run_control(action: str) -> dict:
    """run | stop | single | autoset (autoset is slow, up to 10 s, changes the settings)."""
    if action not in ACQ:
        raise ValueError('action: %s' % ', '.join(ACQ))
    if action == 'autoset':
        need(P.CAP_ACQ, 'auto-set')                       # old plugins answer E_UNSUPPORTED — that is what we show
    r = status_dict(call(dev().set_acq, ACQ[action]))
    audit('dpos_run_control', dict(action=action), r)
    return r


@mcp.tool(annotations=ACT)
def dpos_capture(timeout_s: float = 5.0, channels: list[str] | None = None) -> dict:
    """Single capture: SINGLE → wait for a new capture → read (like dpos_fetch_waveform).
    Afterwards the device stays in STOP; restore RUN (dpos_run_control) and tell the user what was changed."""
    d = dev()
    s0 = call(d.get_status)
    call(d.set_acq, P.ACQ_SINGLE)
    s1 = call(d.wait_capture, int(timeout_s * 50), timeout_s, s0.capture_seq)
    tr = call(d.trace)
    r = trace_result(tr, channels, trig=call(d.trigger_info, tr.hdr.n))
    if s1.capture_seq == s0.capture_seq:
        r['caveats'].insert(0, 'the capture did not complete within %.1f s (no trigger?) — the previous recording is shown' % timeout_s)
    if s1.settings_seq > s0.settings_seq + 1:                # +1 — SINGLE itself (trigger mode)
        r['caveats'].append('settings changed during the capture (settings_seq)')
    audit('dpos_capture', dict(timeout_s=timeout_s), dict(file=r['file']))
    return r


@mcp.tool(annotations=ACT)
def dpos_set_timebase(seconds_per_div: str) -> dict:
    """Timebase, e.g. "100us", "2ms", 1e-6. The nearest one from the 5 ns … 50 s (1-2-5) series is taken."""
    s = parse_si(seconds_per_div, 's')
    idx = min(range(P.TB_MIN, P.TB_MAX + 1), key=lambda i: abs(np.log(P.tb_seconds(i) / s)))
    d = dev()
    tb = call(d.set_timebase, idx)
    r = dict(seconds_per_div=P.tb_seconds(tb.idx), index=tb.idx, sample_rate_hz=tb.srate_mSa / 1000,
             points_per_channel=tb.n)
    if tb.idx != idx:
        stopped = status_dict(call(d.get_status)).get('run_state') == 'stop'
        r['caveat'] = ('in STOP the firmware does not make the timebase faster than that of the last recording (it only stretches it: '
                       'timebase_clamp 0x4003bcf0) — dpos_run_control("run") and again' if stopped and tb.idx > idx else
                       'the firmware set a different timebase (mode limitation)')
    audit('dpos_set_timebase', dict(seconds_per_div=seconds_per_div), r)
    return r


@mcp.tool(annotations=ACT)
def dpos_set_trigger(mode: str | None = None, edge: str | None = None, source: str | None = None,
                     level_px: int | None = None, level_50pct: bool = False) -> dict:
    """Trigger: mode auto|single|normal, edge rising|falling, source CH1|CH2, level_px (screen pixels,
    like the channel position) or level_50pct=true (level at the middle of the signal)."""
    kw = {}
    if mode:
        kw['mode'] = TRIG_MODES[mode.lower()]
    if edge:
        kw['edge'] = EDGES[edge.lower()]
    if source:
        kw['source'] = {'CH1': 0, 'CH2': 1}[source.upper()]
    if level_px is not None:
        kw['level_px'] = level_px
    d = dev()
    caveats = []
    if level_50pct and level_px is None:
        # the firmware "50 %" button computes from the last recording: in Normal without a trigger it is stale and the level misses the signal
        # (2026-10-26) — level from a fresh recording: temporarily Auto, wait for a recording, middle between the 2nd and 98th percentiles
        if kw:
            call(d.set_trigger, **kw)
        cur = call(d.get_trigger)
        src = ('CH1', 'CH2')[cur.source & 1]
        if cur.mode != TRIG_MODES['auto']:
            call(d.set_trigger, mode=TRIG_MODES['auto'])
        s0 = call(d.get_status).capture_seq
        st = call(d.wait_capture, 100, 2.0, s0)
        st = call(d.wait_capture, 100, 2.0, st.capture_seq)        # the second one is entirely after the mode change
        tr0 = call(d.trace)
        if src not in tr0.codes:
            caveats.append('source channel %s is off — level not changed' % src)
            lvl = cur.level_px
        else:
            lo, hi = np.percentile(tr0.codes[src].astype(float), [2, 98])
            lvl = int(round((lo + hi) / 2 / 64))
            if hi - lo < 0.2 * 25 * 64:
                caveats.append('signal peak-to-peak on %s < 0.2 division — the 50 %% level is unreliable' % src)
        kw2 = dict(level_px=lvl)
        if cur.mode != TRIG_MODES['auto']:
            kw2['mode'] = cur.mode
        tr = call(d.set_trigger, **kw2)
        kw['level_50pct'] = 'from a fresh recording'
    else:
        if level_50pct:
            kw['flags'] = P.TRIG_FLAG_50PCT
        tr = call(d.set_trigger, **kw)
    r = dict(mode=['auto', 'single', 'normal'][tr.mode], edge=['rising', 'falling'][tr.edge & 1],
             source='CH%d' % (tr.source + 1), level_px=tr.level_px)
    if caveats:
        r['caveats'] = caveats
    audit('dpos_set_trigger', kw, r)
    return r


@mcp.tool(annotations=ACT)
def dpos_ui_tap(x: int, y: int) -> dict:
    """Screen touch at a point (x 0..1021, y 0..599) — generic menu control. Take a screenshot before and after."""
    call(dev().touch, x, y)
    audit('dpos_ui_tap', dict(x=x, y=y), 'ok')
    return dict(tapped=[x, y], hint='take dpos_screenshot to see the result')


# ---------------- tier 2 ----------------
_last_relay = [0.0]


@mcp.tool(annotations=ACT)
def dpos_set_channel(channel: str, enabled: bool | None = None, volts_per_div: str | None = None,
                     coupling: str | None = None, probe: int | None = None, bandwidth: str | None = None,
                     position_px: int | None = None) -> dict:
    """Channel CH1|CH2: volts_per_div ("0.5V", "200mV"; including the probe, series 2 mV … 20 V × probe), coupling dc|ac,
    probe 1|10|100, bandwidth full|150m|20m, position_px (0..503, centre 250). Relays — no more than 5 times/s."""
    ch = {'CH1': 0, 'CH2': 1}[channel.upper()]
    d = dev()
    cur = call(d.get_channel, ch)
    kw = {}
    if enabled is not None:
        kw['enabled'] = int(bool(enabled))
    if probe is not None:
        kw['probe'] = PROBES[probe]
    if coupling:
        kw['coupling'] = COUPLING[coupling.lower()]
    if bandwidth:
        kw['bw'] = BW[bandwidth.lower()]
    if position_px is not None:
        kw['pos_px'] = position_px
    if volts_per_div is not None:
        mul = P.PROBE_MUL[kw.get('probe', cur.probe)]
        v = parse_si(volts_per_div, 'V')
        kw['vdiv_idx'] = min(range(len(P.VDIV_UV)), key=lambda i: abs(np.log(P.VDIV_UV[i] * 1e-6 * mul / v)))
    wait = 0.2 - (time.monotonic() - _last_relay[0])
    if wait > 0 and ('vdiv_idx' in kw or 'coupling' in kw):
        time.sleep(wait)
    _last_relay[0] = time.monotonic()
    r = channel_dict(call(d.set_channel, ch, **kw))
    audit('dpos_set_channel', dict(channel=channel, **kw), r)
    return r


# ---------------- tier 3 ----------------
@mcp.tool(annotations=OUT)
def dpos_generator(wave: str | None = None, frequency_hz: float | None = None, amplitude_v: float | None = None,
                   offset_v: float | None = None, duty_percent: float | None = None, enabled: bool | None = None) -> dict:
    """Built-in generator — PHYSICAL OUTPUT into the connected circuit. wave: sin, square, triangular, sawtooth1,
    sawtooth2, step, half, full, exponent, ringing, sqrt, multi audio, sinc, dc (capture — arbitrary from a file).
    The device limits itself: amplitude 0..5 V, |offset| ≤ 2.5 V and offset ± A/2 within ±3 V, duty 0.1..99.9 %.
    The device has no output switch — the output is always active; enabled=false sets the amplitude and offset to 0.
    There is no token confirmation. If a probe needs to be moved — tell the user. At the end turn it off (enabled=false)."""
    kw = {}
    if wave is not None:
        kw['wave'] = GEN_WAVES.index(wave.lower()) if wave.lower() in GEN_WAVES else int(wave)
    if frequency_hz is not None:
        kw['freq_hz'] = int(round(frequency_hz))
    if amplitude_v is not None:
        kw['ampl_mV'] = int(round(amplitude_v * 1000))
    if offset_v is not None:
        kw['offset_mV'] = int(round(offset_v * 1000))
    if duty_percent is not None:
        kw['duty_permille'] = int(round(duty_percent * 10))
    if enabled is not None:
        kw['enabled'] = int(enabled)
    need(P.CAP_GEN, 'generator')
    if not kw:
        g = call(dev().get_gen)
        return gen_dict(g)
    r = gen_dict(call(dev().set_gen, **kw))
    audit('dpos_generator', kw, r)
    return r


@mcp.tool(annotations=OUT)
def dpos_generator_uart(text: str = 'Hello DPOS!\r\n', baud: int = 9600, amplitude_v: float = 3.0, offset_v: float = 1.5,
                        invert: bool = False) -> dict:
    """The generator outputs a string as UART 8N1 in a loop (PHYSICAL OUTPUT) — a source for checking the decoder and devices.
    Logic: amplitude_v — peak-to-peak (3.0 V with a 1.5 V offset = 0…3 V; the device keeps offset ± swing/2 within ±3 V,
    so 0…3.3 V cannot be produced), invert — idle "0". A string of up to ~50 characters
    (generator period ≤ 2000 points). If a probe needs to be moved — tell the user."""
    need(P.CAP_GEN, 'generator')
    levels, freq, info = awg.uart(text, baud, invert)
    d = dev()
    g = gen_arb(d, freq, levels, amplitude_v, offset_v)
    audit('dpos_generator_uart', dict(text=text, baud=baud, amplitude_v=amplitude_v, offset_v=offset_v), info)
    return dict(gen_dict(g), uart=dict(text=text, baud=baud, invert=invert, **info),
                caveat='any change of the generator (its menu on the device, dpos_generator) restores the normal waveform')


@mcp.tool(annotations=ACT)
def dpos_generator_ir(protocol: str = 'nec', address: int = 0x04, command: int = 0x08, bits: int = 12, repeat: bool = False,
                      amplitude_v: float = 3.0, offset_v: float = 1.5) -> dict:
    """The generator outputs an IR remote frame in a loop (PHYSICAL OUTPUT) — as at the output of an IR receiver (TSOP): idle is high,
    bursts are low, no carrier. protocol: nec (address > 0xFF — extended), samsung, sony (bits 12/15/20), rc5;
    repeat (nec) — a repeat code after the frame. For checking the "IR CH1" analyzer. If a probe needs to be moved — tell the user."""
    need(P.CAP_GEN, 'generator')
    levels, freq, info = awg.ir(protocol.lower(), address, command, bits, repeat)
    d = dev()
    g = gen_arb(d, freq, levels, amplitude_v, offset_v)
    audit('dpos_generator_ir', dict(protocol=protocol, address=address, command=command, bits=bits, repeat=repeat), info)
    return dict(gen_dict(g), ir=info, hint='timebase 20 ms/div (200 ms window, half of it shown from the pause), analyzer "IR CH1"',
                caveat='any change of the generator (its menu on the device, dpos_generator) restores the normal waveform')


SENSORS = ('pms5003', 'mhz19', 'sds011', 'ld2410', 'rdm6300', 'ds18b20', 'gps', 'pzem004t')


@mcp.tool(annotations=ACT)
def dpos_generator_bus(protocol: str = 'onewire', data: str | None = None, model: str = 'dht22', presence: bool = True,
                       amplitude_v: float = 3.0, offset_v: float = 1.5) -> dict:
    """The generator outputs a single-wire bus frame in a loop (PHYSICAL OUTPUT) — for checking the analyzer:
    onewire — data: hex bytes separated by spaces ("CC 44"; by default Read ROM 0x33 + a DS18B20 ROM code with a valid CRC), presence —
    the device response after reset; ws2812 — data: RRGGBB colours separated by spaces (default "FF0000 00FF00 0000FF"), idle low;
    dht — data: "humidity,temperature" (default "45.6,23.4"), model dht22 / dht11;
    midi — data: hex bytes (by default Note On/Off, running status, Program Change, Clock);
    dmx — data: channel values separated by spaces (8 channels by default); modbus — data: hex frames without CRC separated by ";"
    (by default a Read Holding request + reply), model 8e1 / 8n1; can — data: "ID:bytes" ("123:11 22 33", ID > 7FF —
    extended), model — bit rate (125000 by default); ook — data: "code/bits" ("5A5A5A/24", T = 350 µs).
    Timebase: onewire 1 ms/div, ws2812 20 µs/div, dht 1 ms/div (dht11 — 5 ms/div), midi 1 ms/div, dmx 200 µs/div,
    modbus 10 ms/div, can 200 µs/div (125 kbit/s; 500 kbit/s — 50 µs/div), ook 10 ms/div.
    Sensors (chip level, Values tab): pms5003 "pm1,pm25,pm10", mhz19 "co2,t", sds011 "pm25,pm10",
    ld2410 "target,moving_cm,moving_en,still_cm,still_en,distance_cm", rdm6300 "tag" (0x…) — UART CH1, 5 ms/div (pms5003 — 10 ms/div, ld2410 —
    256000 baud, 200 µs/div); ds18b20 "t" — 1-Wire CH1, 2 ms/div; gps "lat,lon,alt_m,sats,speed_kmh,course" — UART CH1,
    20 ms/div; pzem004t "volts,amps,watts,wh,hz,pf" — UART CH1, 5 ms/div. If a probe needs to be moved — tell the user."""
    need(P.CAP_GEN, 'generator')
    p = protocol.lower().replace('-', '').replace('_', '')
    if p == 'onewire':
        levels, freq, info = awg.onewire([int(x, 16) for x in data.split()] if data else None, presence)
    elif p == 'ws2812':
        levels, freq, info = awg.ws2812([int(x, 16) for x in (data or 'FF0000 00FF00 0000FF').replace(',', ' ').split()])
    elif p == 'dht':
        rh, t = (float(x) for x in (data or '45.6,23.4').split(','))
        levels, freq, info = awg.dht(rh, t, model.lower())
    elif p == 'midi':
        levels, freq, info = awg.midi([int(x, 16) for x in data.split()] if data else None)
    elif p == 'dmx':
        levels, freq, info = awg.dmx([int(x) for x in data.replace(',', ' ').split()] if data else None)
    elif p == 'modbus':
        frames = [[int(x, 16) for x in f.split()] for f in data.split(';')] if data else None
        levels, freq, info = awg.modbus(frames, parity=None if model.lower() in ('8n1', 'none') else 'even')
    elif p == 'can':
        kw = {}
        if data:
            head, _, body = data.partition(':')
            kw = dict(can_id=int(head, 16), data=tuple(int(x, 16) for x in body.split()), ext=int(head, 16) > 0x7FF)
        levels, freq, info = awg.can(rate=int(model) if model.isdigit() else 125000, **kw)
    elif p == 'ook':
        code, _, bits = (data or '5A5A5A/24').partition('/')
        levels, freq, info = awg.ook(int(code, 16), int(bits or 24))
    elif p in SENSORS:
        nums = [float(x) if '.' in x else int(x, 0) for x in data.replace(' ', '').split(',')] if data else []
        levels, freq, info = getattr(awg, p)(*nums)
    else:
        raise ToolError('protocol: onewire, ws2812, dht, midi, dmx, modbus, can, ook, ' + ', '.join(SENSORS))
    d = dev()
    g = gen_arb(d, freq, levels, amplitude_v, offset_v)
    audit('dpos_generator_bus', dict(protocol=p, data=data, model=model, presence=presence), info)
    return dict(gen_dict(g), bus=info, caveat='any change of the generator (its menu on the device, dpos_generator) restores the normal waveform')


@mcp.tool(annotations=ACT)
def dpos_ir_send(protocol: str | None = None, address: int = 0, command: int = 0, bits: int | None = None,
                 carrier_khz: int = 0, toggle: int = 0, mode: str | None = None, record: bool = False) -> dict:
    """IR frame from the generator output (analyzer Send button, `24` item 6): a carrier square wave (38 kHz NEC / Samsung, 40 Sony, 36
    RC5 or carrier_khz), the output is keyed according to the protocol, low level in the pauses (amplitude and offset — as set).
    protocol NEC / Samsung / Sony / RC5 + address, command (Sony: bits 12/15/20; RC5: toggle); without protocol — the frame selected
    by touch on the analyzer screen (or the last one shown). mode: carrier — with a carrier (IR LED); tsop — without a carrier,
    like a receiver output (idle 3 V, mark 0 V; wired to the receiver line of the target device); high — without a carrier, mark 3 V; by
    default carrier, and without protocol — as received. record — for self-check: the frame is sent in the next recording
    (Normal / single on CH1, 5 ms/div), then the device goes to STOP; decoding — dpos_decode_read. PHYSICAL OUTPUT."""
    d = need(P.CAP_GEN, 'generator')
    proto, nbits, data = 0, 0, 0
    if protocol:
        try:
            proto, nbits, data = Dpos.ir_data(protocol, address, command, bits, toggle)
        except ValueError as e:
            raise ToolError(str(e)) from None
    lead = 0
    if record:
        st = status_dict(call(d.get_status))
        # the FPGA trigger does not accept right after arming: at 5 ms/div the first mark after ~36 ms (50 ms recording) was missed
        # (2026-10-27) — pause = the whole recording + 10 ms
        lead = int(st['points_per_channel'] / st['sample_rate_hz'] * 1e6 + 10000)
    if mode not in (None, 'carrier', 'tsop', 'high'):
        raise ToolError('mode: carrier / tsop / high')
    r = call(d.ir_send, proto, data, nbits, carrier_khz, lead, mode or ('carrier' if protocol else 'auto'))
    if r['carrier_khz'] is None:
        r['levels'] = 'no carrier, 0 / 3 V (%s)' % ('mark 3 V' if mode == 'high' else 'idle 3 V, mark 0 V — like TSOP')
    audit('dpos_ir_send', dict(protocol=protocol, address=address, command=command, mode=mode, record=record), r['durations'])
    if record:
        r['hint'] = 'after the frame the device is in STOP: dpos_decode_read, then dpos_run_control("run")'
    return r


def _record_lead(d):
    st = status_dict(call(d.get_status))
    return int(st['points_per_channel'] / st['sample_rate_hz'] * 1e6 + 10000)     # the whole recording + 10 ms (2026-10-27)


@mcp.tool(annotations=ACT)
def dpos_rf_send(code: str | None = None, bits: int = 24, t_us: int = 350, repeats: int = 8, record: bool = False) -> dict:
    """433 MHz remote (OOK, rc-switch protocol 1 / EV1527: sync T + 31T, "1" = 3T + T, "0" = T + 3T, MSB first)
    from the generator output to the DATA input of a transmitter module (FS1000A etc.): levels 0 / 3 V (the generator switches to them),
    repeats frames back to back, then the output goes low — the transmitter is silent. code — hexadecimal ("5A5A5A"); without code — the code
    selected by touch on the "OOK 433 CH1" analyzer screen (or the last one shown). record — self-check: the frames
    in the next recording (Normal / single on CH1, 20 ms/div), then the device goes to STOP; decoding — dpos_decode_read.
    PHYSICAL OUTPUT (and the radio air, if a module is connected: only your own devices)."""
    d = need(P.CAP_GEN, 'generator')
    c, nb = 0, 0
    if code:
        try:
            c, nb = int(str(code), 16), bits
        except ValueError:
            raise ToolError('code must be hexadecimal, e.g. "5A5A5A"') from None
    r = call(d.ook_send, c, nb, t_us if code else 0, repeats, _record_lead(d) if record else 0)
    audit('dpos_rf_send', dict(code=code, bits=bits, repeats=repeats, record=record), r['code'])
    r['levels'] = 'generator: 0 / 3 V (amplitude 3 V, offset 1.5 V)'
    if record:
        r['hint'] = 'after the frame the device is in STOP: dpos_decode_read, then dpos_run_control("run")'
    return r


def _raw_baseband(d, durs, active_low, record_lead):
    """Durations without a carrier → a custom generator waveform (0 / 3 V): idle 20 ms, the frame, idle until the end of the period; start from
    address 0 (GEN_KEY), stop in the initial idle of the next period — the output stays idle."""
    from . import irlib
    head = 20000                                                          # USB between loading the waveform and the stop — less than this
    content = sum(durs)
    f = max(1, int(1e6 // (head + content + 10000)))
    per = 1e6 / f
    n = 1900
    idle = 1000 if active_low else -1000
    lv = [idle] * n
    t = head
    for i, u in enumerate(durs):
        a, b = int(round(t / per * n)), int(round((t + u) / per * n))
        if i % 2 == 0:
            lv[a:b] = [-idle] * (b - a)
        t += u
    call(d.set_gen, wave=1, freq_hz=f, ampl_mV=3000, offset_mV=1500, duty_permille=500)
    call(d.set_gen_arb, f, lv)
    call(d.gen_key, [0, 0], 0, False, False, True, 0, 0)                  # stop immediately — in the initial idle
    rest, on = int(per + head / 2), []                                   # one "on" for the whole period: pieces ≤ 65 535 via 0
    while rest:
        c = min(rest, irlib.DUR_MAX)
        on += ([0] if on else []) + [c]
        rest -= c
    on.append(60000 if record_lead else 2000)
    r = call(d.gen_key, on, 0, False, False, not record_lead, 0, record_lead or 1000, False, bool(record_lead), bool(record_lead))
    r.update(carrier_khz=None, levels='no carrier, 0 / 3 V (%s)' % ('idle 3 V, mark 0 V — like TSOP' if active_low else 'mark 3 V'),
             resolution_us=round(per / n, 1))
    return r


@mcp.tool(annotations=ACT)
def dpos_tdr(max_length_m: float = 50.0, cable: str = 'coax', vf: float | None = None, z0_ohm: float = 50.0, averages: int = 8) -> dict:
    """Cable reflectometer (`24` item 4): generator output → tee → cable; CH1 probe on the tee (at the cable start).
    The generator produces a 0 → 2 V step (square wave, PHYSICAL OUTPUT), the device records at 950 MS/s, averages averages
    recordings and looks for reflections: distance = c·VF·t/2, type (open — up, short — down, none — matched), estimate
    of the load impedance from ρ (z0_ohm — characteristic impedance of the cable). cable: coax (VF 0.66), coax_foam (0.82), twisted (0.64),
    ribbon (0.7) or vf explicitly. Generator edge ~15 ns → the nearest distinguishable reflection ≈ 4 m (coax), accuracy ≈ 0.1 m.
    Changes the generator, timebase, trigger, CH1 V/div; afterwards — RUN."""
    from . import tdr
    v = vf or tdr.VF.get(cable)
    if not v or not 0.3 <= v <= 1.0:
        raise ToolError('cable: %s or vf 0.3…1.0' % ' / '.join(tdr.VF))
    if not 1 <= max_length_m <= 2000:
        raise ToolError('max_length_m 1…2000')
    t_rt = 2 * max_length_m / (tdr.C * v)
    f = int(min(100000, 1 / (2 * 1.5 * (t_rt + 2e-6))))                   # half a period — longer than the window, with margin
    d = need(P.CAP_GEN, 'generator')
    call(d.set_gen, wave=1, freq_hz=f, ampl_mV=2000, offset_mV=1000, duty_permille=500)
    tbi = min((i for i in range(P.TB_MIN, P.TB_MAX + 1) if 5 * P.tb_seconds(i) >= t_rt + 5e-7 and P.tb_seconds(i) >= 1e-7),
              default=P.TB_MAX)
    call(d.set_timebase, tbi)
    ch = call(d.get_channel, 0)
    call(d.set_trigger, mode=0, edge=0, source=0)
    call(d.set_acq, P.ACQ_RUN)
    # swing without / with cable: V/div such that the step takes ~4 divisions from the bottom (room for doubling on an open)
    call(d.wait_capture, 50, 2.0)
    tr = call(d.trace)
    vv = tr.volts('CH1')
    vpp = float(np.percentile(vv, 99) - np.percentile(vv, 1))
    mul = P.PROBE_MUL[ch.probe]
    idx = min(range(len(P.VDIV_UV)), key=lambda i: abs(P.VDIV_UV[i] * 1e-6 * mul * 4.5 - max(vpp, 1e-3)))
    pos = 90
    call(d.set_channel, 0, vdiv_idx=idx, pos_px=pos)
    vdiv = P.VDIV_UV[idx] * 1e-6 * mul
    low = float(np.percentile(vv, 1))
    call(d.set_trigger, mode=2, edge=0, source=0, level_px=int(pos + (low + vpp / 2) / vdiv * 63))
    acc, n_ok, fs = None, 0, None
    for _ in range(max(1, min(averages, 32))):
        s0 = call(d.get_status)
        call(d.set_acq, P.ACQ_SINGLE)
        s1 = call(d.wait_capture, 100, 2.0, s0.capture_seq)
        if s1.capture_seq == s0.capture_seq:
            continue
        tr = call(d.trace)
        x = tr.volts('CH1')
        acc = x if acc is None else (acc[:len(x)] + x[:len(acc)])
        n_ok += 1
        fs = tr.fs
    call(d.set_acq, P.ACQ_RUN)
    if not n_ok:
        raise ToolError('no recordings with a trigger: is the generator connected to CH1 (tee)? signal level?')
    avg = acc / n_ok
    r = tdr.analyze(avg, fs, vf=v, z0=z0_ohm)
    os.makedirs(os.path.join(analysis.DATA_DIR, 'tdr'), exist_ok=True)
    fn = os.path.join(analysis.DATA_DIR, 'tdr', time.strftime('%Y%m%d_%H%M%S') + '.npz')
    np.savez_compressed(fn, v=avg, fs=fs)
    r.update(averages=n_ok, sample_rate_hz=fs, seconds_per_div=P.tb_seconds(tbi), gen_freq_hz=f, cable=cable, file=fn,
             window_m=round(tdr.C * v * (len(avg) / 2) / fs / 2, 1))
    cav = ['CH1 V/div chosen by the swing; probe %dX — from the channel setting' % mul]
    if r.get('ok') and not r['reflections']:
        cav.append('no reflections: check that the cable is connected to the tee; closer than ~%.1f m a reflection merges with the edge'
                   % r['min_dist_m'])
    r['caveats'] = cav
    audit('dpos_tdr', dict(max_length_m=max_length_m, cable=cable, vf=v), r.get('verdict'))
    return r


@mcp.tool(annotations=ACT)
def dpos_ir_remote(action: str = 'list', remote: str = 'default', button: str | None = None, record: bool = False,
                   mode: str | None = None) -> dict:
    """Learning IR and 433 MHz remote (`24` item 6): button library on the PC (~/dpos-data/dpos350p/data/ir/<remote>.json; we do not write
    to the device disk). action: list — remotes and buttons; learn — store under the name button the last IR frame (protocol, address,
    command, carrier) or 433 MHz code (code, bits, T) from the analyzer screen; learn_raw — "raw": burst durations from the current CH1 recording (unknown protocol; the recording
    must contain the frame, for a carrier ≥ 5 samples per period); send — send a button from the generator output (PHYSICAL
    OUTPUT; record — self-check: in the next recording, then STOP); delete — delete a button. IR — as received:
    with or without a carrier (like a TSOP output); mode carrier / tsop / high — otherwise."""
    from . import irlib
    if action == 'list':
        out = {}
        for r in irlib.remotes():
            out[r] = {k: (v.get('protocol', v['kind']), v.get('code', v.get('address')), v.get('command', v.get('bits')),
                      v.get('carrier_khz', v.get('t_us')))
                      for k, v in irlib.load(r)['buttons'].items()}
        return dict(remotes=out, dir=irlib.lib_dir())
    if action not in ('learn', 'learn_raw', 'send', 'delete'):
        raise ToolError('action: list / learn / learn_raw / send / delete')
    if not button:
        raise ToolError('a button name is required (button)')
    try:
        lib = irlib.load(remote)
    except ValueError as e:
        raise ToolError(str(e)) from None
    if action == 'delete':
        if lib['buttons'].pop(button, None) is None:
            raise ToolError('no button %s in remote %s' % (button, remote))
        irlib.save(lib)
        return dict(deleted=button, remote=remote)
    d = need(P.CAP_GEN, 'generator')
    if action == 'learn':
        evs, _, _, _ = call(d.decode_events, 0, 4096)
        frames = [ev for ev in evs if ev[2] in (8, 20)]
        if not frames:
            raise ToolError('no IR frame / 433 MHz code on the analyzer screen (IR CH1 / OOK 433 CH1, press a button '
                            'on the remote); for unknown ones — action="learn_raw"')
        _, _, kind, _, flags, data, aux = frames[-1]
        if kind == 20:                                     # 433 MHz: code, bits, T
            b = dict(kind='ook', code='0x%X' % data, bits=aux & 0xff, t_us=aux >> 8, cut=bool(flags & 4))
            lib['buttons'][button] = b
            path = irlib.save(lib)
            return dict(learned=button, remote=remote, button=b, file=path,
                        caveat='the code is cut off by the edge of the recording — better learn it again' if flags & 4 else None)
        f = Dpos.ir_fields(data, aux, flags)
        b = dict(kind='protocol', protocol=f['protocol'], address=f['address'], command=f['command'], bits=f['bits'],
                 carrier_khz=f.get('carrier_khz', 0), toggle=data >> 11 & 1 if f['protocol'] == 'RC5' else 0,
                 raw=f['raw'], check_ok=f['check_ok'])
        lib['buttons'][button] = b
        path = irlib.save(lib)
        return dict(learned=button, remote=remote, button=b, file=path,
                    caveat=None if f['check_ok'] else 'the frame check failed — better learn it again')
    if action == 'learn_raw':
        tr = call(d.trace)
        if 'CH1' not in tr.codes:
            raise ToolError('CH1 is off')
        c = tr.codes['CH1'].astype(float)
        lo, hi = np.percentile(c, 1), np.percentile(c, 99)
        if hi - lo < 64 * 20:
            raise ToolError('no signal on CH1 (swing < 20 px): reduce V/div')
        durs, khz = irlib.envelope(c > (lo + hi) / 2, tr.fs)
        durs = irlib.split_long(durs)
        if len(durs) < 3:
            raise ToolError('no bursts in the recording — record the frame (Normal / single, timebase matching its length)')
        if len(durs) > irlib.KEY_MAX - 1:
            raise ToolError('the frame is too long: %d durations (≤ %d)' % (len(durs), irlib.KEY_MAX - 1))
        b = dict(kind='raw', carrier_khz=khz, durations_us=durs, sample_rate_hz=tr.fs)
        lib['buttons'][button] = b
        path = irlib.save(lib)
        cav = []
        if not khz:
            cav.append('no carrier in the recording (TSOP receiver output?) — sending without a carrier (idle 3 V); with a carrier — mode="carrier" (38 kHz)')
        if tr.fs < 5 * 40000 and khz:
            cav.append('too few samples per carrier period — the frequency is inaccurate')
        return dict(learned=button, remote=remote, kind='raw', carrier_khz=khz, durations=len(durs),
                    total_ms=round(sum(durs) / 1000, 2), first=durs[:6], file=path, caveats=cav)
    b = lib['buttons'].get(button)
    if not b:
        raise ToolError('no button %s in remote %s (dpos_ir_remote(action="list"))' % (button, remote))
    lead = 0
    if record:
        st = status_dict(call(d.get_status))
        lead = int(st['points_per_channel'] / st['sample_rate_hz'] * 1e6 + 10000)
    if b['kind'] == 'ook':
        r = call(d.ook_send, int(b['code'], 16), b['bits'], b['t_us'], 8, lead)
    elif b['kind'] == 'protocol':
        proto, nbits, data = Dpos.ir_data(b['protocol'], b['address'], b['command'], b.get('bits'), b.get('toggle', 0))
        m = mode or ('carrier' if b.get('carrier_khz') else 'tsop')
        r = call(d.ir_send, proto, data, nbits, b.get('carrier_khz', 0), lead, m)
    elif (mode or ('carrier' if b.get('carrier_khz') else 'tsop')) == 'carrier':
        khz = b.get('carrier_khz') or 38
        call(d.set_gen, wave=1, freq_hz=khz * 1000, duty_permille=500)
        durs = list(b['durations_us']) + [60000 if record else 2000]       # trailing "off"
        r = call(d.gen_key, durs, 0, False, False, not record, 0, lead or 2000, True, record, record, True)
        r.update(carrier_khz=khz, durations=len(durs))
    else:
        r = _raw_baseband(d, b['durations_us'], (mode or 'tsop') == 'tsop', lead)
    audit('dpos_ir_remote', dict(remote=remote, button=button, record=record), b['kind'])
    r.update(sent=button, remote=remote, kind=b['kind'])
    if record:
        r['hint'] = 'after the frame the device is in STOP: dpos_decode_read, then dpos_run_control("run")'
    return r


@mcp.tool(annotations=ACT)
def dpos_generator_key(durations_us: list[int] | None = None, method: int = 0, end_on: bool = False, irq_off: bool = False,
                       now: bool = False, off_code: int = 0, lead_us: int = 1000, park_low: bool = False,
                       stop_after: bool = False, poll_done: bool = False) -> dict:
    """EXPERIMENT (24 INSTR 6): switch the generator output on / off by a list of durations (µs: on, off, on…) — carrier
    bursts for IR. Configure the generator first (dpos_generator: 38 kHz square wave). method 0 — FPGA 0x3d (stop / start
    waveform playback), 1 — amplitude code 0x31 (off = off_code). Without now — runs on the next wait for a recording, i.e.
    ends up in the waveform (set Normal / single on CH1). end_on — leave the output on at the end. Without durations_us —
    status only (pending, runs, total_us, max_late_us — the largest switching delay). park_low (method 0) — in "off"
    put the output at the lowest sample of the period (address 0x3f; without it the output freezes at the last sample). stop_after — after
    the series STOP (the recording with it is kept). poll_done — poll the FPGA status during the series (done_seen_us). method 2 — no writes
    to the bus (timing only). method 1 with off_code 0 — output at the low level. To restore the generator —
    any dpos_generator. PHYSICAL OUTPUT."""
    d = need(P.CAP_GEN, 'generator')
    try:
        r = call(d.gen_key, durations_us or (), method, end_on, irq_off, now, off_code, lead_us, park_low, stop_after, poll_done)
    except ValueError as e:
        raise ToolError(str(e)) from None
    if durations_us:
        audit('dpos_generator_key', dict(n=len(durations_us), method=method, now=now), r['runs'])
    return r


@mcp.tool(annotations=ACT)
def dpos_generator_arb(kind: str, frequency_hz: int, duty_percent: float | None = None, pulse_us: float | None = None,
                       expression: str | None = None, levels: list[float] | None = None, interpolate: bool = False,
                       amplitude_v: float = 3.0, offset_v: float = 1.5) -> dict:
    """Arbitrary waveform generator (PHYSICAL OUTPUT): kind = pwm (duty_percent or pulse_us — e.g. a 50 Hz servo,
    1500 µs), expr (expression of phase x ∈ [0,1), numpy: sin, cos, exp, abs, sqrt, where, minimum, maximum, sign, pi, …;
    −1…1 = full swing), points (levels −1…1 — a period as steps or interpolate=true). Period frequency in whole Hz; points ≤ 2000,
    point rate ≤ 125 MHz (PWM duty in steps of 1/N, the actual one is in the reply). Swing / offset: output = offset ± A/2.
    If a probe needs to be moved — tell the user."""
    need(P.CAP_GEN, 'generator')
    k = kind.lower()
    try:
        if k == 'pwm':
            lv, freq, info = awg.pwm(frequency_hz, duty_percent, pulse_us)
        elif k == 'expr':
            if not expression:
                raise ValueError('expression is required')
            lv, freq, info = awg.expr(frequency_hz, expression)
        elif k == 'points':
            if not levels:
                raise ValueError('levels are required')
            lv, freq, info = awg.points(frequency_hz, levels, interpolate)
        else:
            raise ValueError('kind: pwm, expr, points')
    except (ValueError, SyntaxError, NameError, TypeError) as e:
        raise ToolError(str(e)) from None
    g = gen_arb(dev(), freq, lv, amplitude_v, offset_v)
    audit('dpos_generator_arb', dict(kind=k, frequency_hz=frequency_hz), info)
    return dict(gen_dict(g), arb=info, caveat='any change of the generator (its menu on the device, dpos_generator) restores the normal waveform')


def gen_arb(d, freq, levels, amplitude_v, offset_v):
    """Custom generator waveform. SET_GEN (full reconfiguration by the firmware) — only if the swing / offset / waveform type differ,
    and with a pause before loading the waveform: on the device on 2026-10-25 at the same frequency the waveform did not take after SET_GEN (square wave)."""
    want = dict(wave=1, ampl_mV=int(round(amplitude_v * 1000)), offset_mV=int(round(offset_v * 1000)))
    cur = call(d.get_gen)
    if (cur.wave, cur.ampl_mV, cur.offset_mV) != (want['wave'], want['ampl_mV'], want['offset_mV']):
        call(d.set_gen, **want)
        time.sleep(0.3)
    return call(d.set_gen_arb, freq, levels)


def gen_dict(g):
    return dict(wave=GEN_WAVES[g.wave] if g.wave < len(GEN_WAVES) else g.wave, enabled=bool(g.enabled),
                frequency_hz=g.freq_hz, amplitude_v=g.ampl_mV / 1000, offset_v=g.offset_mV / 1000,
                duty_percent=g.duty_permille / 10, caveat='amplitude — peak-to-peak (Vpp), frequency in Hz: verified on the device 2026-10-25 (2 V, 10 kHz → 2.06 Vpp, 10 001 Hz)')


# ---------------- tier 4 ----------------
if os.environ.get('DPOS_MCP_ENABLE_RAW') == '1':
    @mcp.tool(annotations=RO)
    def dpos_mem_read(address: str, length: int = 256) -> dict:
        """(debug) Read DRAM 0x40000000..0x44000000 → hex. For live reverse engineering of the firmware."""
        a = int(address, 0)
        data = call(dev().mem_read, a, min(length, 65536))
        audit('dpos_mem_read', dict(address=hex(a), length=length), len(data))
        return dict(address=hex(a), hex=data.hex())


def main():
    mcp.run()


if __name__ == '__main__':
    main()
