"""Modes P2, P3 (stream control) and P4 on the PC for MCP v2 (docs/51 1.9; core: p2rec.c, stream.c flow_step, p4acc.c;
formats: docs/58 §7, 45 §0.6–0.7, 59 §2).

- P2 "deep record": DEEP_START → DEEP_STAT until "ready" (pre-trigger: DEEP_STOP 0 "trigger now") → DEEP_READ
  (v2 stream of source 4) → reception in C (usb2: usbrec, Wi-Fi: stream_cli.record_native) → NAME.npy + NAME.json.
- P3 with stream control: STREAM_OPEN arg3 (proto2.flow_flags: honest gaps / automatic rate reduction, decimation,
  marks) → record; rate segments, gaps and marks — flow.flow_info over .dps2, saved in .json ('flow').
- P4 "averaging": ACCUM_START → ACCUM_STAT until "ready" → ACCUM_READ (mean ×256 u16 or sums) → NAME_mean.npy
  (float32, codes) + .json; noise comparison: one P1 frame against the mean (noise estimate over the upper 3/4 of the spectrum).
- Record chunk by time: index ↔ time over rate segments (auto reduction) and with gaps — view_time().

A mode is available only if the device describes it in GET_CAPS (caps.has_mode); otherwise — a refusal with a reason. Command numbers —
from GET_CAPS, if absent — per 45/59. No MCP dependencies; register() attaches the tools to the server."""
import json
import os
import struct
import time

import numpy as np

from .. import flow as F
from .. import proto2 as P2
from . import caps as C
from ..usbrec import Deferred

DEEP_START, DEEP_STOP, DEEP_STAT, DEEP_READ = 0x0210, 0x0211, 0x0212, 0x0213
ACCUM_START, ACCUM_STAT, ACCUM_READ, ACCUM_STOP = 0x0230, 0x0231, 0x0232, 0x0233
DEEP_NAMES = ('state', 'frames_total', 'slots', 'frame_bytes', 'lines', 'rec_frames', 'rec_bytes', 'trigger_frame',
              'csi_lost', 'csi_fifo_errors', 'polls_late', 'claimed', 'extents', 'record_us', 'pre_pct', 'err')
DEEP_STATES = {0: 'none', 1: 'pre_trigger', 2: 'post_trigger', 3: 'ready', 4: 'error'}
ACC_STATES = {0: 'idle', 1: 'waiting', 2: 'adding', 3: 'ready', 4: 'timeout', 5: 'error', 6: 'stopped'}
ACC_START = struct.Struct('<IIIBBHI')
ACC_STAT = struct.Struct('<IBBBBIIIIIIIIHH')   # +40 u16 "fall at the position", +42 u16 "no rise at the position" (T-049)
assert ACC_START.size == 20 and ACC_STAT.size == 44
FULL_RATE = 950e6                           # P4 over scope8 P1 frames: full-rate samples (docs/56)


class ModeError(RuntimeError):
    pass


def cmd_no(caps, name, default):
    d = (caps.get('commands') or {}).get(name)
    return int(d['cmd']) if d and 'cmd' in d else default


def need_mode(caps, mode):
    ok, why = C.has_mode(caps, mode)
    if not ok:
        raise ModeError(why)
    return (caps.get('modes') or {}).get(mode) or {}


# ---------------- P2 ----------------
def pack_deep_start(nbytes=0, pre_pct=0, codec='raw', bits=8, order=0, mid=128, lines=0, fpga_mode=0x81):
    cb = (3 | order << 2 | bits << 4) if codec == 'rice-fpga' else 0
    return struct.pack('<IBBHII', nbytes, pre_pct, cb, lines, fpga_mode, mid)


# W-3 (r7): VSYNCs merged by late polling (included in csi_lost), longest polling interval µs, start → the poll that saw
# the first VSYNC, µs (0 — not yet), frame period µs (from the actual clock)
DEEP_POLL_NAMES = ('missed_vs', 'poll_gap_max_us', 'first_vs_us', 'frame_period_us')
# T-065 (r9): ring driven by GIC interrupt 116 — [23] interrupts, [24] VSYNC by interrupt, [25] longest VSYNC → BUFA delay µs,
# [26] longest interval between VSYNCs µs, [27] CSI_IRQ_* flags; [28] record frames flagged "data suspect"
# (CSI FIFO overflow, interrupt storm), [29] number of the first such frame in the record (0xFFFFFFFF — none)
DEEP_IRQ_NAMES = ('csi_irq', 'vs_irq', 'vs_bufa_max_us', 'vs_gap_max_us', 'csi_irq_flags', 'suspect_frames', 'first_suspect')
CSI_IRQ_FLAGS = {1: 'interrupt', 2: 'storm', 4: 'line_dead', 8: 'no_counter', 16: 'counter_off'}


