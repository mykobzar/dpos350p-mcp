"""P-10 Z2 (F6): a FAST frame series on the PC — SERIES_* commands, frame parsing, marking of doubtful frames, volts from calibration.

Layers:
  * commands — through `mcp2.device.Device.run` (codes and layouts from GET_CAPS; where the app only gave a number — `c1layouts`);
  * download — `series_rx.receive` (USB, reception in C) and `series_rx.receive_wifi` (UDP: kind 5 + kind 0);
  * `load` — block file → `SeriesData`: code array (frames × samples, uint8), the header of each frame (`frame_header.parse_header`,
    ONE version shared with the bench), flags, marks, trigger position; `SeriesData.volts` — from calibration and channel settings.
Data with any doubt is neither discarded nor corrected — it is marked."""
import json
import os
import struct
import time

import numpy as np

from . import calfile as CF
from . import series_rx as RX
from .frame_header import (FLAG_AUTO, FLAG_FRAC, FLAG_LOCKLOST, FLAG_MISSED, FLAG_NOTRIG, FLAG_OVERFLOW, FLAG_TWOCH,
                           NO_EVENT, S1Violation, event_sample, frame_gap, parse_header)


class SeriesError(RuntimeError):
    """Series: a refusal or inconsistent data — text for the user."""


STATES = ['none', 'armed', 'running', 'ready', 'time_limit', 'stopped', 'error']
SERIES_FLAGS = {0: 'ring', 1: 'measure', 2: 'ring_wrapped', 3: 'count_unreliable', 4: 'time_broken', 5: 'holds_memory',
                6: 'irq_served'}
APP_MARKS = {0: 'bad_header', 1: 'fifo', 2: 'order', 3: 'dup', 4: 'count_unsure', 5: 'no_measure'}   # (+16, byte 0)
EVENTS = {'wait': 1, 'auto': 2, 'none': 4, 'command': 5, 'timed': 9, 'generator': 10}
# Frame header flags (byte 3) → doubt flags 3, 4, 6
DOUBT_FLAGS = {FLAG_LOCKLOST: 'bit4', FLAG_OVERFLOW: 'bit6'}      # flag 3 (FLAG_MISSED) — a separate counter, not a doubt
DOUBT_MARKS = ('bad_header', 'fifo', 'order', 'dup')


def flag_names(fl):
    return [n for b, n in SERIES_FLAGS.items() if fl >> b & 1]


# ---------------------------------------------------------------- commands
def arm(D, frames, pre, post, event='wait', ring=False, measure=False, bits=0, auto_wait_us=0, limit_ms=0, hold_words=0,
        period_words=0, frame_pause_sclk=None):
    """SERIES_ARM. pre/post — channel samples before and after the trigger (the app rounds up to a 16-sample word and returns what it accepted).
    → device reply (id, accepted lengths, frame_samples, "will fit" fit …)."""
    if event not in EVENTS:
        raise SeriesError('event: %s' % ', '.join(EVENTS))
    if event == 'timed' and not period_words:
        raise SeriesError('event=timed: period_words is required (trigger period, in input words)')
    if event == 'auto' and not auto_wait_us:
        raise SeriesError('event=auto: auto_wait_us is required (wait, µs)')
    p = dict(n=int(frames), pre=int(pre), post=int(post), event_mode=EVENTS[event], flags=int(bool(ring)) | int(bool(measure)) << 1,
             frame_bits=int(bits), auto_wait_us=int(auto_wait_us), limit_ms=int(limit_ms), hold_words=int(hold_words),
             period_words=int(period_words))
    if frame_pause_sclk is not None:                   # not set — request 32 bytes, the app sets 32
        p['frame_pause_sclk'] = int(frame_pause_sclk)
    return D.run('SERIES_ARM', p, timeout=5.0)


def stat(D):
    """SERIES_STAT → dict with flags by name, state by name; unknown tail — `_tail_hex`."""
    return _stat_out(D.run('SERIES_STAT', {}))


