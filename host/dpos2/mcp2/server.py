"""MCP oscilloscope v2 (docs/51 stage 1.9) for the bare DPOS350P app: tools built from the GET_CAPS capability description.

    DPOS_SCOPE_PORT=usb2 | wifi | wifi:IP | tcp:IP:PORT   control (usb2 — P3 data over USB too, received in C)
    DPOS_SCOPE_DATA=~/dpos-data/dpos350p/scope                     records and exports (subdirectory by date)
    DPOS2_ESP, DPOS2_UDP_PORT, DPOS2_PC_IP                 as in dpos2.mcp_server (Wi-Fi only)
    python -m dpos2.mcp2.server

Modes and settings the device does not describe in GET_CAPS are refused with a reason. Records — .npy + .json side by side
(record description, GET_CAL calibration, capability description, state) — conversion to volts without the device.
"""
import datetime
import functools
import json
import os
import time
import traceback

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp_types import ToolAnnotations

from dposlib.client import DposError, LinkError
from . import caps as C
from . import records as R
from .device import Device
from .. import usbrec

# Repeating a record name while its .dps2 is still being converted in the background: refused at once. Waiting (PEND_WAIT_S in usbrec, 30 s) would run under
# D.lock and hold the whole device (SEC-T-019). DPOS_PEND_WAIT_S — bring the wait back.
usbrec.PEND_WAIT_S = float(os.environ.get('DPOS_PEND_WAIT_S', '0'))

INSTRUCTIONS = """FNIRSI DPOS350P, own app (protocol v2): the MCP oscilloscope is built from the device's capability description.
Order: scope_status (battery, what the app can do) → settings (scope_channel/timebase/trigger, if present) → record
(scope_record — P3 stream; scope_frame/deep/accum — P1/P2/P4, if present) → scope_view in parts → scope_spectrum,
scope_export. App with the FAST design (scope_design): scope_channel/timebase/trigger → scope_series_arm → scope_series_stat →
scope_series_read → scope_series_view; on a "design X required" refusal the server tries DESIGN_SWITCH itself (R-5). What the device cannot do — the tool refuses with a reason: do not work around it.
Volts are computed only with the device calibration and a known probe (1X/10X/100X is set by the user, the device does not know it):
otherwise the values are codes, call them that. Large arrays are not transferred — view the record in chunks. Battery ≤ 2/10 — do not start long
records. Relay the caveats from the replies."""

RO = ToolAnnotations(readOnlyHint=True, destructiveHint=False, idempotentHint=True, openWorldHint=False)
ACT = ToolAnnotations(readOnlyHint=False, destructiveHint=False, idempotentHint=False, openWorldHint=False)
MAX_SECONDS = 3600

mcp = MCPServer('dpos-scope', instructions=INSTRUCTIONS)
D = Device()


from ..usbrec import Deferred  # noqa: E402


def tool(**kw):
    register = mcp.tool(**kw)

    def deco(fn):
        @functools.wraps(fn)
        def wrapper(*a, **k):
            try:
                with D.lock:
                    res = fn(*a, **k)
                if isinstance(res, Deferred):
                    res = res.fn()                # lock released: the device is free, STREAM_CLOSE/rx_stop already done
                return res
            except ToolError:
                raise
            except (C.CapsError, R.RecordError) as e:
                raise ToolError(str(e)) from None
            except DposError as e:
                raise ToolError('the device answered with an error: %s' % e) from None
            except (LinkError, ConnectionError, OSError) as e:
                D.drop()
                raise ToolError('no link to the device: %s (is the app running? cable/Wi-Fi? DPOS_SCOPE_PORT=%s)'
                                % (e, D.spec)) from None
            except Exception as e:
                where = traceback.extract_tb(e.__traceback__)[-1]
                raise ToolError('%s: %s (%s:%d)' % (type(e).__name__, e, os.path.basename(where.filename),
                                                    where.lineno)) from e
        return register(wrapper)
    return deco