def parse_deep_stat(raw, codec=None):
    s = dict(zip(DEEP_NAMES, struct.unpack_from('<16I', raw)))
    if s['trigger_frame'] == 0xFFFFFFFF:
        s['trigger_frame'] = None
    s['state_name'] = DEEP_STATES.get(s['state'], s['state'])
    s['record_MBps'] = round(s['frames_total'] * s['frame_bytes'] / s['record_us'], 2) if s['record_us'] else None
    if len(raw) >= 72:                        # T-033 (SEC R3): rate and settings_seq at DEEP_START
        s['rate_ksps'], s['settings_seq'] = struct.unpack_from('<2I', raw, 64)
    if len(raw) >= 88:                        # W-3 (r7): late ring polling (docs/58 §DEEP_STAT [18]..[21])
        s.update(zip(DEEP_POLL_NAMES, struct.unpack_from('<4I', raw, 72)))
    if len(raw) >= 92:                        # SEC-W-3 2: > 0 — CSI loss accounting unreliable (clock far from the expected one)
        s['vs_resets'] = struct.unpack_from('<I', raw, 88)[0]
        s['csi_lost_reliable'], s['csi_lost_check'] = csi_reliability(s, codec)
    if len(raw) >= 120:                       # T-065: ring interrupt, "suspect" frames
        s.update(zip(DEEP_IRQ_NAMES, struct.unpack_from('<7I', raw, 92)))
        if s['first_suspect'] == 0xFFFFFFFF:
            s['first_suspect'] = None
        s['csi_irq_mode'] = [n for b, n in CSI_IRQ_FLAGS.items() if s['csi_irq_flags'] & b]
        s['data_suspect'] = bool(s['suspect_frames'] or s['csi_irq_flags'] & 2)
    return s


def deep_stat_warnings(st):
    """T-069 (SEC-T-065b): warnings about a P2 record from the parsed DEEP_STAT (parse_deep_stat; the same field names in
    tools/deep_rec.py) — for viewing a saved record and the bench log. Empty — no signs of corruption (or the core is old,
    without the T-065 fields: then nothing is known about "suspect" frames)."""
    w = []
    if not isinstance(st, dict):
        return w
    n = st.get('suspect_frames') or 0
    if n:
        fs = st.get('first_suspect')
        w.append('the record has %d frames flagged "data suspect" (CSI FIFO overflow or interrupt storm)%s: '
                 'do not use their values, there is no per-frame mask — until analysed treat the whole record as suspect' %
                 (n, '' if fs is None else ', the first — record frame %d' % fs))
    if (st.get('csi_irq_flags') or 0) & 2:
        w.append('CSI ring interrupt storm (flag [27] bit 2): the line was disabled, the ring continued by polling; frames '
                 'flagged "suspect"')
    if st.get('csi_fifo_errors'):
        w.append('CSI FIFO overflow %d times: frame data corrupted' % st['csi_fifo_errors'])
    if st.get('csi_lost'):
        w.append('CSI frames lost: %d%s' % (st['csi_lost'], '' if st.get('csi_lost_reliable') is not False else
                                              ' (loss accounting unreliable: %s)' % st.get('csi_lost_check')))
    elif st.get('csi_lost_reliable') is False:
        w.append('CSI loss accounting unreliable (%s): a loss count of "0" cannot be trusted' % st.get('csi_lost_check'))
    if st.get('polls_late'):
        w.append('late ring polls: %d' % st['polls_late'])
    return w


CSI_PERIOD_TOL = 400                          # fw/core/fpga_csi.h: the period is known to ±1/400 (±0.25 %)


def csi_reliability(s, codec=None):
    """The "CSI loss count is reliable" flag from the 92 B DEEP_STAT (W-3, escalation, review item 1) → (True / False / None, reason).

    True — only when a silent loss is impossible provided the clock is within ±0.25 %: the core knows the clock ([21] period > 0),
    the VSYNC boundaries were never reset ([22] = 0), every polling interval is shorter than the smallest period ([19] + 1 µs
    ≤ period · (1 − 1/400) — two VSYNCs do not fit in one interval) and no fewer frames were counted than the record
    time allows. False — proven unreliable: boundary resets or fewer frames than by time (wrong clock). None — "not checked":
    the core does not know the clock (TB_SET not given / MS5351M did not answer: period 0) or polling was sometimes slower than the period — then the loss
    count is an upper bound only with a clock error ≤ 0.25 % (docs/58 §DEEP_STAT). Model on fpga_csi.c (sweep
    W-3c, period error −50 %…+100 %, polling intervals 0.001…2.1 periods): never True with a silent loss.
    FPGA Rice (codec 3 / 'rice'; the core then reports period 0): variable-length frames, VSYNC moments are not checked
    (vs_resets always 0) — None, and there is no "frames by time" cross-check (a compressed frame longer than the period is not a loss)."""
    if codec is not None and (codec in ('rice', 'rice-fpga') or (isinstance(codec, int) and codec & 3 == 3)):
        return None, 'FPGA Rice: variable-length frames, VSYNC moments are not checked — loss count not checked'
    if s.get('vs_resets') is None:
        return None, 'DEEP_STAT without [22] vs_resets (old core)'
    if s['vs_resets']:
        return False, 'VSYNC boundaries reset %d times: the clock did not match the period ± 0.25 %%' % s['vs_resets']
    per, gap = s.get('frame_period_us') or 0, s.get('poll_gap_max_us') or 0
    if not per:
        return None, ('period 0: the core does not know the clock (no TB_SET or MS5351M did not answer) or a record with FPGA Rice '
                      '(variable-length frames) — loss count not checked')
    if s.get('record_us'):
        exp = s['record_us'] / per
        low = exp - exp / CSI_PERIOD_TOL - gap / per - 3
        counted = s['frames_total'] + s['csi_lost']
        if counted < low:
            return False, '%d frames (including lost ones) is fewer than the record time implies (≥ %.0f): wrong clock' % (counted, low)
    if (gap + 1) * CSI_PERIOD_TOL > per * (CSI_PERIOD_TOL - 1):
        return None, ('ring polling was sometimes slower than the period (%d µs at period %d): the loss count is an upper bound only with '
                      'a clock error ≤ 0.25 %%' % (gap, per))
    return True, 'polling faster than the period, no resets, frames match the time'