def stop(D, free=False):
    return _stat_out(D.run('SERIES_STOP', {'free': 1} if free else {}))


def _stat_out(r):
    r = dict(r)
    r['flag_names'] = flag_names(r.get('flags', 0))
    return r


def parse_table(r):
    """SERIES_TABLE reply as returned by `Device.run` (header — fields per GET_CAPS: id, first, n, ready_lo16, record_len; records — `_tail_hex`):
    a record of length E: 16 frame header, +4 app marks, +16 measurements (per the request flags); an unknown record tail is skipped.
    → (header, [record])."""
    b = bytes.fromhex(r.get('_tail_hex', ''))
    n, e = r.get('n', 0), r.get('record_len', 0)
    if n and (e < 16 or n * e > len(b)):
        raise SeriesError('SERIES_TABLE: record %s B, records %s, data %d B' % (e, n, len(b)))
    recs = []
    for i in range(n):
        o = i * e
        rec = dict(index=r['first'] + i, header=b[o:o + 16])
        o += 16
        if e in (20, 36):
            m = b[o]
            rec['marks'] = [APP_MARKS[k] for k in APP_MARKS if m >> k & 1]
            rec['slot'] = struct.unpack_from('<H', b, o + 2)[0]
            o += 4
        if e >= 32:
            mn, mx, rises, mean, sd, per = struct.unpack_from('<BBHiII', b, o)
            rec['measure'] = dict(min=mn, max=mx, rises=rises, mean=mean / 256.0, sd=sd / 256.0, period_samples=per / 256.0 or None)
        recs.append(rec)
    return dict(series_id=r.get('id'), first=r.get('first'), n=n, ready_low16=r.get('ready_lo16'), rec_len=e), recs


def table(D, first=0, count=0, marks=False, measure=False):
    """SERIES_TABLE in pages (a reply holds ≤ ⌊65 520 / E⌋ records) → (header of the first page, all records)."""
    flags = int(bool(marks)) | int(bool(measure)) << 1
    recs, head, pos = [], None, first
    while True:
        r = D.run('SERIES_TABLE', dict(first=pos, count=count and count - len(recs), flags=flags) if flags else
                  dict(first=pos, count=count and count - len(recs)), timeout=10.0)
        h, rr = parse_table(r)
        head = head or h
        recs += rr
        pos += len(rr)
        if not rr or (count and len(recs) >= count) or (not count and len(rr) < 4000):
            break
    return head, recs


def read_to_file(D, path, transport='usb', first=0, count=0, stream_id=1, esp=None):
    """SERIES_READ + reception into the file `path` (blocks back to back) and a summary `path + '.json'`. transport usb | wifi. → series_rx.summary.
    USB — `Dpos` over `usbnative.NativeUsb` (spec usb2), reception in C; Wi-Fi — UDP on the PC, `esp` = dict(esp_host, udp_port, pc_ip)."""
    from .mcp2 import caps as C
    dev = D.open()
    cmd = int(C.command(D.get_caps(), 'SERIES_READ')['cmd'])
    if transport == 'usb':
        from . import usbnative as U
        tr = getattr(dev, 'tr', None)
        if not isinstance(tr, U.NativeUsb):
            raise SeriesError('USB download: needs the usb2 transport with _dps2usb.so (DPOS_SCOPE_PORT=usb2)')
        return RX.receive(dev, tr, path, stream_id, first, count, read_cmd=cmd)
    if transport == 'wifi':
        esp = esp or {}
        return RX.receive_wifi(dev, path, esp.get('esp_host'), pc_ip=esp.get('pc_ip'), udp_port=esp.get('udp_port', 5003),
                               stream_id=stream_id, first=first, count=count, read_cmd=cmd)
    raise SeriesError('transport: usb or wifi')


