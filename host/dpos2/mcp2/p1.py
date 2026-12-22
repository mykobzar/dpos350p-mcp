"""P1 "frame from the FPGA" on the PC (docs/56, core fw/core/p1frame.c): FRAME_ARM/STAT/READ/STOP commands, reply parsing,
segment reception (MEM_READ in chunks or a FRAME_READ stream over USB received in C), assembling the lanes into one 950 MS/s series,
volts from the device calibration file (calfile.py), writing NAME.npz + NAME.json (+ NAME.cal) — self-contained (docs/41 §5b).

No MCP dependencies: used by the MCP tools (register()) and tools/p1_test.py (bench)."""
import json
import os
import struct
import time

import numpy as np

FRAME_ARM, FRAME_STAT, FRAME_READ, FRAME_STOP = 0x0200, 0x0201, 0x0202, 0x0203
MEM_READ = 0x0F10
LANES, LANE_SAMP, STRIDE = 8, 6140, 6144
SEG_BYTES = LANES * STRIDE
TICK_HZ = 24_000_000                      # segment timestamp: the processor's 24 MHz counter (docs/56 §1)
ORDER = [1, 4, 0, 7, 3, 6, 2, 5]          # time order of the lanes at 950 MS/s (host/dposlib/scope8.py, `36` §33)
STATES = {0: 'idle', 1: 'armed', 2: 'reading', 3: 'ready', 4: 'timeout', 5: 'error', 6: 'stopped'}
TRIG_MODES = {0: 'auto', 1: 'normal', 2: 'single'}
BACKENDS = {0: 'none', 1: 'scope8', 2: 'scope9'}

ARM_REQ = struct.Struct('<IHHII')
ARM_REP = struct.Struct('<IIHBBIII')
STAT_HDR = struct.Struct('<IBBHHBBIIIIIIHH')
SEG = struct.Struct('<HBBHHIIBBHiII')
READ_REQ = struct.Struct('<BBHHH')
assert ARM_REQ.size == 16 and ARM_REP.size == 24 and STAT_HDR.size == 40 and SEG.size == 32 and READ_REQ.size == 8


SF_PLACE, SF_RISE, SF_FALL = 0x08, 0x10, 0x20     # FRAME_STAT, segment flags (docs/56 §1e)
SF_LCAL = 0x40                                    # the position was searched by codes with lane correction (/cal buscorr/lanes, T-055)


class P1Error(RuntimeError):
    pass


# ---------- format (docs/56 §2) ----------
def pack_arm(length=0, segments=1, measure=True, timeout_ms=2000, offset=0):
    return ARM_REQ.pack(length, segments, 0 if measure else 1, timeout_ms, offset)


def parse_arm(b):
    fid, ns, nseg, be, tm, sb, addr, pre = ARM_REP.unpack_from(b)
    return dict(id=fid, samples=ns, segments=nseg, backend=BACKENDS.get(be, be), trig_mode=TRIG_MODES.get(tm, tm),
                seg_bytes=sb, addr=addr, pre_samples_nominal=pre)


def parse_seg(b, off=0):
    no, hit, tpos, trel, fl, tlo, thi, vmin, vmax, edges, mean, rms, per = SEG.unpack_from(b, off)
    ticks = tlo | thi << 32
    d = dict(no=no, triggered=bool(hit), trigger_sample=trel * 16 + tpos, time_s=ticks / TICK_HZ, ticks=ticks,
             time_source='cpu_poll' if fl & 1 else 'fpga')
    # T-049: trigger position flags (scope8). The old core does not set the high bits → place_checked False, timestamp = raw.
    corr = (fl >> 8) & 0xFF
    corr = corr - 256 if corr > 127 else corr
    d.update(flags=fl, place_checked=bool(fl & SF_PLACE), rise=bool(fl & SF_RISE), fall=bool(fl & SF_FALL),
             place_lanes_corrected=bool(fl & SF_LCAL),
             label=trel * 16 + tpos + corr if fl & SF_RISE else -1, label_corr=corr)   # label −1: no refined timestamp (fall / no rise / old core)
    if fl & 6:
        d['meas'] = dict(source='fpga' if fl & 4 else 'cpu', min=vmin, max=vmax, mean=mean / 256, rms=rms / 256, edges=edges,
                         period_samples=per / 256 if per else None)
    return d