def data_dir(sub=''):
    d = os.path.join(os.path.expanduser(os.environ.get('DPOS_SCOPE_DATA', '~/dpos-data/dpos350p/scope')),
                     datetime.date.today().strftime('%Y%m%d'), sub)
    os.makedirs(d, exist_ok=True)
    return d


def _clean(d):
    return {k: v for k, v in d.items() if v is not None}


def _battery_ok(st):
    if st['battery_guard'] == 'streams_stopped':
        raise ToolError('battery: %s' % st['battery_text'])


# ---------------- state ----------------
@tool(annotations=RO)
def scope_status() -> dict:
    """Device state: app (build, protocol), battery (level 0…10 and protection: at 1/10 streams are stopped),
    what the app can do per the capability description (P1–P4 modes, settings, stream sources and codecs)."""
    d = D.open()
    i = D.info
    st = D.status()
    caps = D.get_caps()
    out = dict(port=D.spec, app=dict(build=i.plugin_build.rstrip(b'\0').decode('ascii', 'replace'),
                                     protocol='%d.%d' % (i.proto_major, i.proto_minor)),
               battery=dict(level=st['battery_level'], of=10, guard=st['battery_guard'], text=st['battery_text']),
               uptime_s=st['uptime_s'], fpga_arm=D.arm, settings_seq=st.get('settings_seq'), running=st.get('running'),
               sample_rate=st.get('sample_rate'), esp_temp_c=st.get('esp_temp_c'), capabilities=C.describe(caps))
    try:
        out['link_stats'] = d.link_stats()
    except (DposError, AttributeError):
        pass
    out['caveats'] = st['caveats'] + (['the app does not answer GET_CAPS: capabilities — fallback description from GET_INFO']
                                      if caps.get('fallback') else [])
    return out


_EV_LAST = {}                                          # number of the last received event (between scope_events calls)


@tool(annotations=RO)
def scope_events(wait_s: float = 0.5) -> dict:
    """Device events (docs/45 §0.5) since the previous call: P1 frame ready, segment trigger, P2 record finished, P4,
    settings change (by another controller too), battery. Waits wait_s s (≤ 10). Skipped numbers — events lost: see
    scope_status / *_STAT."""
    from .events import parse_event
    ev = D.open().poll_events(max(0.0, min(float(wait_s), 10.0)))
    out = [dict(parse_event(code, p), pc_time=round(t, 3)) for t, code, p in ev]
    nums = [e['number'] for e in out if 'number' in e]
    lost = sum(b - a - 1 for a, b in zip(nums, nums[1:]) if b > a + 1)
    gen = getattr(D, 'gen', 0)
    if _EV_LAST.get('gen') != gen:                     # reconnection (D.drop): events between the reset and the new connection are not sent
        _EV_LAST.clear()
        _EV_LAST['gen'] = gen
    prev = _EV_LAST.get('n')                           # losses between calls: events that passed while the PC was not reading
    lost_before = max(0, nums[0] - prev - 1) if nums and prev is not None and nums[0] > prev else 0
    if nums:
        _EV_LAST['n'] = nums[-1]
    return dict(events=out[-200:], count=len(out), lost_between=lost, lost_since_prev_call=lost_before,
                lost_total=lost + lost_before,
                caveats=['events arrive only while the PC reads the channel; old ones (before connecting) are not sent',
                         'lost_between — skipped numbers inside the reply, lost_since_prev_call — between the previous call and '
                         'the first event of this one (while recording a stream the PC does not read events: compare their count with the '
                         'record gaps, state — scope_status / *_STAT)'])


@tool(annotations=RO)
def scope_caps(refresh: bool = False, raw: bool = False) -> dict:
    """Device capability description (GET_CAPS): modes, settings, commands and their parameters. raw — whole, as from the device."""
    caps = D.get_caps(refresh)
    out = dict(summary=C.describe(caps))
    if raw:
        out['caps'] = caps
    else:
        out['commands'] = {n: dict(params=[f['name'] for f in d.get('params', [])], doc=d.get('doc'))
                           for n, d in (caps.get('commands') or {}).items()}
    return out