def upload(dev, out, opener_cmd, args_usb, args_wifi, usb, esp_host=None, udp_port=0, pc_ip=None, defer=False):
    """Upload via a v2 stream started by a command (DEEP_READ/ACCUM_READ: the reply is like STREAM_OPEN), reception in C.
    defer (USB) → usbrec.Recorded: reception and close are done, conversion to .npy — Recorded.finish() outside D.lock (T-019);
    without defer the conversion runs right here, but with a time budget (partial in the reply)."""
    from .. import usbrec
    if usb:
        op = lambda: dev.request(opener_cmd, args_usb)      # noqa: E731
        if defer:
            return usbrec.record_capture(dev, b'', 0, out, quiet=True, opener=op)
        return usbrec.record(dev, b'', 0, out, quiet=True, opener=op, convert_budget=usbrec.convert_budget())
    from ..stream_cli import record_native
    return record_native(dev, esp_host, out, udp_port=udp_port, get_cal=False, quiet=True, pc_ip=pc_ip,
                         opener=lambda: P2.unpack_open(dev.request(opener_cmd, args_wifi)))


def deep_record(dev, caps, out, usb, nbytes=0, pre_pct=0, trigger_after_s=1.0, timeout_s=60.0, codec='raw', bits=8,
                order=0, mid=128, lines=0, fpga_mode=0x81, rate_kBps=0, esp_host=None, udp_port=0, pc_ip=None):
    need_mode(caps, 'P2')
    c_start, c_stop = cmd_no(caps, 'DEEP_START', DEEP_START), cmd_no(caps, 'DEEP_STOP', DEEP_STOP)
    c_stat, c_read = cmd_no(caps, 'DEEP_STAT', DEEP_STAT), cmd_no(caps, 'DEEP_READ', DEEP_READ)
    t0 = time.monotonic()
    started = False
    try:
        st0 = parse_deep_stat(dev.request(c_start, pack_deep_start(nbytes, pre_pct, codec, bits, order, mid, lines,
                                                                   fpga_mode)), codec)
        started = True
        trig = False
        while True:
            time.sleep(0.1)
            st = parse_deep_stat(dev.request(c_stat), codec)
            if st['state'] in (0, 3, 4):
                break
            if pre_pct and not trig and time.monotonic() - t0 >= trigger_after_s:
                st = parse_deep_stat(dev.request(c_stop, b'\0'), codec)
                trig = True
            if time.monotonic() - t0 > timeout_s:
                st = parse_deep_stat(dev.request(c_stop, b'\x01'), codec)
                break
        if st['state'] != 3 or not st['rec_frames']:
            raise ModeError('P2: record not ready (state %s, frames %d, error %d)' % (st['state_name'], st['rec_frames'],
                                                                                           st['err']))
        res = upload(dev, out, c_read, struct.pack('<BBI', 1, 2, rate_kBps), struct.pack('<BBI', 1, 1, rate_kBps), usb,
                     esp_host, udp_port, pc_ip, defer=True)

        def after(res):                                   # PC files only: also called outside D.lock (Deferred)
            m = json.load(open(out + '.json'))
            m.update(deep_start=st0, deep_stat=st, deep_request=dict(bytes=nbytes, pre_pct=pre_pct, codec=codec, bits=bits,
                                                                     order=order, mid=mid, lines=lines, fpga_mode=fpga_mode),
                     trigger_sent=trig)
            with open(out + '.json', 'w') as f:
                json.dump(m, f, ensure_ascii=False, indent=1)
            r = dict(npy=out + '.npy', json=out + '.json', record_MB=round(st['rec_bytes'] / 2 ** 20, 3),
                     record_MBps=st['record_MBps'], frames=st['rec_frames'], trigger_frame=st['trigger_frame'],
                     csi_lost=st['csi_lost'], fifo_errors=st['csi_fifo_errors'], polls_late=st['polls_late'],
                     csi_lost_reliable=st.get('csi_lost_reliable'), csi_lost_check=st.get('csi_lost_check'),
                     suspect_frames=st.get('suspect_frames'), first_suspect=st.get('first_suspect'),
                     csi_irq_mode=st.get('csi_irq_mode'), data_suspect=st.get('data_suspect'),
                     upload=_upload_summary(res), seconds=round(time.monotonic() - t0, 2),
                     ok=not (st['csi_lost'] or st['csi_fifo_errors'] or st['polls_late'] or st.get('data_suspect'))
                     and st.get('csi_lost_reliable') is not False)
            if res.get('partial'):
                r.update(npy=None, partial=True, partial_reason=res['partial_reason'], dps2=res.get('dps2'))
            return r
        if hasattr(res, 'finish'):                        # USB: stream closed and stopped (finally below), conversion — after the lock
            from ..usbrec import Deferred, convert_budget
            return Deferred(lambda: after(res.finish(convert_budget())))
        return after(res)
    finally:                                          # cleanup: forget the record, memory back to the core (DEEP_STOP 2), and on error
        if started:
            try:
                dev.request(c_stop, b'\x02')
            except Exception:                         # noqa: BLE001 — do not hide the original error
                pass