def parse_stat(b):
    (fid, st, be, done, nseg, tm, err, ns, sb, addr, el, rd, rr, first, cnt) = STAT_HDR.unpack_from(b)
    segs = [parse_seg(b, STAT_HDR.size + SEG.size * i) for i in range(cnt) if STAT_HDR.size + SEG.size * (i + 1) <= len(b)]
    return dict(id=fid, state=STATES.get(st, st), backend=BACKENDS.get(be, be), done=done, segments=nseg,
                trig_mode=TRIG_MODES.get(tm, tm), error=err, samples=ns, seg_bytes=sb, addr=addr, elapsed_us=el,
                read_us_last=rd, rearms=rr & 0xFFFF, lane_error=rr >> 16, first=first, count=cnt, seg=segs)


def pack_read(stream_id=1, transport=2, first=0, count=0):
    return READ_REQ.pack(stream_id, transport, first, count, 0)


# ---------- lanes → series, volts ----------
def lanes_from_bytes(raw, nseg):
    a = np.frombuffer(raw, np.uint8)[:nseg * SEG_BYTES]
    return a.reshape(nseg, LANES, STRIDE)[:, :, :LANE_SAMP]


def merge_info(cal):
    """Lane shifts, midpoints and spans for assembling the series: from the calibration file note (calfile.from_records 'merge')."""
    if cal is None:
        return None
    from .. import calfile as CF
    note = cal.find(CF.T_NOTE) or {}
    return note.get('merge')


def lane_corrected(cal, rate_hz=None):
    """The lane correction the core applies in P4 and when searching the P1 timestamp (`cal.c` cal_lane8_build; T-055): dict(tab, cyc, used)
    from `CalFile.lane_table` or None (the file has no buscorr / lanes sections — then the series is assembled the old way)."""
    if cal is None:
        return None
    return cal.lane_table(int(rate_hz or 950_000_000))


def merge(lanes, cal=None, rate_hz=None):
    """(N, 8, 6140) codes → (N, M) float32 in full-rate codes: nonlinearity correction per lane and parity (if the calibration
    file has a lut section for this rate), lane alignment (cycles, mid, amps from the calibration), ORDER order.
    Without calibration — order and integer codes (the lane seam is visible; the caveats say so).
    A file with buscorr / lanes sections (T-055) — the same table as in the core (`lane_corrected`): lane codes by its table and
    index parity, lane shift by cycles of its samples; the series then matches what P4 sums, bit for bit."""
    from .. import calfile as CF
    lc = lane_corrected(cal, rate_hz)
    if lc is not None:
        L = LANE_SAMP - 64
        out = np.zeros((lanes.shape[0], L * LANES), np.float32)
        for i, l in enumerate(lc['ord']):
            s = 52 - int(lc['cyc'][l])
            idx = np.arange(s, s + L)
            out[:, i::LANES] = lc['tab'][l][idx & 1, lanes[:, l, s:s + L]] / float(1 << lc['q'])   # code × 16 → code
        return out
    y = lanes.astype(np.float32)
    lut = cal.find(CF.T_LUT, rate_hz) if cal is not None else None
    if lut is not None:
        c = lanes.astype(np.int64)
        for l in range(LANES):
            for p in (0, 1):
                y[:, l, p::2] += lut['corr'][l][p ^ lut['flip']][c[:, l, p::2]]
    mi = merge_info(cal)
    k = mi.get('cycles') if mi else [0] * LANES
    mid = np.array(mi['mid']) if mi and mi.get('mid') else None
    amp = np.array(mi['amps']) if mi and mi.get('amps') else None
    L = LANE_SAMP - 64
    out = np.zeros((lanes.shape[0], L * LANES), np.float32)
    for i, l in enumerate(ORDER):
        s = 52 - int(k[l])
        v = y[:, l, s:s + L]
        if mid is not None and amp is not None:
            v = (v - mid[l]) * amp.mean() / amp[l] + 128
        out[:, i::LANES] = v
    return out


