"""R3: parsing stream flow control in a .dps2 recording (fw/core/stream.c flow_step) — without a device.

The sample index in .npy (first_sample) counts samples of the rate in effect on that segment; a rate change
(automatic reduction) arrives as a kind 3 block with reason 3 and a new kind 1 description (flow.sample_index, sample_rate). From this,
rate segments and the time of every sample are built; gaps (kind 3 reason 2) are holes by index (zeros in .npy), time is
continuous. Marks (kind 4) and segments (kind 5, P1) — as a list.
Segment rate — flow.source_rate / decimation (the core's sample_rate field is an integer: inexact at N ≥ 32). If the kind 1 of a change is lost
(re-fetch impossible), the segment is built from kind 3 reason 3 (new N, first_sample). Averaging decimation refers to the
middle of the window: the sample time is shifted by (N − 1) / 2 source samples (the segment's sample_offset_s; the description field
flow.sample_offset_s, if the core provides it, takes priority)."""
import json
import struct

GAP_REASON = {1: 'ring_overwritten', 2: 'overflow', 3: 'rate_change'}


def flow_info(blocks):
    """blocks — usbnative.read_blocks(): [(kind, seq, first, n_samples, plen, payload|None)] → dict:
    rate_segments [{index, sample_rate, decimation, t0_s}], rate_changes, gaps [{index, n_samples, reason, info}],
    marks [{index, type, frac256, arg}], segments [{index, length, no, t48, frac256}]."""
    segs, gaps, marks, p1, changes = [], [], [], [], []
    for kind, seq, first, ns, plen, p in sorted(blocks, key=lambda b: b[1]):
        if kind == 1:
            try:
                d = json.loads(p.decode())
            except (UnicodeDecodeError, ValueError, AttributeError):
                continue
            fl = d.get('flow') or {}
            byte_unit = 'byte_index' in fl               # block G in the FPGA: offsets are bytes of the compressed stream
            idx = int(fl.get('byte_index', 0) if byte_unit else fl.get('sample_index', 0))
            dec = int(fl.get('decimation', 1) or 1)
            src = fl.get('source_rate')
            seg = dict(index=idx, sample_rate=(src / dec) if src else (d.get('sample_rate') or 0), decimation=dec,
                       mode=fl.get('decimation_mode'), policy=fl.get('policy'), source_rate=src, seq=seq,
                       from_desc=True, unit='byte' if byte_unit else 'sample', pause_us=int(fl.get('pause_us', 0) or 0))
            if 'sample_offset_s' in fl:
                seg['sample_offset_s'] = float(fl['sample_offset_s'])
            if segs and segs[-1]['index'] == idx:
                segs[-1] = seg                       # same position (repeated description): the last one is in effect
            else:
                segs.append(seg)
        elif kind == 3 and p and len(p) >= 16:
            info = list(struct.unpack('<4I', p[:16]))
            gaps.append(dict(index=first, n_samples=ns, reason=GAP_REASON.get(info[0], info[0]), info=info, seq=seq))
            if info[0] == 3:
                changes.append(dict(index=first, old=info[1], new=info[2], pause=info[3], seq=seq))
        elif kind == 4 and p and len(p) >= 12:
            t, fr, arg = struct.unpack('<3I', p[:12])
            marks.append(dict(index=first, type=t, frac256=fr, arg=arg, seq=seq))
        elif kind == 5 and p and len(p) >= 16:
            no, lo, hi, fr = struct.unpack('<4I', p[:16])
            p1.append(dict(index=first, length=ns, no=no, t48=lo | (hi & 0xFFFF) << 32, frac256=fr, seq=seq))
    for c in changes:                                # kind 1 of a change lost: segment from kind 3 reason 3
        if c['new'] < 1 or any(s['index'] == c['index'] for s in segs):
            continue
        prev = [s for s in segs if s['seq'] < c['seq']]
        base = prev[-1] if prev else (segs[0] if segs else None)
        if base is None:
            continue
        src = base.get('source_rate') or (base['sample_rate'] * base['decimation'])
        byte_unit = base.get('unit') == 'byte'          # with G the fourth field of kind 3 reason 3 is the pause, µs
        segs.append(dict(index=c['index'], sample_rate=src / c['new'] if src else 0, decimation=c['new'],
                         mode=base.get('mode'), policy=base.get('policy'), source_rate=src, seq=c['seq'],
                         from_desc=False, unit=base.get('unit', 'sample'),
                         pause_us=c['pause'] if byte_unit else 0))
    segs.sort(key=lambda s: (s['index'], s['seq']))
    for s in segs:
        if 'sample_offset_s' not in s:
            src = s.get('source_rate') or (s['sample_rate'] * s['decimation'])
            s['sample_offset_s'] = ((s['decimation'] - 1) / 2 / src
                                    if s.get('mode') == 'mean' and s['decimation'] > 1 and src else 0.0)
    t = 0.0
    for i, s in enumerate(segs):
        if s.get('unit') == 'byte':                  # time is not computed from bytes: piece_times by decoder pieces
            s['t0_s'] = None
            continue                     # segment start time: sum of the durations of previous segments
        if i:
            prev = segs[i - 1]
            t += (s['index'] - prev['index']) / prev['sample_rate'] if prev['sample_rate'] else 0.0
        s['t0_s'] = t
    return dict(rate_segments=segs, rate_changes=sum(1 for g in gaps if g['reason'] == 'rate_change'),
                gaps=[g for g in gaps if g['reason'] != 'rate_change'], marks=marks, segments=p1)