def _upload_summary(res):
    if 'receive' in res and isinstance(res['receive'], dict):       # usbrec
        r = res['receive']
        return dict(MBps=r.get('MBps'), blocks=r.get('blocks'), bad_crc=r.get('bad_crc'), gaps=len(res.get('gaps') or []))
    return {k: res.get(k) for k in ('status', 'MBps', 'blocks', 'resent_received', 'unrecoverable_blocks',
                                    'gap_blocks', 'kernel_drops')}


# ---------------- P3: stream control ----------------
def flow_arg(policy='gaps', decimation_start=1, decimation_max=64, pick=False, marks=False):
    """User parameters → arg3 (proto2.flow_flags). Decimation — powers of two 1…64."""
    def lg(n, what):
        k = int(n).bit_length() - 1
        if n < 1 or 1 << k != n or k > 6:
            raise ModeError('%s: a power of two 1…64' % what)
        return k
    if policy not in ('gaps', 'auto'):
        raise ModeError("flow: 'gaps' (honest gaps) or 'auto' (automatic rate reduction)")
    k0, k1 = lg(decimation_start, 'decimation_start'), lg(decimation_max, 'decimation_max')
    if k0 > k1:
        raise ModeError('decimation_start > decimation_max')
    if k1 == 0:
        # arg3: largest log2 N = 0 means "default" (core: N up to 64), "exactly 1" cannot be expressed with it. N = 1 without the right
        # to change is the honest-gaps policy without decimation: auto reduction would change nothing.
        return P2.flow_flags(P2.FLOW_GAPS, 0, 0, pick, marks)
    return P2.flow_flags(P2.FLOW_AUTO if policy == 'auto' else P2.FLOW_GAPS, k0, k1, pick, marks)


def scan_dps2(path):
    """Like usbnative.read_blocks, but the payload of kind 0 blocks is not read (fast for long records)."""
    out = []
    with open(path, 'rb') as f:
        while True:
            h = f.read(32)
            if len(h) < 32:
                break
            sid, kind, codec, bits, seq, first, ns, plen, crc = struct.unpack('<BBBBIQIII', h[4:32])
            if kind == 0:
                f.seek(plen, 1)
                p = None
            else:
                p = f.read(plen)
            out.append((kind, seq, first, ns, plen, p))
    return out


def flow_of(base):
    """flow_info of a record: from .json ('flow'), otherwise from .dps2 (and saved to .json). None — neither is present."""
    jp = base + '.json'
    m = json.load(open(jp)) if os.path.exists(jp) else {}
    if isinstance(m.get('flow'), dict) and 'rate_segments' in m['flow']:
        return m['flow']
    if not os.path.exists(base + '.dps2'):
        return None
    fl = F.flow_info(scan_dps2(base + '.dps2'))
    m['flow'] = fl
    with open(jp, 'w') as f:
        json.dump(m, f, ensure_ascii=False, indent=1)
    return fl


def segments_or_flat(fl, n, fs):
    segs = [s for s in (fl or {}).get('rate_segments') or [] if s.get('sample_rate')]
    if not segs:
        return [dict(index=0, sample_rate=fs or 0, t0_s=0.0, decimation=1)]
    if segs[0]['index'] > 0:                         # before the first description with flow — the rate of the first description
        segs = [dict(index=0, sample_rate=segs[0]['sample_rate'], t0_s=0.0, decimation=segs[0].get('decimation', 1))] + \
            segs
        t = 0.0
        for i in range(1, len(segs)):
            p = segs[i - 1]
            t += (segs[i]['index'] - p['index']) / p['sample_rate']
            segs[i] = dict(segs[i], t0_s=t)
    return segs


def t_to_index(segs, t):
    for i in range(len(segs) - 1, -1, -1):
        s = segs[i]
        if t >= s['t0_s'] or i == 0:
            return int(round(s['index'] + (t - s['t0_s']) * s['sample_rate'])) if s['sample_rate'] else int(t)
    return 0