# ---------------------------------------------------------------- file parsing
class SeriesData:
    """Series frames from a block file: codes — uint8 (frames × samples), frames — per frame: index, header (Header|None), flags,
    marks, doubt and reasons, trigger position, stamp and time. `problems` — file inconsistencies (CRC, holes, counters)."""

    def __init__(self, raw, path=None):
        self.path = path
        self.raw = raw
        self.desc = (raw.get('desc') or {}).get('series') if raw.get('desc') else None
        self.end = (raw.get('end') or {}).get('series') if raw.get('end') else None
        self.input = ((self.desc or {}).get('input') or {}).get('ch1')     # CH1 input at arm time; absent — scale unknown
        self.problems = list(raw.get('problems', []))
        self.frames = []
        self.codes = np.zeros((0, 0), np.uint8)
        self.bit3 = self.bit4 = self.bit6 = self.bad_headers = self.gaps = 0
        self.rate_hz = float(self.desc['sample_rate_ksps']) * 1000.0 if self.desc and self.desc.get('sample_rate_ksps') else None
        self._build()

    def _build(self):
        d = self.desc or {}
        if d.get('frame_bits', 8) != 8:
            raise SeriesError('frame bit width %s: 6/4-bit packing is not unpacked' % d.get('frame_bits'))
        if d.get('channels', 1) != 1:
            raise SeriesError('two channels: frame layout is not parsed')
        rows, prev_no = [], None
        for f in self.raw['frames']:
            info = dict(index=f.get('index'), no=f['no'], marks=list(f['marks']), lost_before=f['lost_before'],
                        parts=f.get('parts', 1), header=None, flags=0, flag_names=[], reasons=[], place=None, place_frac=None,
                        stamp=None, time_s=None)
            try:
                h = parse_header(f['header'])
            except S1Violation as e:
                h = None
                info['reasons'].append('bad_header')
                info['header_error'] = str(e)
            if h is not None:
                info['header'] = h
                info['no'] = h.frame_no
                info['flags'] = h.flags
                info['flag_names'] = [n for b, n in ((FLAG_FRAC, 'frac'), (FLAG_NOTRIG, 'no_trigger'), (FLAG_AUTO, 'auto'),
                                                      (FLAG_MISSED, 'bit3_missed'), (FLAG_LOCKLOST, 'bit4_lock_lost'),
                                                      (FLAG_TWOCH, 'two_channels'), (FLAG_OVERFLOW, 'bit6_overflow')) if h.flags & b]
                info['stamp'] = h.ts_word
                if self.rate_hz:
                    info['time_s'] = h.ts_word * 16 / self.rate_hz
                if not h.flags & (FLAG_NOTRIG | FLAG_AUTO) and h.event_word != NO_EVENT:
                    info['place'] = event_sample(h)
                    if h.flags & FLAG_FRAC:
                        info['place_frac'] = h.frac / 256.0
                for b, n in DOUBT_FLAGS.items():
                    if h.flags & b:
                        info['reasons'].append(n)
                if prev_no is not None and frame_gap(prev_no, h.frame_no) != 1 + f['lost_before'] and \
                        'order' not in f['marks'] and 'dup' not in f['marks']:
                    info['reasons'].append('number_jump')
                prev_no = h.frame_no
                self.bit3 += bool(h.flags & FLAG_MISSED)
                self.bit4 += bool(h.flags & FLAG_LOCKLOST)
                self.bit6 += bool(h.flags & FLAG_OVERFLOW)
            else:
                self.bad_headers += 1
                if prev_no is not None:                 # the number of a malformed frame is unreliable: assume it took its own number
                    prev_no = (prev_no + 1 + f['lost_before']) & 0xFFFF
            info['reasons'] += [m for m in f['marks'] if m in DOUBT_MARKS and m not in info['reasons']]
            if f['lost_before']:
                info['reasons'].append('gap_before')
            info['doubtful'] = bool(info['reasons'])
            rows.append(info)
            self.frames.append(info)
        self.gaps = sum(g['lost'] for g in self.raw.get('gaps', []))
        lens = {len(f['data']) for f in self.raw['frames']}
        if len(lens) > 1:
            self.problems.append('frames of different length: %s' % sorted(lens))
        L = max(lens) if lens else 0
        self.codes = np.zeros((len(rows), L), np.uint8)
        for i, f in enumerate(self.raw['frames']):
            self.codes[i, :len(f['data'])] = np.frombuffer(f['data'], np.uint8)
        self._compare_end()

    def _compare_end(self):
        """End block counters (device) against the recount on the PC: a mismatch — an entry in problems, not a correction."""
        e = self.end
        if not e:
            return
        mine = dict(bit3=self.bit3, bit4=self.bit4, bit6=self.bit6, bad_header=self.bad_headers)
        for k, v in mine.items():
            if k in e and e[k] != v:
                self.problems.append('counter %s: device %s, from frames on the PC %s' % (k, e[k], v))
        if 'frames_sent' in e and e['frames_sent'] != len(self.frames):
            self.problems.append('frames in the file %d, device sent %s' % (len(self.frames), e['frames_sent']))

    # ---- summary
    @property
    def doubtful(self):
        return [f['index'] for f in self.frames if f['doubtful']]

    def counters(self):
        c = dict(frames=len(self.frames), doubtful=len(self.doubtful), bit3_missed=self.bit3, bit4=self.bit4, bit6=self.bit6,
                 bad_header=self.bad_headers, gap_frames=self.gaps,
                 marks={m: sum(m in f['marks'] for f in self.frames) for m in APP_MARKS.values()})
        if self.end:
            c['device_end'] = self.end
        return c

    def stamps_rate(self):
        """Frames/s from the design stamps (Ts-6): (N − 1) / ((last stamp − first stamp) × 16 / rate). None — no stamps/rate."""
        ok = [(i, f['stamp']) for i, f in enumerate(self.frames) if f['stamp'] is not None]     # frames with a malformed header have no stamp
        if len(ok) < 2 or not self.rate_hz or ok[-1][1] <= ok[0][1]:
            return None
        return rate_by_stamps(ok[0][1], ok[-1][1], ok[-1][0] - ok[0][0] + 1, self.rate_hz)

    # ---- volts
    def scale(self):
        """CH1 input with which the series was captured — ONLY from the series description (`input.ch1`, snapshot at arm time); CH_GET at download is not used: after a client
        change the app returns the relay to the coarse range. No `input` (old app) → SeriesError "scale unknown"."""
        i = self.input
        if not i or i.get('vdiv_idx') is None:
            raise SeriesError('scale unknown: the series description has no input.ch1 (app without an input snapshot) — no volts, codes only')
        return i

    def volts(self, i=None, cal=None, channel=0):
        """Codes of frame i (or all) → volts at the probe input (probe — as stated by the user, from the snapshot at arm time). No calibration, scale or snapshot —
        SeriesError with a reason: codes are not returned as volts."""
        sc = self.scale()
        return frame_volts(self.codes if i is None else self.codes[i], cal, sc['vdiv_idx'], sc.get('duty'), sc.get('probe'), channel,
                           self.rate_hz and int(self.rate_hz))

    def view(self, i, points=200, cal=None, units='auto'):
        """Frame i: swing, envelope up to `points` points (min/max per bin), trigger position. Volts — with calibration and an input snapshot, otherwise codes."""
        if not 0 <= i < len(self.frames):
            raise SeriesError('no frame %d (the file has %d)' % (i, len(self.frames)))
        f = self.frames[i]
        x = self.codes[i].astype(float)
        unit, why = 'codes', None
        if units in ('auto', 'volts'):
            try:
                x = self.volts(i, cal)
                unit = 'volts'
            except (CF.CalError, SeriesError) as e:
                why = str(e)
        if units == 'volts' and unit != 'volts':
            raise SeriesError('volts unavailable: %s' % why)
        n = len(x)
        k = max(1, -(-n // max(1, points)))
        m = -(-n // k)
        pad = np.full(m * k, np.nan)
        pad[:n] = x
        b = pad.reshape(m, k)
        out = dict(index=f['index'], unit=unit, samples=n, per_point=k, min=np.nanmin(b, 1).round(5).tolist(),
                   max=np.nanmax(b, 1).round(5).tolist(), vmin=float(x.min()), vmax=float(x.max()), vpp=float(x.max() - x.min()),
                   mean=float(x.mean()), trigger_sample=f['place'], trigger_frac=f['place_frac'], doubtful=f['doubtful'],
                   reasons=f['reasons'], flags=f['flag_names'], frame_no=f['no'], time_s=f['time_s'], input=self.input)
        if f['place'] is not None and self.rate_hz:
            out['trigger_time_in_frame_s'] = (f['place'] + (f['place_frac'] or 0.0)) / self.rate_hz
            out['dt_s'] = 1.0 / self.rate_hz
        if why:
            out['volts_unavailable'] = why
        return out


def rate_by_stamps(first_stamp, last_stamp, n, rate_hz):
    """Frames/s from stamps: stamps — input word numbers (16 samples each), (n − 1) intervals between the first and last frame."""
    dt = (last_stamp - first_stamp) * 16.0 / rate_hz
    return (n - 1) / dt if dt > 0 else None


def load(path):
    """Series block file (`.dps2`) → SeriesData; discards nothing."""
    return SeriesData(RX.read_series(path), path)


# ---------------------------------------------------------------- volts
def frame_volts(codes, cal, vdiv_idx, duty, probe, channel=0, rate_hz=None):
    """Codes → volts by `CalFile` (scale section: codes per volt and zero for V/div and PWM; PWM shift — autozero section), computation —
    `calfile.volts`. cal — CalFile or the file bytes. Refusal — SeriesError with a reason."""
    if cal is None:
        raise SeriesError('no device calibration file (GET_CAL): volts are not computed')
    if not isinstance(cal, CF.CalFile):
        try:
            cal = CF.CalFile.from_bytes(cal)
        except CF.CalError as e:
            raise SeriesError('calibration file invalid: %s' % e) from None
    if vdiv_idx is None:
        raise SeriesError('channel V/div unknown (CH_GET)')
    if probe not in (1, 10, 100):
        raise SeriesError('the probe 1/10/100 is set by the user (CH_SET probe): without it — volts at the BNC, not at the probe tip')
    try:
        return CF.volts(codes, cal, channel=channel, vdiv_idx=vdiv_idx, pwm=duty, rate_hz=rate_hz, probe=probe)
    except CF.CalError as e:
        raise SeriesError('volts unavailable: %s' % e) from None


def scale_row_from_levels(vdiv_idx, pwm, volts_bnc, mean_codes, probe=1):
    """A "scale" section row from the mean series code at several known levels (≥ 3 points): fit with `calproc.scale_fit`."""
    from . import calproc
    fit = calproc.scale_fit(volts_bnc, mean_codes)
    return dict(vdiv_idx=vdiv_idx, pwm=pwm, codes_per_volt=fit['codes_per_volt'], zero=fit['zero'], probe_used=probe), fit


# ---------------------------------------------------------------- trigger position: recount on the PC
# F2 rule (Ts-10 accepted on 1000 frames): a Schmitt comparator with POSITION thresholds — 16 thresholds (9 bits), position of sample i = i mod 8: "above" at x ≥ T[p],
# "below" at x < T[8+p] (256 — "never"); the first edge in the event word for both initial states. Port of `mcpscope/tools/f2/ref_blk.py`
# (schmitt, edge_words, thr_one, thr_regs) without changing the rule; thresholds and edge — from the series description REGISTERS (`regs`, read at arm time),
# not from scenario flags: 0x0460…0x047F (if 0x0450 bit 2 = 1), otherwise from 0x0414 (level) and 0x0416 (hysteresis); edge — 0x0411 bits 2:1.
def place_thresholds(regs):
    """regs — bytes 0x0400… (series description, `regs['0400']`). → 16 position thresholds."""
    r = bytes(regs)
    if len(r) < 0x80:
        raise SeriesError('regs 0x0400…0x047F: %d B, 128 needed' % len(r))
    if r[0x50] & 4:
        return [r[0x60 + 2 * k] | (r[0x61 + 2 * k] & 1) << 8 for k in range(16)]
    lvl, hyst = r[0x14], r[0x16]
    lo = lvl - hyst if lvl > hyst else 0
    return [lvl] * 8 + [lo] * 8


def _schmitt(x, th):
    s, st = 0, []
    for i, v in enumerate(x):
        p = i & 7
        if th[p] < 256 and v >= th[p]:
            s = 1
        elif th[8 + p] >= 256 or v < th[8 + p]:
            s = 0
        st.append(s)
    return st


def _edge_words(x, th, esel):
    """{word: sample number of the first edge in the word}, x — frame samples with one preceding word as initial (indices by 16)."""
    st = _schmitt(x, th)
    res, p = {}, 0
    for i, s in enumerate(st):
        r, f = s & (1 - p), (1 - s) & p
        p = s
        e = r if esel == 0 else f if esel == 1 else (r | f)
        if e and i // 16 not in res:
            res[i // 16] = i % 16
    return res


def recompute_place(codes, event_word, th, esel=0):
    """Ts-10: event position from the frame codes by the F2 rule (see above). → (sample number in the event word | None, determined unambiguously)."""
    x = [int(v) for v in np.asarray(codes)]
    a = _edge_words([0] * 16 + x, th, esel).get(event_word + 1)
    b = _edge_words([255] * 16 + x, th, esel).get(event_word + 1)
    return a, a == b


def check_places(sd):
    """All series frames: position from the header against the recount on the PC by the F2 rule; thresholds and edge — from the series description `regs`. → dict(checked,
    mismatched, unsure, bad=[(index, header (word, sample), recount)], thresholds)."""
    regs = ((sd.desc or {}).get('regs') or {}).get('0400')
    if not regs:
        raise SeriesError('the series description has no regs[0400]: position thresholds unknown, position not recounted')
    rb = bytes.fromhex(regs)
    th, esel = place_thresholds(rb), (rb[0x11] >> 1) & 3
    bad, unsure, n = [], 0, 0
    for i, f in enumerate(sd.frames):
        h = f['header']
        if f['place'] is None or h is None:
            continue
        n += 1
        idx, sure = recompute_place(sd.codes[i], h.event_word, th, esel)
        if not sure:
            unsure += 1
            bad.append((f['index'], (h.event_word, h.src_idx), None))
        elif idx != h.src_idx:
            bad.append((f['index'], (h.event_word, h.src_idx), idx))
    return dict(checked=n, mismatched=len(bad), unsure=unsure, bad=bad[:50], thresholds=th, slope_sel=esel)


# ---------------------------------------------------------------- files
def save(sd, prefix, extra=None):
    """Next to the `.dps2`: NAME.npy (frame codes × samples) and NAME.frames.json (frames, marks, positions, settings, calibration). → paths."""
    np.save(prefix + '.npy', sd.codes)
    rows = [dict(index=f['index'], no=f['no'], flags=f['flag_names'], marks=f['marks'], reasons=f['reasons'],
                 doubtful=f['doubtful'], place=f['place'], place_frac=f['place_frac'], stamp=f['stamp'], time_s=f['time_s'],
                 lost_before=f['lost_before'], parts=f['parts']) for f in sd.frames]
    meta = dict(tool='dpos2.series', saved=time.strftime('%Y-%m-%dT%H:%M:%S%z'), counters=sd.counters(), desc=sd.desc,
                end=sd.end, input=sd.input, problems=sd.problems, rate_hz=sd.rate_hz, stamps_rate_fps=sd.stamps_rate(), frames=rows)
    meta.update(extra or {})
    with open(prefix + '.frames.json', 'w') as f:
        json.dump(meta, f, ensure_ascii=False, indent=1, default=str)
    return dict(npy=prefix + '.npy', frames_json=prefix + '.frames.json')