def sample_times(n, rate_segments):
    """Time (s) of samples 0..n-1 by rate segments (numpy); with averaging decimation — the middle of the window."""
    import numpy as np
    t = np.zeros(n)
    if not rate_segments:
        return t
    for i, s in enumerate(rate_segments):
        a = s['index']
        b = rate_segments[i + 1]['index'] if i + 1 < len(rate_segments) else n
        if a >= n or not s['sample_rate']:
            continue
        b = min(b, n)
        t[a:b] = s['t0_s'] + s.get('sample_offset_s', 0.0) + (np.arange(a, b) - a) / s['sample_rate']
    return t


# ---- stream with block G (codec 3, offsets are bytes of the compressed stream) ----
def read_pieces(npy_path):
    """NAME.npy.runs (dps2usb.c d2u_to_npy, codec 3): pieces parsed by the decoder → [dict(b0, b1, start, n)]:
    compressed-stream byte of the first packet, byte after the last whole packet, first sample in .npy, sample count."""
    import numpy as np
    try:
        a = np.fromfile(npy_path + '.runs', '<u8').reshape(-1, 4)
    except (OSError, ValueError):
        return []
    return [dict(b0=int(r[0]), b1=int(r[1]), start=int(r[2]), n=int(r[3])) for r in a]


def piece_times(pieces, rate_segments, n=None):
    """Sample times of a stream with G: from the number of unpacked samples in each piece, the segment rate (segment — by the piece's
    start byte) and the restart pause (kind 3 reason 3 / flow.pause_us). Pieces contiguous in bytes — time is continuous; the first piece
    of a new segment — after the pause (the FPGA does not send the tail of the old segment's last packet: ≤ 1 packet, time_approx);
    a gap inside a segment (data loss) — duration unknown: time after it is an estimate without the lost part (time_known False).
    → (times np.float64[n], pieces with t0_s, rate, known, approx)."""
    import numpy as np
    segs = sorted(rate_segments, key=lambda s: s['index'])
    pcs = sorted((dict(p) for p in pieces), key=lambda p: p['start'])
    total = n if n is not None else (pcs[-1]['start'] + pcs[-1]['n'] if pcs else 0)
    t = np.full(total, np.nan)

    def seg_of(b):
        k = None
        for i, s in enumerate(segs):
            if s['index'] <= b:
                k = i
        return k
    t_end, prev, known, approx = 0.0, None, True, False
    for p in pcs:
        k = seg_of(p['b0'])
        sg = segs[k] if k is not None else (segs[0] if segs else dict(sample_rate=0, pause_us=0))
        rate = sg.get('sample_rate') or 0
        if prev is None:
            t0 = 0.0
        elif prev['b1'] == p['b0']:
            t0 = t_end                                  # same run without losses
        elif k is not None and seg_of(prev['b0']) != k and p['b0'] >= sg['index']:
            t0 = t_end + sg.get('pause_us', 0) * 1e-6   # FPGA stream restart: pause without recording
            approx = True                               # the tail of the old segment's last packet did not arrive
        else:
            t0 = t_end                                  # loss inside a segment: how many samples — unknown
            known = False
        p.update(t0_s=t0, rate=rate, known=known, approx=approx)
        if rate and p['start'] < total:
            m = min(p['n'], total - p['start'])
            t[p['start']:p['start'] + m] = t0 + np.arange(m) / rate
        t_end = t0 + (p['n'] / rate if rate else 0.0)
        prev = p
    return t, pcs