def to_volts(codes, cal, channel, vdiv_idx, pwm, probe):
    from .. import calfile as CF
    return CF.volts(codes, cal, channel=channel, vdiv_idx=vdiv_idx, pwm=pwm, probe=probe)


# ---------- device ----------
def supported(dev):
    """Whether the app has P1: FRAME_STAT answers (E_UNKNOWN_CMD → no). → (yes, text)."""
    from dposlib.client import DposError
    try:
        dev.request(FRAME_STAT, b'')
        return True, ''
    except DposError as e:
        return False, 'the app on the device has no P1: FRAME_STAT → %s' % e


def arm(dev, segments=1, measure=True, timeout_ms=2000, offset=0):
    return parse_arm(dev.request(FRAME_ARM, pack_arm(0, segments, measure, timeout_ms, offset)))


def stat(dev, first=0, count=0xFFFF):
    return parse_stat(dev.request(FRAME_STAT, struct.pack('<HH', first, count)))


def wait(dev, timeout_s, poll_s=0.02, progress=None):
    """Wait for the end of the series (done / timeout / error / stopped). → stat without segments."""
    t_end = time.monotonic() + timeout_s
    while True:
        s = stat(dev, 0, 0)
        if s['state'] not in ('armed', 'reading'):
            return s
        if progress:
            progress(s)
        if time.monotonic() > t_end:
            dev.request(FRAME_STOP, b'')
            s = stat(dev, 0, 0)
            s['host_timeout'] = True
            return s
        time.sleep(poll_s)


def read_mem(dev, addr, nseg):
    """Segments via MEM_READ in chunks (both transports): 49 152 B per segment."""
    out = bytearray()
    for i in range(nseg):
        out += dev.mem_read(addr + i * SEG_BYTES, SEG_BYTES)
    return bytes(out)


def read_stream_usb(dev, nseg, base):
    """FRAME_READ stream over USB EP1 (usb2 transport, reception in C): .dps2 → .npy of bytes by offset."""
    tr = dev.tr
    tr.rx_start(base + '.dps2')
    try:
        dev.request(FRAME_READ, pack_read(1, 2, 0, nseg))
        t_end = time.monotonic() + 10 + nseg * 0.01
        while time.monotonic() < t_end:
            st = tr.stats()
            if st['end_seen']:
                break
            time.sleep(0.02)
        else:
            raise P1Error('FRAME_READ: no stream end block')
    finally:
        tr.rx_stop()
    n, info = tr.to_npy(base + '.dps2', base + '.raw.npy', 0, 8, 128)
    raw = np.load(base + '.raw.npy')
    os.unlink(base + '.raw.npy')
    os.unlink(base + '.dps2')
    if n < nseg * SEG_BYTES:
        raise P1Error('FRAME_READ: received %d of %d bytes' % (n, nseg * SEG_BYTES))
    return raw.tobytes()