@tool(annotations=ACT)
def scope_command(name: str, params: dict | None = None) -> dict:
    """Any command from the capability description by name (scope_caps → commands): params — per its description, range
    checks on the PC per GET_CAPS. For commands that have their own tool, prefer that tool."""
    return dict(command=name, reply=D.run(name, params or {}))


# ---------------- settings ----------------
def _setting(key, params):
    name = C.SETTINGS[key]
    return dict(command=name, sent=params, reply=D.run(name, params))


@tool(annotations=ACT)
def scope_channel(ch: int, enabled: bool | None = None, vdiv_mV: float | None = None, probe: int | None = None,
                  coupling: str | None = None, bw_MHz: int | None = None, offset_codes: int | None = None,
                  duty: int | None = None, offset_uv: int | None = None, expect_seq: int | None = None) -> dict:
    """Input (CH_SET): channel 1/2, on, V/div (mV/div with a 1X probe), probe 1/10/100 (SET BY THE USER — the device cannot see the switch
    on the probe; do not guess, ask), coupling dc/ac, bandwidth (MHz), position (offset_codes — codes from the middle,
    duty — PWM directly, or offset_uv — microvolts at the input). Only the given fields change. expect_seq — the settings_seq the PC saw last:
    if another controller has changed something meanwhile — E_CONFLICT refusal. Allowed values — from GET_CAPS.
    Relays switch no more than 5 times per second (the device keeps the pause itself; ready_in_ms in the reply)."""
    p = _clean(dict(ch=ch, enabled=None if enabled is None else int(enabled), vdiv_mV=vdiv_mV, probe=probe,
                    coupling=coupling, bw_MHz=bw_MHz, offset_codes=offset_codes, duty=duty, offset_uv=offset_uv,
                    expect_seq=expect_seq))
    return _setting('channel', p)


@tool(annotations=ACT)
def scope_timebase(rate_ksps: int | None = None, chmode: str | None = None,
                   expect_seq: int | None = None) -> dict:
    """Timebase (TB_SET): sample rate in kS/s — any within the GET_CAPS clock.rate_ksps range (800000…1000000, step 1;
    950000 by default after start; with two channels — half per channel), channel mode both / ch1 / ch2. What is not set
    does not change. Above 1000000 is not supported (data unreliable).
    clk0_hz in the reply — the actual synthesizer clock. The rate can be changed only while no streams or records are running.
    Rate reduction and bit depth — from stage 1.6."""
    caps = D.get_caps()
    warn = C.check_rate(caps, rate_ksps)
    p = _clean(dict(rate_ksps=rate_ksps, chmode=chmode, expect_seq=expect_seq))
    out = _setting('timebase', p)
    if warn:
        out['caveats'] = warn
    return out


@tool(annotations=ACT)
def scope_trigger(type: str | None = None, source: str | None = None, mode: str | None = None,
                  params: dict | None = None) -> dict:
    """Trigger (TRIG_SET, docs/45 §0.3a): type (edge, window, pulse, runt, timeout, slope, logic, sequence — whatever is in
    GET_CAPS), source CH1/CH2, mode auto/normal/single; the rest (levels, polarity, times, hysteresis, position,
    delay) — params per the command description in scope_caps (condition A — a_level, a_hyst, …; A→B: seq='A->B' and b_*)."""
    p = dict(params or {})
    d = C.command(D.get_caps(), 'TRIG_SET')
    names = set(C.user_params(d))
    for k, v in _clean(dict(type=type, source=source, mode=mode)).items():   # core condition A: a_type, a_source (docs/53 §6)
        p[k if k in names else 'a_' + k] = v
    return _setting('trigger', p)


@tool(annotations=ACT)
def scope_trigger_force() -> dict:
    """Manual trigger (TRIG_FORCE)."""
    return _setting('trigger_force', {})