def index_to_t(segs, i):
    for s in reversed(segs):
        if i >= s['index']:
            return s['t0_s'] + (i - s['index']) / s['sample_rate'] if s['sample_rate'] else float(i)
    return float(i)


def view_time(rec, t0=None, t1=None, start=None, stop=None, points=200, channel=1, units='auto'):
    """Record chunk by time accounting for rate segments (auto reduction) and gaps: points (t, min, max) — windows do not
    cross a segment boundary; segments, gaps and marks in the chunk."""
    fl = flow_of(rec.base)
    segs = segments_or_flat(fl, rec.n, rec.fs)
    has_t = all(s['sample_rate'] for s in segs)
    if t0 is not None or t1 is not None:
        if not has_t:
            raise ModeError('sample rate unknown: give start/stop in samples')
        start = t_to_index(segs, t0 or 0.0)
        stop = t_to_index(segs, t1) if t1 is not None else rec.n
    s, e = rec.rng(start, stop)
    bounds = sorted({s, e} | {x['index'] for x in segs if s < x['index'] < e})
    total = e - s
    pts, cav = [], []
    unit = None
    for a, b in zip(bounds[:-1], bounds[1:]):
        k = max(1, int(round(points * (b - a) / total)))
        w = max(1, (b - a) // k)
        v, unit, c = rec.values(channel - 1, a, b, units)
        cav += c
        v = np.asarray(v, np.float64)
        m = (len(v) // w) * w
        if m:
            r = v[:m].reshape(-1, w)
            for j in range(r.shape[0]):
                i = a + j * w + w // 2
                pts.append(dict(i=i, t=index_to_t(segs, i) if has_t else None, min=float(r[j].min()),
                                max=float(r[j].max())))
    rate = [dict(index=x['index'], t0_s=x['t0_s'], sample_rate=x['sample_rate'], decimation=x.get('decimation'))
            for x in segs if x['index'] < e and (x is segs[-1] or segs[segs.index(x) + 1]['index'] > s)]
    gaps = [dict(g, t=index_to_t(segs, g['index']) if has_t else None) for g in (fl or {}).get('gaps') or []
            if g['index'] < e and g['index'] + g['n_samples'] > s]
    marks = [dict(m, t=index_to_t(segs, m['index']) if has_t else None) for m in (fl or {}).get('marks') or []
             if s <= m['index'] < e]
    if len(rate) > 1:
        cav.append('the chunk has %d segments of different rates (auto reduction): point times follow their own segment' % len(rate))
    if gaps:
        cav.append('the chunk has %d gaps: samples there are zeros, time is continuous' % len(gaps))
    if fl is None:
        cav.append('no .dps2 and no flow in .json: a single rate (from the record description)')
    return dict(file=rec.base + '.npy', channel=rec.ch_names[channel - 1], start=s, stop=e, units=unit,
                t_start=index_to_t(segs, s) if has_t else None, t_stop=index_to_t(segs, e) if has_t else None,
                points=pts, rate_segments=rate, gaps=gaps[:100], marks=marks[:200], caveats=sorted(set(cav)))


# ---------------- P4 ----------------
P4_FLAG_RAW = 2                             # ACCUM_START: sum raw codes even with lane correction (fw/core/p4acc.h, T-055)
P4_BE_LANES = 0x80                          # ACCUM_STAT +6 / ACCUM_START reply +13: sums of lane-corrected codes


def pack_accum_start(frames, pre=0, length=0, width=32, et=False, batch=0, timeout_ms=0, raw_lanes=False):
    return ACC_START.pack(frames, pre, length, width, (1 if et else 0) | (P4_FLAG_RAW if raw_lanes else 0), batch, timeout_ms)


def parse_accum_stat(raw):
    (aid, st, width, be, err, n, done, rej, frames, ln, pre, ms, a_sum, rej_fall, rej_noedge) = ACC_STAT.unpack_from(raw)
    return dict(id=aid, state=ACC_STATES.get(st, st), width=width, backend=be & 0x7F, lanes_corrected=bool(be & P4_BE_LANES),
                error=err, frames_target=n, added=done,
                rejected=rej, rejected_fall=rej_fall, rejected_no_rise=rej_noedge, frames_seen=frames, length=ln, pre=pre, elapsed_ms=ms, why=bytes(raw[44:]).decode(
                    'utf-8', 'replace').rstrip('\0') or None)


def noise_sigma(x):
    """Noise estimate over the upper 3/4 of the spectrum (white noise; signal below fs/8): σ² = mean |X_k|² / n."""
    x = np.asarray(x, np.float64)
    x = x - x.mean()
    n = len(x)
    X = np.fft.rfft(x)
    hi = X[len(X) // 4:]
    return float(np.sqrt(np.mean(np.abs(hi) ** 2) / n))


def accum(dev, caps, out, usb, frames=64, pre=0, length=0, width=32, batch=0, timeout_s=30.0, compare=True,
          esp_host=None, udp_port=0, pc_ip=None, single=None, raw_lanes=False):
    """single(lanes_corrected) → one frame (codes, numpy) for the noise comparison or None; lanes_corrected — the core summed codes
    corrected by the lane table (T-055): the comparison frame is assembled with the same table (calfile.lane_table), otherwise — raw.
    raw_lanes — ask the core to sum raw codes (ACCUM_START flag 2)."""
    mode = need_mode(caps, 'P4')
    c_start, c_stat = cmd_no(caps, 'ACCUM_START', ACCUM_START), cmd_no(caps, 'ACCUM_STAT', ACCUM_STAT)
    c_read, c_stop = cmd_no(caps, 'ACCUM_READ', ACCUM_READ), cmd_no(caps, 'ACCUM_STOP', ACCUM_STOP)
    mx = (mode.get('max_frames') or {}).get(str(width))
    if mx and frames > int(mx):
        raise ModeError('P4: %d-bit accumulator — no more than %s frames' % (width, mx))
    t0 = time.monotonic()
    dev.request(c_start, pack_accum_start(frames, pre, length, width, False, batch, int(timeout_s * 1000), raw_lanes))
    while True:
        time.sleep(0.1)
        st = parse_accum_stat(dev.request(c_stat))
        if st['state'] not in ('waiting', 'adding'):
            break
        if time.monotonic() - t0 > timeout_s + 2:
            st = parse_accum_stat(dev.request(c_stop))
            break
    if not st['added']:
        raise ModeError('P4: nothing summed (%s%s; seen %d, rejected %d: fall at the position %d, no rise at the position %d)'
                        % (st['state'], ': ' + st['why'] if st['why'] else '', st['frames_seen'], st['rejected'],
                           st['rejected_fall'], st['rejected_no_rise']))
    res = upload(dev, out + '_raw', c_read, struct.pack('<BBBBI', 1, 2, 1, 0, 0), struct.pack('<BBBBI', 1, 1, 1, 0, 0),
                 usb, esp_host, udp_port, pc_ip)
    if res.get('partial'):
        raise ModeError('P4: conversion of the upload to .npy not finished (%s); raw stream %s' % (res['partial_reason'], res.get('dps2')))
    raw = np.load(out + '_raw.npy')
    q = np.frombuffer(raw.tobytes()[:st['length'] * 2], '<u2')
    mean = (q.astype(np.float32) / 256.0)
    np.save(out + '.npy', mean)
    fs = FULL_RATE
    meta = dict(tool='dpos2.mcp2.scope_accum', mode='P4', accum=st, description=dict(
        source='accum', sample_rate=fs, bits=8, note='mean of N frames in codes (float); sample j — (j − pre) full-rate samples '
        'from the trigger'), t_trigger_index=st['pre'], upload=_upload_summary(res))
    out_d = dict(npy=out + '.npy', json=out + '.json', state=st['state'], added=st['added'], rejected=st['rejected'],
                 frames_seen=st['frames_seen'], rejected_fall=st['rejected_fall'], rejected_no_rise=st['rejected_no_rise'],
                 length=st['length'], pre=st['pre'], seconds=round(time.monotonic() - t0, 2),
                 noise_mean_codes=round(noise_sigma(mean), 4), lanes_corrected=st['lanes_corrected'])
    if compare and single is not None:
        x = single(st['lanes_corrected'])
        if x is not None and len(x) >= 256:
            s1 = noise_sigma(np.asarray(x[:len(mean)], np.float64))
            sm = noise_sigma(mean)
            out_d['noise'] = dict(single_codes=round(s1, 4), mean_codes=round(sm, 4),
                                  ratio=round(s1 / sm, 3) if sm else None, expected_ratio=round(float(np.sqrt(st['added'])), 3),
                                  bits_gained=round(float(np.log2(s1 / sm)), 2) if sm and s1 > sm else 0.0,
                                  method='σ over the upper 3/4 of the spectrum (the signal must be below fs/8)')
            out_d['noise']['single_lanes_corrected'] = bool(getattr(single, 'applied', False))   # T-055
            if st['lanes_corrected'] and not out_d['noise']['single_lanes_corrected']:
                out_d['noise']['warning'] = ('the sums are lane-corrected codes, but the comparison frame was assembled without correction '
                                             '(calibration was not read from the device): the ratio is overstated by the frame lane pattern')
            meta['noise'] = out_d['noise']
            from .refnums import noise_ref                  # T-054: reference only, norms and the noise verdict do not change
            ref = noise_ref(x, mean, st['added'])
            if ref:
                out_d['noise_ref'] = meta['noise_ref'] = ref
    with open(out + '.json', 'w') as f:
        json.dump(meta, f, ensure_ascii=False, indent=1)
    return out_d


def register(tool, D, data_dir, RO, ACT, ToolError):
    """P2, P3 (stream with control), P4 tools and the record chunk by time (server.py calls this at the end)."""
    from . import records as R

    def esp_kw():
        from ..mcp_server import esp_host
        return dict(esp_host=esp_host(), udp_port=int(os.environ.get('DPOS2_UDP_PORT', '5003')),
                    pc_ip=os.environ.get('DPOS2_PC_IP') or None)

    def guard():
        st = D.status()
        if st.get('battery_guard') == 'streams_stopped' or st.get('battery_level', 10) <= 2:
            raise ToolError('battery: %s — do not start long records' % st.get('battery_text'))
        return st

    def cal_extra(out):
        cal = D.get_cal()
        if cal.get('data'):
            with open(out + '.cal', 'wb') as f:
                f.write(cal['data'])
            cal = dict(state=cal['state'], id=cal['id'], file=os.path.basename(out) + '.cal')
        return dict(calibration=cal, settings=D.settings())

    def merge_json(out, extra):
        p = out + '.json'
        m = json.load(open(p)) if os.path.exists(p) else {}
        m.update(extra)
        with open(p, 'w') as f:
            json.dump(m, f, ensure_ascii=False, indent=1)

    def wrap(fn):
        try:
            return fn()
        except ModeError as e:
            raise ToolError(str(e)) from None

    @tool(annotations=ACT)
    def scope_deep_record(bytes: int = 0, pre_pct: int = 0, trigger_after_s: float = 1.0, timeout_s: float = 60.0,
                          codec: str = 'raw', bits: int = 8, order: int = 0, fpga_mode: int = 0x81, rate_kBps: int = 0,
                          name: str | None = None) -> dict:
        """P2 "deep record into processor memory" (~45 MB at 150 MB/s): record on the device (bytes 0 — all free
        memory; pre_pct — pre-trigger %, then after trigger_after_s s — "trigger now"), then upload to the PC with
        resume → NAME.npy + NAME.json (+ .cal). codec raw | rice-fpga. fpga_mode 0x81 — ADC, 0x83 — FPGA counter."""
        caps = D.get_caps()
        st = guard()
        out = os.path.join(data_dir(), name or time.strftime('deep_%H%M%S'))
        cx = cal_extra(out)                               # the device — before the record; after it only PC files remain
        r = wrap(lambda: deep_record(D.open(), caps, out, D.spec == 'usb2', bytes, pre_pct, trigger_after_s, timeout_s,
                                     codec, bits, order, 128, 0, fpga_mode, rate_kBps,
                                     **({} if D.spec == 'usb2' else esp_kw())))

        def post(r):
            merge_json(out, dict(cx, status_before=st))
            r['caveats'] = st.get('caveats', [])[1:] + ([] if r['ok'] else ['there were CSI/FIFO losses/late polls — '
                                                                         'the record has gaps'])
            if r.get('partial'):
                r['caveats'].append('CONVERSION TO .npy NOT FINISHED: %s. Raw stream — %s' % (r['partial_reason'], r.get('dps2')))
            r['next'] = 'scope_view_time(file=%r) / scope_analyze' % os.path.basename(out)
            return r
        if isinstance(r, Deferred):
            return Deferred(lambda: wrap(lambda: post(r.fn())))
        return post(r)

    @tool(annotations=ACT)
    def scope_stream(seconds: float | None = None, samples: int | None = None, source: str = 'csi', codec: str = 'raw',
                     flow: str = 'gaps', decimation_start: int = 1, decimation_max: int = 64, pick: bool = False,
                     marks: bool = False, csi_mode: int | None = None, csi_lines: int = 0, synth_amp: int = 100,
                     synth_noise: int = 3, synth_period: int = 100, name: str | None = None) -> dict:
        """P3 — continuous stream with control: flow 'gaps' — on overload honest gaps (holes by index, time
        continuous), 'auto' — the device reduces the rate itself (×2 when the queue fills, back when free); decimation
        decimation_start…decimation_max (powers of 2, pick — every N-th, otherwise mean of N); marks — trigger marks.
        Decimation — only the csi source without compression. → NAME.npy + NAME.json with rate segments, gaps, marks."""
        caps = D.get_caps()
        need = wrap(lambda: need_mode(caps, 'P3'))
        if source not in (need.get('sources') or C.STREAM_SOURCES):
            raise ToolError('source %s: the device supports %s' % (source, ', '.join(need.get('sources') or [])))
        if codec != 'raw' and (decimation_start > 1 or flow == 'auto'):
            raise ToolError('decimation and auto reduction — only without compression (45 §0.6)')
        fa = wrap(lambda: flow_arg(flow, decimation_start, decimation_max, pick, marks))
        st = guard()
        if seconds is None and not samples:
            seconds = 10.0
        out = os.path.join(data_dir(), name or time.strftime('flow_%H%M%S_') + source)
        src = C.STREAM_SOURCES[source]
        if source == 'synth':
            a0, a1 = int(samples or 0), P2.synth_arg(synth_amp, synth_noise, synth_period)
        elif source == 'csi':                         # csi_mode: 0x81 ADC (default, as scope_deep_record), 0x83 counter
            a0, a1 = int(0x81 if csi_mode is None else csi_mode), int(csi_lines)
        else:
            a0, a1 = int(samples or 0) * (4 if source == 'pattern' else 1), 0
        cid = C.STREAM_CODECS[codec]
        dev = D.open()
        def tail(res):                                    # PC files only: with USB called outside D.lock (Deferred)
            fl = F.flow_info(scan_dps2(out + '.dps2'))
            merge_json(out, dict(cx, flow=fl, flow_request=dict(policy=flow, decimation_start=decimation_start,
                                                                decimation_max=decimation_max, pick=pick,
                                                                marks=marks, arg3=fa), status_before=st))
            segs = fl['rate_segments']
            summary = dict(npy=out + '.npy' if not res.get('partial') else None, json=out + '.json',
                           samples=res.get('samples', res.get('n_samples')),
                           status=res.get('status'), upload=_upload_summary(res), rate_changes=fl['rate_changes'],
                           rate_segments=[{k: s.get(k) for k in ('index', 't0_s', 'sample_rate', 'decimation')}
                                          for s in segs[:50]],
                           gaps=len(fl['gaps']), gap_samples=sum(g['n_samples'] for g in fl['gaps']), marks=len(fl['marks']))
            cav = st.get('caveats', [])[1:]
            if res.get('partial'):
                summary.update(partial=True, partial_reason=res['partial_reason'], dps2=res.get('dps2'))
                cav.append('CONVERSION TO .npy NOT FINISHED: %s. Raw stream — %s' % (res['partial_reason'], res.get('dps2')))
            if fl['rate_changes']:
                cav.append('the rate changed %d times: view the record by time — scope_view_time' % fl['rate_changes'])
            if fl['gaps']:
                cav.append('%d gaps (the stream could not keep up): zeros there, time is continuous' % len(fl['gaps']))
            summary['caveats'] = cav
            return summary

        cx = cal_extra(out)                               # the device — before the record
        if D.spec == 'usb2':
            from .. import usbrec
            cb = (cid | 1 << 2 | 8 << 4) if cid else 0
            got = usbrec.record_capture(dev, usbrec.open_payload(1, src, cb, a0, a1, 128, 0, flow=fa), seconds or 0, out,
                                        quiet=True)
            return Deferred(lambda: tail(got.finish(usbrec.convert_budget())))   # outside D.lock, with a time budget
        from ..stream_cli import record_native
        kw = esp_kw()
        res = record_native(dev, kw['esp_host'], out, duration=seconds or 0, get_cal=False, quiet=True,
                            udp_port=kw['udp_port'], pc_ip=kw['pc_ip'], opener=lambda: P2.unpack_open(dev.request(
                                P2.STREAM_OPEN, P2.pack_open(1, src, P2.TR_ESP_UDP, 0, a0, a1, codec=cid, flow=fa))))
        return tail(res)

    @tool(annotations=RO)
    def scope_view_time(file: str, t0: float | None = None, t1: float | None = None, start: int | None = None,
                        stop: int | None = None, points: int = 200, channel: int = 1, units: str = 'auto') -> dict:
        """Record chunk by time (t0…t1, s) or samples, accounting for segments of different rates (P3 auto reduction) and
        gaps: points (t, min, max) do not cross a segment boundary; segments, gaps and marks in the chunk."""
        rec = R.resolve(file, data_dir())
        return wrap(lambda: view_time(rec, t0, t1, start, stop, min(int(points), 2000), channel, units))

    @tool(annotations=ACT)
    def scope_accum_run(frames: int = 64, pre: int = 0, length: int = 0, width: int = 32, batch: int = 0,
                        timeout_s: float = 30.0, compare_single: bool = True, name: str | None = None) -> dict:
        """P4 "averaging": mean of frames frames aligned by the trigger (one channel; trigger — scope_trigger) →
        NAME.npy (mean in codes, float) + .json. compare_single — one P1 frame for the noise comparison: how many times
        smaller (√N expected) and how many bits were gained. Equivalent-time sampling — not yet (needs the FPGA trigger fraction)."""
        caps = D.get_caps()
        st = guard()
        out = os.path.join(data_dir(), name or time.strftime('accum_%H%M%S'))
        dev = D.open()

        def single(lanes_corrected=False):
            from . import p1 as P1
            ok, _ = P1.supported(dev)
            if not ok:
                return None
            cal, sett = None, None
            if lanes_corrected:                      # the core summed corrected codes: the frame — with the same table (T-055)
                cal = D.get_cal().get('data')
                sett = D.settings()
            P1.capture(dev, out + '_single', 1, False, 2.0, 'auto', cal, sett, 0, None)
            single.applied = bool((json.load(open(out + '_single.json')).get('series_correction')))
            return np.load(out + '_single.npz')['series'][0]
        r = wrap(lambda: accum(dev, caps, out, D.spec == 'usb2', frames, pre, length, width, batch, timeout_s,
                               compare_single, single=single, **({} if D.spec == 'usb2' else esp_kw())))
        merge_json(out, dict(cal_extra(out), status_before=st))
        cav = st.get('caveats', [])[1:]
        if 'noise' not in r and compare_single:
            cav.append('noise comparison frame not taken (no P1)')
        r['caveats'] = cav + ['mean — ADC codes; alignment by the trigger position with 1 full-rate sample precision']
        return r

    return ('scope_deep_record', 'scope_stream', 'scope_view_time', 'scope_accum_run')