def capture(dev, base, segments=1, measure=True, timeout_s=2.0, via='auto', cal_bytes=None, settings=None,
            channel=0, probe=None, extra=None, release=True):
    """P1 series → NAME.npz (lanes (N, 8, 6140) u1, series (N, M) float32 codes, segment table) + NAME.json
    (+ NAME.cal). → summary (dict)."""
    from .. import calfile as CF
    t0 = time.monotonic()
    a = arm(dev, segments, measure, int(timeout_s * 1000))
    s = wait(dev, timeout_s + 1.0 + segments * 0.01)
    cav = []
    if s['state'] != 'ready':
        cav.append('the series ended in state %s: %d of %d done' % (s['state'], s['done'], segments))
    n = s['done']
    if not n:
        raise P1Error('not a single segment (state %s, re-arms %d)%s' % (
            s['state'], s['rearms'], ': no level crossing in normal mode?' if s['rearms'] else ''))
    segs = []
    per = max(1, (65536 - STAT_HDR.size) // SEG.size - 1)
    for i in range(0, n, per):
        segs += stat(dev, i, min(per, n - i))['seg']
    usb = getattr(dev.tr, 'ep_in', None) == 0x82 and hasattr(dev.tr, 'rx_start')
    how = 'stream_usb' if (via == 'stream' or (via == 'auto' and usb and n > 8)) else 'mem_read'
    t1 = time.monotonic()
    raw = read_stream_usb(dev, n, base) if how == 'stream_usb' else read_mem(dev, a['addr'], n)
    t_read = time.monotonic() - t1
    if release and how == 'mem_read':           # frames read: release the capture buffer (FRAME_STOP 1, docs/56 §1b);
        dev.request(FRAME_STOP, b'\x01')      # when all segments are uploaded via FRAME_READ the device releases it itself
    lane_major = a['backend'] != 'scope9'             # scope8: 8 lanes × 6144 B; scope9: samples in time order (docs/56 §1d)
    lanes = lanes_from_bytes(raw, n) if lane_major else None
    cal = None
    cal_ref = dict(state='none')
    if cal_bytes:
        try:
            cal = CF.CalFile.from_bytes(cal_bytes)
            with open(base + '.cal', 'wb') as f:
                f.write(cal_bytes)
            cal_ref = dict(state='ok', id='%08x' % cal.crc, file=os.path.basename(base) + '.cal')
        except ValueError as e:
            cav.append('calibration not parsed: %s' % e)
    rate_hz = int((settings or {}).get('rate_ksps') or 950000) * 1000
    if lane_major:
        series = merge(lanes, cal, rate_hz)
        if cal is None:
            cav.append('no calibration: series assembled without lane alignment and nonlinearity correction, values are codes')
        elif lane_corrected(cal, rate_hz) is not None:
            cav.append('series assembled with the lane correction from the device calibration (buscorr/lanes — the same table as in the core; '
                       'raw lanes — lanes in .npz)')
        elif not merge_info(cal):
            cav.append('the calibration has no lane shifts/midpoints (merge): the lane seam is not removed')
    else:                                           # scope9: lanes ordered and corrected in the FPGA (blocks A, B)
        series = np.frombuffer(raw, np.uint8)[:n * SEG_BYTES].reshape(n, SEG_BYTES)[:, :a['samples']].astype(np.float32)
    seg_t = np.array([g['ticks'] for g in segs], np.int64)
    np.savez_compressed(base + '.npz', **({'lanes': lanes} if lane_major else {}), series=series,
                        seg_no=np.array([g['no'] for g in segs]),
                        seg_ticks=seg_t, seg_trigger=np.array([g['trigger_sample'] for g in segs]),
                        seg_triggered=np.array([g['triggered'] for g in segs]),
                        # T-053: trigger position flags and refined timestamp (core T-049); absent in old-format records
                        seg_flags=np.array([g['flags'] for g in segs], np.int64),
                        seg_label=np.array([g['label'] for g in segs], np.int64))
    volts = None
    ch = ((settings or {}).get('channels') or [{}, {}])[channel] if settings else {}
    if cal is not None and ch.get('vdiv_idx') is not None:
        try:
            v = to_volts(series, cal, channel, ch['vdiv_idx'], ch.get('duty'), probe)
            volts = dict(unit='V' if probe else 'V at the BNC input (probe not set)', min=float(v.min()), max=float(v.max()),
                         mean=float(v.mean()), rms_ac=float(v.std()))
        except ValueError as e:
            cav.append('volts not computed: %s' % e)
    el = s['elapsed_us'] / 1e6
    lc0 = lane_corrected(cal, rate_hz) if lane_major else None     # T-055 (SEC-T-055 F-6): actual series order
    lay = (dict(layout='lane_major', lanes=LANES, lane_samples=LANE_SAMP, lane_stride=STRIDE,
                lane_order_in_time=lc0['ord'] if lc0 else ORDER, lane_cycles=lc0['cyc'] if lc0 else None,
                series_note=('series: codes × calibration lane table (series_correction), lanes by lane_order_in_time, offset '
                             '52 − lane_cycles, length (6140 − 64) × 8' if lc0 else
                             'series: lanes by ORDER, offset 52 − cycles, length (6140 − 64) × 8')) if lane_major else
           dict(layout='time', frame_samples=a['samples'], series_note='series: samples in time order, as output by the FPGA'))
    meta = dict(format='dpos2-p1', version=1, tool='dpos2.mcp2.p1', seg_label_note='seg_label: refined timestamp (core T-049) only for rising-edge frames '
                '(seg_flags & 0x10); −1 for the others; raw timestamp — seg_trigger', **lay, sample_rate=rate_hz,
                arm=a, stat={k: v for k, v in s.items() if k != 'seg'}, segments=segs, calibration=cal_ref,
                settings=settings, probe=probe, channel=channel + 1, read=dict(how=how, seconds=round(t_read, 3),
                MBps=round(len(raw) / t_read / 1e6, 2) if t_read else None), wall_seconds=round(time.monotonic() - t0, 3),
                recorded_at=time.strftime('%Y-%m-%dT%H:%M:%S%z'))
    lc = lane_corrected(cal, rate_hz) if lane_major else None
    meta['series_correction'] = (dict(source='calibration lanes (T-055)', used_bits=lc['used'], cycles=lc['cyc'], order=lc['ord'],
                                      bits='1 buscorr, 2 lut, 4 cycles') if lc else None)
    if extra:
        meta.update(extra)
    with open(base + '.json', 'w') as f:
        json.dump(meta, f, ensure_ascii=False, indent=1)
    if segs and segs[0].get('time_source') == 'cpu_poll':
        cav.append('segment timestamp — processor time at polling (scope8), not the FPGA trigger time')
    if any(g.get('meas', {}).get('source') == 'cpu' for g in segs):
        cav.append('measurements computed by the processor from the segment (scope8 has no FPGA measurement block)')
    return dict(npz=base + '.npz', json=base + '.json', segments=n, state=s['state'], rearms=s['rearms'],
                frames_per_s=round(n / el, 1) if el else None, capture_s=round(el, 4), read_us_per_segment=s['read_us_last'],
                read=meta['read'], first_segments=segs[:5], volts=volts, caveats=cav)


def view(path, segment=0, points=200, units='codes'):
    """P1 record segment: min/max up to points points of the series, segment table."""
    base = path[:-4] if path.endswith(('.npz', '.json')) else path
    z = np.load(base + '.npz')
    m = json.load(open(base + '.json'))
    s = z['series']
    if not 0 <= segment < s.shape[0]:
        raise P1Error('segment 0…%d' % (s.shape[0] - 1))
    x = s[segment]
    unit = 'code'
    if units == 'volts':
        from .. import calfile as CF
        cr = m.get('calibration') or {}
        if not cr.get('file'):
            raise P1Error('the record has no calibration: codes only')
        cal = CF.CalFile.from_bytes(open(os.path.join(os.path.dirname(base), cr['file']), 'rb').read())
        ch = m['channel'] - 1
        c = ((m.get('settings') or {}).get('channels') or [{}, {}])[ch]
        x = to_volts(x, cal, ch, c.get('vdiv_idx'), c.get('duty'), m.get('probe'))
        unit = 'V'
    k = max(1, len(x) // points)
    n = len(x) // k
    r = x[:n * k].reshape(n, k)
    fs = m.get('sample_rate') or 950e6
    return dict(segment=m['segments'][segment] if segment < len(m['segments']) else None, unit=unit,
                samples=len(x), dt_ns=1e9 / fs, step=k, min=r.min(1).round(3).tolist(), max=r.max(1).round(3).tolist(),
                stats=dict(min=float(x.min()), max=float(x.max()), mean=float(x.mean()), rms_ac=float(x.std())))


# ---------- MCP ----------
def trigger_level_extra(D):
    """Trigger level (ADC code) from TRIG_GET for the record .json: the core places the timestamp from it (SEC-T-053 F-5). Not read → {}."""
    try:
        h = D.run('TRIG_GET', {}).get('_tail_hex')
        b = bytes.fromhex(h) if h else b''
        if len(b) >= 117 and b[116] and b[3] == 0:           # applied, unit codes_q8
            return dict(trigger_level_code=int.from_bytes(b[40:44], 'little', signed=True) / 256.0)
    except Exception:                                        # noqa: BLE001  (no command/reply — record without a level)
        pass
    return {}


def register(tool, D, data_dir, RO, ACT, ToolError):
    """P1 tools in the mcp2 server (server.py calls this at the end)."""

    @tool(annotations=ACT)
    def scope_frame_capture(segments: int = 1, timeout_s: float = 2.0, measure: bool = True, channel: int = 1,
                            probe: int | None = None, via: str = 'auto', name: str | None = None,
                            trigger_level_code: float | None = None) -> dict:
        """P1 "frame from the FPGA" (docs/56): a series of segments frames (1…640) by the current trigger (scope_trigger: auto/normal/
        single), each with a timestamp, trigger position, measurements (min/max/mean/RMS/edges/period). Saves
        NAME.npz (lanes and the 950 MS/s series in codes) + NAME.json (+ NAME.cal). probe — probe 1/10/100 (SET BY THE USER;
        without it volts are at the BNC input). trigger_level_code — trigger level, ADC code set by the caller: written to .json
        if TRIG_GET did not return it (timestamp analysis 1.5 takes the level from there). via: auto | mem (MEM_READ) | stream (USB EP1). → summary, frame rate."""
        if not 1 <= segments <= 640:
            raise ToolError('segments: 1…640')
        if probe not in (None, 1, 10, 100):
            raise ToolError('probe: 1, 10 or 100 (the probe switch position — ask the user)')
        dev = D.open()
        ok, why = supported(dev)
        if not ok:
            raise ToolError(why)
        st = D.status()
        if st['battery_guard'] == 'streams_stopped':
            raise ToolError('battery: %s' % st['battery_text'])
        cal = D.get_cal()
        base = os.path.join(data_dir(), name or time.strftime('p1_%H%M%S'))
        try:
            res = capture(dev, base, segments, measure, timeout_s, {'auto': 'auto', 'mem': 'mem', 'stream': 'stream'}
                          .get(via, 'auto'), cal.get('data'), getattr(D, 'settings', lambda: None)(), channel - 1, probe,
                          extra=dict(status_before=st, **(trigger_level_extra(D) or ({} if trigger_level_code is None else dict(
                              trigger_level_code=float(trigger_level_code), trigger_level_source='set by the caller')))))
        except P1Error as e:
            raise ToolError(str(e)) from None
        res['caveats'] = st['caveats'][1:] + res['caveats']
        res['next'] = 'scope_frame_view(file=%r, segment=0)' % os.path.basename(base)
        return res

    @tool(annotations=RO)
    def scope_frame_view(file: str, segment: int = 0, points: int = 200, units: str = 'codes') -> dict:
        """P1 record segment: min/max up to points points of the series, timestamp and trigger position, measurements. units codes | volts
        (by the calibration saved with the record)."""
        p = file if os.path.isabs(file) else os.path.join(data_dir(), file)
        try:
            return view(p, segment, points, units)
        except (P1Error, OSError, ValueError) as e:
            raise ToolError(str(e)) from None

    return scope_frame_capture, scope_frame_view