@tool(annotations=RO)
def scope_trigger_stat() -> dict:
    """Trigger state (TRIG_STAT): armed/triggered, counter, time and fractional part of the last trigger."""
    return _setting('trigger_stat', {})


@tool(annotations=RO)
def scope_measure() -> dict:
    """Measurements from the FPGA for the last frame (MEAS_READ): min, max, mean, RMS, edges, period — in codes."""
    return _setting('measure', {})


# ---------------- modes P1, P2, P4 ----------------
def _mode(mode, first_cmd, params, then=None):
    ok, why = C.has_mode(D.get_caps(), mode)
    if not ok:
        raise ToolError(why)
    _battery_ok(D.status())
    out = dict(mode=mode, command=first_cmd, reply=D.run(first_cmd, params or {}))
    if then and not C.command(D.get_caps(), then).get('params'):
        out['stat'] = D.run(then, {})
    out['caveats'] = ['uploading the data of mode %s to a file — per the read command description in GET_CAPS (scope_command); '
                      'reception in MCP will be added together with it on the device' % mode]
    return out


@tool(annotations=ACT)
def scope_frame(params: dict | None = None) -> dict:
    """P1 "frame from the FPGA" (FRAME_ARM): maximum rate, frame in FPGA memory, pre/post trigger, segments.
    params — per the FRAME_ARM description in scope_caps (length, N segments, …)."""
    return _mode('P1', 'FRAME_ARM', params, 'FRAME_STAT')


@tool(annotations=ACT)
def scope_deep(params: dict | None = None) -> dict:
    """P2 "deep record into processor memory" (DEEP_START): size, pre-trigger, codec — params per the description."""
    return _mode('P2', 'DEEP_START', params, 'DEEP_STAT')


@tool(annotations=ACT)
def scope_accum(params: dict | None = None) -> dict:
    """P4 "averaging / equivalent-time sampling" (ACCUM_START): number of runs, length, ET flag — params per the description."""
    return _mode('P4', 'ACCUM_START', params, 'ACCUM_STAT')


# ---------------- P3: stream to a file ----------------
def _finish_json(out, extra):
    p = out + '.json'
    m = json.load(open(p)) if os.path.exists(p) else {}
    m.update(extra)                                   # calibration, capability description, state — the file is self-contained
    with open(p, 'w') as f:
        json.dump(m, f, ensure_ascii=False, indent=1)
    return m


@tool(annotations=ACT)
def scope_record(seconds: float | None = None, samples: int | None = None, source: str = 'csi', codec: str = 'raw',
                 bits: int = 8, order: int = 1, mid: int = 128, csi_mode: int | None = None, csi_lines: int = 0,
                 synth_amp: int = 100, synth_noise: int = 3, synth_period: int = 100,
                 buffer_address: str | None = None, buffer_length: int | None = None,
                 rate_kBps: int = 0, name: str | None = None, npy: bool = True) -> dict:
    """P3 — continuous stream to a .npy + .json file (with calibration and capability description). source — from GET_CAPS:
    csi (ADC via the FPGA; csi_mode — FPGA stream mode, reg. 0x7E: 0x81 ADC by default, 0x83 counter; csi_lines — lines per frame, 0 = 768),
    synth (sine on the device), buffer (bytes from RAM), pattern (u32 counter, link check). codec raw | rice (processor,
    buffer/synth) | rice-fpga (FPGA, csi): bits B 4…8, order 0…2, mid. seconds — then STREAM_CLOSE; samples — for synth.
    Over USB (usb2) reception in C; over Wi-Fi — only pattern/buffer/synth. npy=False (usb2 only) — without conversion to .npy and without
    parsing .dps2: the result from the stream statistics, the battery is read right after the stream closes (battery_after). → summary and file paths."""
    caps = D.get_caps()
    ok, why = C.has_mode(caps, 'P3')
    if not ok:
        raise ToolError(why)
    p3 = caps['modes']['P3']
    if source not in p3.get('sources', []):
        raise ToolError('source %s: the device supports %s' % (source, ', '.join(p3.get('sources', []))))
    if codec not in p3.get('codecs', []):
        raise ToolError('codec %s: the device supports %s' % (codec, ', '.join(p3.get('codecs', []))))
    if (codec == 'rice-fpga') != (source == 'csi' and codec != 'raw'):
        raise ToolError('rice-fpga — only for source=csi; rice — only buffer/synth')
    if codec == 'rice' and source == 'pattern':
        raise ToolError('rice is not applicable to pattern (u32 counter)')
    if codec != 'raw' and not (4 <= bits <= 8 and order in (0, 1, 2)):
        raise ToolError('Rice: bits 4…8, order 0…2')
    if source == 'csi' and csi_mode is None:
        csi_mode = 0x81                                  # ADC (as scope_stream / scope_deep_record); 0x83 — FPGA counter
    if seconds is not None and not 0 < seconds <= MAX_SECONDS:
        raise ToolError('seconds: 0…%d' % MAX_SECONDS)
    st = D.status()
    _battery_ok(st)
    cav = list(st['caveats'][1:])
    if st['battery_level'] <= 2 and (seconds or 0) > 60:
        raise ToolError('battery %d/10: not starting a record longer than a minute — put it on charge' % st['battery_level'])
    if source == 'buffer':
        if not buffer_address or not buffer_length:
            raise ToolError('buffer: buffer_address and buffer_length are needed (DRAM 0x40000000…0x44000000)')
        arg0, arg1 = int(buffer_address, 0), int(buffer_length)
    elif source == 'synth':
        from .. import proto2 as P2
        arg0, arg1 = int(samples or 0), P2.synth_arg(synth_amp, synth_noise, synth_period)
    elif source == 'csi':
        arg0, arg1 = int(csi_mode), int(csi_lines)
    else:
        arg0, arg1 = int(samples or 0) * 4, 0
    if not seconds and not (source in ('buffer',) or samples):
        seconds = 10.0
    out = os.path.join(data_dir(), name or time.strftime('rec_%H%M%S_') + source + ('' if codec == 'raw' else '_' + codec))
    cal = D.get_cal()
    if cal.get('data'):                                # calibration file — next to the record (self-contained, docs/41 §5a)
        with open(out + '.cal', 'wb') as f:
            f.write(cal['data'])
        cal = dict(state=cal['state'], id=cal['id'], file=os.path.basename(out) + '.cal')
    extra = dict(calibration=cal, settings=D.settings(), caps=caps, status_before=st, tool='dpos2.mcp2.scope_record',
                 request=dict(source=source, codec=codec, bits=bits, order=order, mid=mid, seconds=seconds,
                              samples=samples, arg0=arg0, arg1=arg1, rate_kBps=rate_kBps))
    if 'error' in cal:
        cav.append('no calibration (%s): values are codes' % cal['error'])

    def _record_tail(summary):
        if summary.get('partial'):                       # .npy not ready in time: .dps2 intact, conversion separately (rk/d2u_to_npy)
            summary.update(n_samples=None, sample_rate=None, bits=None, description=None)
            cav.append('CONVERSION TO .npy NOT FINISHED: %s. Raw stream — %s' % (summary['partial_reason'], summary.get('dps2')))
        else:
            rec = R.Record(out)
            summary.update(n_samples=rec.n, sample_rate=rec.fs, bits=rec.bits, description=rec.desc)
            if not rec.fs:
                cav.append('no sample rate in the description: time in samples only')
        if source == 'pattern':
            cav.append('pattern — a test counter, not a signal')
        if codec != 'raw' and bits < 8:
            cav.append('B = %d < 8: codes are quantised' % bits)
        summary['caveats'] = cav
        summary['next'] = ('scope_view(file=%r) — a record chunk; scope_spectrum, scope_export' % os.path.basename(out)
                           if not summary.get('partial') else 'record incomplete: no .npy, see caveats')
        return summary

    if D.spec == 'usb2':
        from .. import usbrec
        cid = C.STREAM_CODECS[codec]
        cb = (cid | order << 2 | bits << 4) if cid else 0
        got = usbrec.record_capture(D.open(), usbrec.open_payload(1, C.STREAM_SOURCES[source], cb, arg0, arg1,
                                                                  mid if cid else None, rate_kBps), seconds or 0, out,
                                    quiet=True)
        if not npy:                                      # battery — right after the stream closes, still under D.lock (item 19)
            try:
                try:
                    sb = D.status()
                    batt = dict(level=sb['battery_level'], guard=sb['battery_guard'], t=time.time())
                except Exception as e:                   # noqa: BLE001 — do not lose the record summary; the bench reads it itself
                    batt = dict(level=None, error=str(e))
            except BaseException:                        # Ctrl-C/step timeout before Deferred: do not leave the .dps2 path busy
                usbrec._pend_del(out + '.dps2')
                raise

            def fin_raw():
                res = got.stream_summary()
                _finish_json(out, extra)
                rcv = res['receive']
                s = dict(npy=None, dps2=res['dps2'], json=out + '.json', samples=None, n_samples=None, gaps=res['gaps'],
                         receive=dict(MBps=rcv['MBps'], bad_crc=rcv.get('bad_crc'), seq_gaps=rcv.get('seq_gaps'),
                                      blocks=rcv.get('blocks'), bytes_in=rcv.get('bytes_in')),
                         closed_by_core=res['closed_by_core'], end_seen=res.get('end_seen'), phases=res['phases'], wall_seconds=res['wall_seconds'],
                         battery_after=batt, caveats=cav + ['no conversion to .npy (npy=False): raw stream — %s' % res['dps2']],
                         next='raw .dps2 stream: convert separately (rk/d2u_to_npy) if needed')
                return s
            return Deferred(fin_raw)

        def fin():                                       # outside D.lock: conversion to .npy with a time budget (T-019)
            res = got.finish(usbrec.convert_budget())
            _finish_json(out, extra)
            s = dict(npy=res['npy'], json=out + '.json', samples=res['samples'], gaps=len(res['gaps']),
                     receive=dict(MBps=res['receive']['MBps'], bad_crc=res['receive']['bad_crc'],
                                  seq_gaps=res['receive']['seq_gaps']), convert=res['convert'],
                     wall_seconds=res['wall_seconds'], phases=res['phases'])
            if res.get('partial'):
                s.update(partial=True, partial_reason=res['partial_reason'], dps2=res['dps2'])
            return _record_tail(s)
        return Deferred(fin)
    else:
        if not npy:
            raise ToolError('npy=False — USB only (usb2)')
        if source == 'csi' or codec == 'rice-fpga':
            raise ToolError('the CSI stream is not received over Wi-Fi yet (decision: large streams go over USB); DPOS_SCOPE_PORT=usb2')
        from .. import proto2 as P2
        from ..mcp_server import esp_host
        from ..stream_cli import record, record_native
        from .. import usbnative
        if usbnative.available():                       # reception in C (dps2udp.c); Python only controls
            record = record_native
        kw = dict(codec=P2.CODEC_RICE, rice_bits=bits, order=order, mid=mid) if codec == 'rice' else {}
        dev = D.open()
        try:
            res = record(dev, esp_host(), out, duration=seconds or 0,
                         total_bytes=arg0 if source == 'pattern' else 0, source=C.STREAM_SOURCES[source],
                         rate_kBps=rate_kBps, buffer=(arg0, arg1) if source == 'buffer' else None,
                         udp_port=int(os.environ.get('DPOS2_UDP_PORT', '5003')), get_cal=False, quiet=True,
                         pc_ip=os.environ.get('DPOS2_PC_IP') or None, synth=(synth_amp, synth_noise, synth_period),
                         samples=arg0 if source == 'synth' else 0, **kw)
        except BaseException:                         # break/Ctrl-C/error: do not leave the stream open on the device (SEC-T-003)
            from .. import usbrec as _ur
            _ur._close_quiet(dev, 1)                  # id 1 — as in open_stream() by default
            raise
        _finish_json(out, extra)
        return _record_tail(dict(res))


# ---------------- records on the PC ----------------
@tool(annotations=RO)
def scope_view(file: str, start: int | None = None, stop: int | None = None, t0: float | None = None,
               t1: float | None = None, points: int = 200, units: str = 'auto') -> dict:
    """Record chunk: [start, stop) in samples (or t0…t1 in seconds with a known rate) → min/max up to points points
    per channel, statistics, gaps. units: auto (volts if there is calibration and a probe, otherwise codes), volts, codes.
    file — path to .npy/.json or the name of today's record. View a long record in parts."""
    return R.view(R.resolve(file, data_dir()), start, stop, t0, t1, points, units)


@tool(annotations=ACT)
def scope_export(file: str, format: str = 'csv', start: int | None = None, stop: int | None = None,
                 t0: float | None = None, t1: float | None = None, units: str = 'auto') -> dict:
    """Export of a record chunk: csv (time, channels), wav (16-bit PCM), sigrok (.sr for PulseView, float32).
    Limit — 20 M samples per chunk. → path to the file next to the record."""
    rec = R.resolve(file, data_dir())
    ext = {'csv': '.csv', 'wav': '.wav', 'sigrok': '.sr'}.get(format)
    if not ext:
        raise ToolError('format: csv, wav or sigrok')
    s, e = rec.rng(start, stop, t0, t1)
    path = '%s_%d_%d%s' % (rec.base, s, e, ext)
    return R.export(rec, format, path, s, e, units=units)


@tool(annotations=RO)
def scope_spectrum(file: str, channel: int = 1, start: int | None = None, stop: int | None = None,
                   t0: float | None = None, t1: float | None = None, units: str = 'auto', max_peaks: int = 10) -> dict:
    """Spectrum of a record chunk on the PC (Hann, up to 4 M samples): fundamental, harmonics, THD, SNR, SINAD, ENOB, peaks.
    Full spectrum — in .npz next to the record."""
    rec = R.resolve(file, data_dir())
    s, e = rec.rng(start, stop, t0, t1)
    return R.spectrum(rec, channel - 1, s, e, units=units, max_peaks=max_peaks,
                      out_npz='%s_spec_%d_%d.npz' % (rec.base, s, e))


# ---------------- P1: frame from the FPGA (docs/56; mcp2/p1.py) ----------------
from . import p1 as _p1  # noqa: E402

_p1.register(tool, D, data_dir, RO, ACT, ToolError)

from . import et as _et  # noqa: E402

_et.register(tool, data_dir, RO, ToolError)   # ET and averaging by precise time on the PC (docs/59)


# ---------------- record analysis on the PC: measurements, trends, frequency response, decoders, report (docs/60; mcp2/analysis_*.py) ----------------
from . import analysis_tools as _an  # noqa: E402

_an.register(tool, data_dir, RO)


# ---------------- P2, P3 with stream control, P4, record chunk by time (mcp2/modes.py) ----------------
from . import modes as _modes  # noqa: E402

_modes.register(tool, D, data_dir, RO, ACT, ToolError)


# ---------------- CAPTURE + MEAS_READ (docs/53 §7; mcp2/capture.py) ----------------
from . import capture as _cap  # noqa: E402

_cap.register(tool, D, data_dir, RO, ACT, ToolError)


# ---------------- FAST design of the C1TEST test app: frame series, view, design (mcp2/fast.py; P-10) ----------------
from . import fast as _fast  # noqa: E402

_fast.register(tool, D, data_dir, RO, ACT, ToolError)


def main():
    mcp.run()


if __name__ == '__main__':
    main()
